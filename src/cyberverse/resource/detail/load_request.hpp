/**
 * @file load_request.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Lightweight recipe-loading intent queued before plan derivation
 * @version 0.2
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
  /**
   * @brief Ensure the requested targets have published data.
   *
   * Acquire requests never change definitions: targets that already have
   * published data are skipped, and only the dependency closure of the
   * remaining targets is loaded. Used by `manager::acquire()`.
   */
  acquire,
};

/**
 * @brief Lightweight, copyable intent for one loading operation.
 *
 * A request is what the load coordinator queues. It contains only user intent:
 * new definitions for an update, or the roots of an acquire/reload. It does
 * **not** contain a subgraph, a load plan, pinned asset data, or read/write
 * claims, because those are derived from the current manager state.
 *
 * The coordinator derives a candidate plan and its `load_claims` when the
 * request is considered for activation. A request can therefore wait across
 * commits without becoming stale: the next derivation uses the latest graph and
 * published values.
 *
 * Fields are public because this is an internal aggregate. For
 * `kind == update`, `definitions` is meaningful and `targets` is empty; for
 * `kind == acquire` (and the future `reload`), the inverse holds.
 */
// TODO(load-reload): the coordinator currently rejects reload requests; either
// implement forced reload plan derivation or remove the unused kind/payload.
struct load_request {
  /** @brief Which payload is meaningful. */
  load_request_kind kind = load_request_kind::update;

  /**
   * @brief Changed/new definitions for an update request.
   *
   * Definitions are immutable shared values. Duplicate target URIs are
   * rejected when the plan is derived.
   */
  std::vector<std::shared_ptr<const recipe_definition>> definitions;

  /**
   * @brief Acquire/reload roots.
   *
   * Acquire requests load the closure of these targets only when they have no
   * published data yet. Duplicates are ignored during plan derivation.
   */
  std::vector<uri> targets;

  /** @brief FIFO/order token assigned by the coordinator on submit. */
  std::uint64_t submission_sequence = 0;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
