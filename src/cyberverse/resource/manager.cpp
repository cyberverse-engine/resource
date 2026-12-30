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

#include "cyberverse/resource/detail/load_coordinator.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/slot.hpp"
#include "cyberverse/resource/detail/slot_table.hpp"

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

manager::manager(producer_map_type producers)
    : producers_(std::move(producers))
    , slot_table_(std::make_shared<detail::slot_table>())
    , coordinator_(std::make_unique<detail::load_coordinator>(state_, slot_table_)) {}

manager::~manager() = default;

std::shared_ptr<const snapshot> manager::pin(std::span<const anchor_handle> anchors) const {
  // Frame pinning is also a safe maintenance point for slots whose last
  // logical owner was released. Anchors in `anchors` still hold their owners,
  // so only unrelated zero-owner slots can be reclaimed here.
  slot_table_->reap_pending();

  // The snapshot constructor is private to the manager; allocating it from
  // this member keeps the table-produced data encapsulated.
  return std::shared_ptr<const snapshot>{ new snapshot{ slot_table_->pin(anchors) } };
}

manager::load_handle_type manager::spawn_load(uri target) { return spawn_load(std::span<const uri>{ &target, 1 }); }

manager::load_handle_type manager::spawn_load(std::span<const uri> targets) {
  if (targets.empty()) {
    return make_completed_load({});
  }

  std::vector<uri> unique;
  unique.reserve(targets.size());
  std::unordered_set<uri> seen;
  seen.reserve(targets.size());
  for (uri target : targets) {
    if (!target.is_valid()) {
      return make_completed_load(std::unexpected(std::make_error_code(std::errc::invalid_argument)));
    }
    if (seen.insert(target).second) {
      unique.push_back(target);
    }
  }

  detail::load_request request;
  request.kind = detail::load_request_kind::acquire;
  request.targets = unique;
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
