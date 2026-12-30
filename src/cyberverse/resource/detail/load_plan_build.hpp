/**
 * @file load_plan_build.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Build an immutable load plan from a recipe update and live graph
 * @version 0.2
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <system_error>

#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/load_request.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/** @brief Reason a load plan could not be derived. */
enum class load_plan_error_reason : std::uint8_t {
  /** @brief The request kind is not supported by the current builder. */
  unsupported_request = 0,
  /** @brief Two definitions target the same URI. */
  duplicate_target,
  /** @brief A definition dependency is absent from the candidate graph. */
  missing_dependency,
  /** @brief An acquire target is absent from the graph or has no definition. */
  unknown_target,
  /** @brief The candidate graph contains a cycle. */
  cycle,
  /** @brief A node needed by the plan has no definition. */
  missing_definition,
  /** @brief The derived plan failed final plan validation. */
  invalid_plan,
  /** @brief An acquire target is not a terminal recipe. */
  non_terminal_target,
};

/**
 * @brief Detailed failure returned by build_load_plan().
 *
 * `code` is the value suitable for the asynchronous completion handle;
 * `reason` and the URI fields allow the coordinator to distinguish a
 * temporarily missing dependency from a permanent structural error.
 */
struct load_plan_error {
  /** @brief Machine-readable error category. */
  std::error_code code;

  /** @brief Structural reason for the failure. */
  load_plan_error_reason reason = load_plan_error_reason::invalid_plan;

  /** @brief Batch target or plan node associated with the failure. */
  uri target{};

  /** @brief Missing dependency URI when reason is missing_dependency. */
  uri dependency{};
};

/** @brief Published-data lookup used while pinning materialized inputs. */
using published_data_lookup = std::function<std::shared_ptr<const shared_owner>(uri)>;

/**
 * @brief Derive a validated immutable load plan for one update request.
 *
 * The caller must hold the manager state shared lock for the duration of the
 * call. The builder only reads @p graph and resolves published values through
 * @p published_data; it never mutates manager state or takes locks itself.
 *
 * The plan contains the changed targets plus all transitive dependents as
 * dirty nodes, and the dependency closure needed to evaluate them. Dependencies
 * with published data are pinned in materialized_inputs; dependencies without
 * data are added to load_nodes and ordered before their consumers.
 *
 * @param graph Current committed recipe graph
 * @param request Update request to derive
 * @param published_data Published-value lookup; may return null for unloaded URIs
 * @return Immutable plan, or the first structural derivation error
 *
 * @throw std::bad_alloc When plan construction allocations fail
 */
[[nodiscard]] std::expected<std::shared_ptr<const load_plan>, load_plan_error>
build_load_plan(const recipe_graph& graph, const load_request& request, published_data_lookup published_data);

/**
 * @brief Derive an acquire plan for targets that are not published yet.
 *
 * Unlike an update plan, an acquire plan has no definition changes and no
 * reverse-dependent expansion: `dirty_nodes()` contains only the requested
 * targets that lack published data, and the plan loads their forward dependency
 * closure. A target that already has published data is skipped entirely; if
 * every target is already published, the result is an empty plan.
 *
 * A dependency is materialized only when it is published and its whole
 * dependency subtree is materialized; otherwise it is reloaded, which keeps an
 * acquire from consuming a value that was built on an unavailable dependency.
 *
 * The caller must hold the manager state shared lock for the duration of the
 * call. The builder only reads @p graph and resolves published values through
 * @p published_data; it never mutates manager state or takes locks itself.
 *
 * @param graph Current committed recipe graph
 * @param targets Acquire roots; duplicates are ignored
 * @param published_data Published-value lookup; may return null for unloaded URIs
 * @return Immutable plan, or the first structural derivation error
 *
 * @throw std::bad_alloc When plan construction allocations fail
 */
[[nodiscard]] std::expected<std::shared_ptr<const load_plan>, load_plan_error>
build_acquire_plan(const recipe_graph& graph, std::span<const uri> targets, published_data_lookup published_data);

} // namespace detail
} // namespace resource
} // namespace cyberverse
