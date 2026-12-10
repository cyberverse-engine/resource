/**
 * @file manager.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of manager asset operations and recipe upsert
 * @version 0.9
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/manager.hpp"

#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <system_error>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/detail/load_coordinator.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"

namespace cyberverse {
namespace resource {

namespace {

using load_result_type = std::expected<void, std::error_code>;

/** @brief Build an attached handle already completed with @p result. */
[[nodiscard]] manager::load_handle_type make_completed_load(load_result_type result) {
  auto [handle, state] = runtime::execution::create_handle_and_state<load_result_type>();
  state->set_value(std::move(result));
  return handle;
}

} // namespace

manager::manager() : manager(producer_map_type{}) {}

manager::manager(producer_map_type producers)
    : producers_(std::move(producers)), coordinator_(std::make_unique<detail::load_coordinator>(state_)) {}

manager::~manager() = default;

std::size_t manager::asset_use_count(uri target) const {
  std::shared_lock lock(state_.mutex);
  return state_.slots.use_count(target);
}

std::tuple<asset_lease, manager::load_handle_type> manager::acquire(uri target) {
  asset_lease lease;
  bool needs_load = false;

  const auto attach = [&](const std::shared_ptr<detail::asset_slot>& slot_entry) {
    lease.add(target, slot_entry);
    needs_load = detail::asset_slot_set::data_of(slot_entry) == nullptr;
  };

  bool found = false;
  {
    std::shared_lock lock(state_.mutex);
    auto slot_entry = state_.slots.find(target);
    if (slot_entry != nullptr) {
      found = true;
      attach(slot_entry);
    }
  }

  if (!found) {
    // The slot is missing, so the insert needs the write lock. The released
    // shared lock was held only for the failed lookup; no demand exists for
    // this target yet, so a concurrent reaping pass may have done anything in
    // between and the insert below is still correct.
    std::unique_lock lock(state_.mutex);
    attach(state_.slots.find_or_create(target));
  }

  if (!needs_load) {
    return { std::move(lease), make_completed_load({}) };
  }

  // The state lock is released before submission: coordinator admission
  // derives the acquire plan under that same lock on this thread.
  return { std::move(lease), submit_acquire({ target }) };
}

std::tuple<asset_lease, manager::load_handle_type> manager::acquire(std::span<const uri> targets) {
  if (targets.empty()) {
    return { asset_lease{}, manager::load_handle_type{} };
  }

  asset_lease lease;
  std::vector<uri> needs_load;
  needs_load.reserve(targets.size());

  std::size_t index = 0;
  {
    std::shared_lock lock(state_.mutex);
    for (; index < targets.size(); ++index) {
      const uri target = targets[index];
      if (lease.contains(target)) {
        continue;
      }
      auto slot_entry = state_.slots.find(target);
      if (slot_entry == nullptr) {
        break;
      }
      lease.add(target, slot_entry);
      if (detail::asset_slot_set::data_of(slot_entry) == nullptr) {
        needs_load.push_back(target);
      }
    }
  }

  if (index < targets.size()) {
    // Continue under the write lock from the first miss. The demand references
    // taken above keep their slots out of the reaping pass, so the hand-off is
    // safe; the remaining targets may need insertion. Duplicates of already
    // leased URIs are skipped because the lease is keyed by URI.
    std::unique_lock lock(state_.mutex);
    for (; index < targets.size(); ++index) {
      const uri target = targets[index];
      if (lease.contains(target)) {
        continue;
      }
      auto slot_entry = state_.slots.find_or_create(target);
      lease.add(target, slot_entry);
      if (detail::asset_slot_set::data_of(slot_entry) == nullptr) {
        needs_load.push_back(target);
      }
    }
  }

  if (needs_load.empty()) {
    return { std::move(lease), make_completed_load({}) };
  }
  return { std::move(lease), submit_acquire(std::move(needs_load)) };
}

manager::load_handle_type manager::submit_acquire(std::vector<uri> targets) {
  detail::load_request request;
  request.kind = detail::load_request_kind::acquire;
  request.targets = std::move(targets);
  return coordinator_->spawn_load(std::move(request));
}

std::expected<detail::recipe_definition, std::error_code>
manager::make_recipe_definition(const desc::recipe& description) const {
  const auto target = make_uri(description.uri);
  if (!target) {
    return std::unexpected(target.error());
  }

  if (description.producer.id.empty()) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }

  producer_base* producer = producers_.find(description.producer.id);
  if (producer == nullptr) {
    return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
  }

  std::vector<detail::recipe_definition::dependency_type> dependencies;
  if (description.dependencies) {
    dependencies.reserve(description.dependencies->size());
    std::unordered_set<resource::uri> dependency_uris;
    dependency_uris.reserve(description.dependencies->size());
    for (const auto& [name, dependency] : *description.dependencies) {
      if (name.empty()) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
      }
      const auto dependency_uri = make_uri(dependency.uri);
      if (!dependency_uri) {
        return std::unexpected(dependency_uri.error());
      }
      if (*dependency_uri == *target) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
      }
      if (!dependency_uris.insert(*dependency_uri).second) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
      }
      dependencies.push_back({ .name = name, .uri = *dependency_uri });
    }
  }

  // Normalize the optional wire params before binding so the definition always
  // stores an engaged, decoded producer descriptor.
  desc::producer producer_description{
    .id = description.producer.id,
    .version = description.producer.version,
    .params = description.producer.params.value_or(desc::producer_params{}),
  };

  // Source parameters come from the wire/import layer and are decoded by the
  // producer resolved above. Binding here keeps producer resolution to exactly
  // one boundary and guarantees every definition stores decoded parameters.
  auto params = producers_.bind_params(*producer, producer_description);
  if (!params) {
    return std::unexpected(params.error());
  }

  producer_description.params = std::move(*params);
  detail::recipe_definition definition{
    *target, target->kind(), description.role, std::move(dependencies), producer, std::move(producer_description),
  };

  std::vector<producer_base::input_declaration_type> declarations;
  declarations.reserve(definition.dependencies().size());
  for (const detail::recipe_definition::dependency_type& dependency : definition.dependencies()) {
    declarations.emplace_back(dependency.name, dependency.uri.kind());
  }

  const desc::producer_params& definition_params = *definition.producer_desc().params;
  if (!producer->validate(definition.producer_desc().version, definition_params, declarations)) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }

  return std::move(definition);
}

manager::load_handle_type manager::spawn_upsert_recipe(std::span<const desc::recipe> descriptions) {
  if (descriptions.empty()) {
    return make_completed_load({});
  }

  detail::load_request request;
  request.kind = detail::load_request_kind::update;
  request.definitions.reserve(descriptions.size());

  std::unordered_set<resource::uri> targets;
  targets.reserve(descriptions.size());
  for (const desc::recipe& description : descriptions) {
    auto definition = make_recipe_definition(description);
    if (!definition) {
      return make_completed_load(std::unexpected(definition.error()));
    }
    if (!targets.insert(definition->uri()).second) {
      return make_completed_load(std::unexpected(std::make_error_code(std::errc::invalid_argument)));
    }
    request.definitions.push_back(std::make_shared<const detail::recipe_definition>(std::move(*definition)));
  }

  return coordinator_->spawn_load(std::move(request));
}

} // namespace resource
} // namespace cyberverse
