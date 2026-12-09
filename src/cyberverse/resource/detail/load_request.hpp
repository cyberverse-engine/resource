/**
 * @file load_request.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Lightweight recipe-loading intent queued before plan derivation
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/** @brief Operation requested by a load request. */
enum class load_request_kind : std::uint8_t {
  /** @brief Apply changed/new recipe definitions and reload affected nodes */
  update = 0,
  /** @brief Force a dependency-closure reload without changing definitions */
  reload,
};

/**
 * @brief Lightweight, copyable intent for one loading operation.
 *
 * A request is what the load coordinator queues. It contains only user intent:
 * the new definitions for an update, or the forced roots for a reload. It does
 * **not** contain a subgraph, a load plan, pinned asset data, or read/write
 * claims, because those are derived from the current manager state.
 *
 * The coordinator derives a candidate plan and its `load_claims` when the
 * request is considered for activation. A request can therefore wait across
 * commits without becoming stale: the next derivation uses the latest graph and
 * published values.
 *
 * Fields are public because this is an internal aggregate. For
 * `kind == update`, `definitions` is meaningful and `reload_targets` is empty;
 * for `kind == reload`, the inverse holds.
 */
// TODO(load-reload): the coordinator currently rejects reload requests; either
// implement reload plan derivation or remove the unused kind/payload.
struct load_request {
  /** @brief Which payload is meaningful. */
  load_request_kind kind = load_request_kind::update;

  /**
   * @brief Changed/new definitions for an update request.
   *
   * Definitions are immutable shared values. Duplicate target URIs are not
   * expected; the future derivation validates conflicts.
   */
  std::vector<std::shared_ptr<const recipe_definition>> definitions;

  /** @brief Forced reload roots for a reload request. */
  std::vector<uri> reload_targets;

  /** @brief FIFO/order token assigned by the coordinator on submit. */
  std::uint64_t submission_sequence = 0;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
