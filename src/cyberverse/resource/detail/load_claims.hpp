/**
 * @file load_claims.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Read/write conflict set derived for an active load job
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <unordered_set>

#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

class load_plan;

/**
 * @brief Read/write URI set used by the load coordinator for admission.
 *
 * Claims are derived from the current manager state together with the load
 * plan; they are never stored in a queued `load_request`. The coordinator
 * rejects a candidate plan when its claims conflict with any active job's
 * claims:
 * `writes ∩ (other.reads ∪ other.writes)` or
 * `reads ∩ other.writes`.
 *
 * Because commit applies the whole plan subgraph, `writes` conservatively
 * contains every URI in that subgraph, not only the nodes whose values are
 * recomputed. `reads` contains the materialized input URIs and the recipe
 * definitions read for derivation.
 *
 * Current stage: `conflicts_with()` and `derive_load_claims()` are implemented.
 * This type is populated by the coordinator during admission. It is not
 * populated by the coordinator yet. Graph validation lives in
 * `load_coordinator::validate_update()`; the coordinator instead admits at most
 * one active request, which makes cross-job conflicts impossible without using
 * claims. Plan/claims derivation and parallel admission are future work.
 */
struct load_claims {
  /** @brief URIs read during loading. */
  std::unordered_set<uri> reads;

  /** @brief URIs written by commit, including rewritten subgraph nodes. */
  std::unordered_set<uri> writes;

  /**
   * @brief Whether this claim set conflicts with @p other.
   *
   * @param other Other active claim set
   * @return True when reads/writes overlap in a way that forbids concurrent run
   *
   * @note Implemented; admission does not call it yet.
   */
  [[nodiscard]] bool conflicts_with(const load_claims& other) const noexcept;
};

/**
 * @brief Derive the admission claim set for @p plan.
 *
 * `writes` conservatively contains every URI in the plan subgraph because
 * commit applies that whole snapshot. `reads` contains every pinned
 * materialized input URI. The function is pure and does not modify the plan.
 *
 * @param plan Validated immutable load plan
 * @return Claim set for coordinator admission
 *
 * @throw std::bad_alloc When allocating the claim sets fails
 */
[[nodiscard]] load_claims derive_load_claims(const load_plan& plan);

} // namespace detail
} // namespace resource
} // namespace cyberverse
