/**
 * @file manager.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of manager asset operations and recipe upsert
 * @version 0.6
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
#include <unordered_map>
#include <utility>
#include <vector>

#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/detail/load_coordinator.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"

namespace cyberverse {
namespace resource {

namespace {

using update_result_type = std::expected<void, std::error_code>;
using update_handle_type = runtime::execution::handle<update_result_type>;

/** @brief Build an attached handle already completed with @p result. */
[[nodiscard]] update_handle_type make_completed_update(update_result_type result) {
  auto [handle, state] = runtime::execution::create_handle_and_state<update_result_type>();
  state->set_value(std::move(result));
  return handle;
}

} // namespace

manager::manager() : manager(producer_map_type{}) {}

manager::manager(producer_map_type producers)
    : producers_(std::move(producers)), coordinator_(std::make_unique<detail::load_coordinator>(state_, producers_)) {}

manager::~manager() = default;

std::size_t manager::asset_use_count(uri target) const {
  std::shared_lock lock(state_.mutex);
  return state_.slots.use_count(target);
}

std::tuple<asset_lease, runtime::execution::handle<>> manager::acquire(uri target) {
  asset_lease lease;
  {
    std::shared_lock lock(state_.mutex);
    auto slot_entry = state_.slots.find(target);
    if (slot_entry != nullptr) {
      lease.add(target, slot_entry);
      return { std::move(lease), runtime::execution::handle<>{} };
    }
  }

  // The slot is missing, so the insert needs the write lock. The released
  // shared lock was held only for the failed lookup; no demand exists for this
  // target yet, so a concurrent reaping pass may have done anything in between
  // and the insert below is still correct.
  std::unique_lock lock(state_.mutex);
  lease.add(target, state_.slots.find_or_create(target));

  // The background load task is not implemented in this stage. The observer is
  // intentionally unattached until the load pass starts producing operations.
  // TODO(asset-load): submit the asset load through the scheduler and attach
  // this handle to its completion; currently the returned observer is empty.
  return { std::move(lease), runtime::execution::handle<>{} };
}

std::tuple<asset_lease, runtime::execution::handle<>> manager::acquire(std::span<const uri> targets) {
  asset_lease lease;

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
    }
  }

  if (index == targets.size()) {
    return { std::move(lease), runtime::execution::handle<>{} };
  }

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
    lease.add(target, state_.slots.find_or_create(target));
  }

  // As in the single-URI overload, the load task is a documented placeholder.
  // TODO(asset-load): submit the bulk asset load and attach the returned handle.
  return { std::move(lease), runtime::execution::handle<>{} };
}

std::expected<detail::recipe_definition, std::error_code>
manager::make_recipe_definition(const recipe_desc& description) const {
  const auto target = make_uri(description.uri_text);
  if (!target) {
    return std::unexpected(target.error());
  }

  if (!is_valid(description.kind) || description.kind != target->kind()) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }

  producer_base* producer = producers_.find(description.producer.id);
  if (producer == nullptr) {
    return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
  }

  std::vector<detail::recipe_definition::dependency_type> dependencies;
  dependencies.reserve(description.dependencies.size());
  for (const recipe_desc::dependency_type& dependency : description.dependencies) {
    const auto dependency_uri = make_uri(dependency.uri);
    if (!dependency_uri) {
      return std::unexpected(dependency_uri.error());
    }
    if (*dependency_uri == *target) {
      return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    dependencies.push_back({ .name = dependency.name, .uri = *dependency_uri });
  }

  detail::recipe_definition definition{
    *target, description.kind, description.role, std::move(dependencies), producer, description.producer,
  };

  std::vector<producer_base::input_declaration_type> declarations;
  declarations.reserve(definition.dependencies().size());
  for (const detail::recipe_definition::dependency_type& dependency : definition.dependencies()) {
    declarations.emplace_back(dependency.name, dependency.uri.kind());
  }

  if (!producer->validate(definition.producer_desc().version, definition.producer_desc().params, declarations)) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }

  return std::move(definition);
}

runtime::execution::handle<std::expected<void, std::error_code>>
manager::spawn_upsert_recipe(std::span<const recipe_desc> descriptions) {
  if (descriptions.empty()) {
    return make_completed_update({});
  }

  detail::load_request request;
  request.kind = detail::load_request_kind::update;
  request.definitions.reserve(descriptions.size());

  for (const recipe_desc& description : descriptions) {
    auto definition = make_recipe_definition(description);
    if (!definition) {
      return make_completed_update(std::unexpected(definition.error()));
    }
    request.definitions.push_back(std::make_shared<const detail::recipe_definition>(std::move(*definition)));
  }

  return coordinator_->spawn_load(std::move(request));
}

} // namespace resource
} // namespace cyberverse
