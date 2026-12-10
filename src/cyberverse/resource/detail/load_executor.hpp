/**
 * @file load_executor.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Wavefront execution of an immutable load plan
 * @version 0.2
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include <stdexec/execution.hpp>

#include "cyberverse/resource/detail/load_job.hpp"
#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/runtime/execution/task_scope.hpp"

namespace cyberverse {
namespace runtime {
namespace execution {

class scheduler;

} // namespace execution
} // namespace runtime

namespace resource {
namespace detail {

/**
 * @brief Dependency-depth layout of one load plan.
 *
 * `index` maps every load node URI to its position in `load_order()`, which is
 * also the slot used by the executor's result array. `waves[d]` contains the
 * nodes whose longest dependency chain has length `d`: every node in a wave
 * depends only on materialized inputs and on nodes in earlier waves.
 *
 * The layout is derived once per job and is immutable afterwards.
 */
struct execution_layout {
  /** @brief Load node URI to result-slot index. */
  std::unordered_map<uri, std::size_t> index;

  /** @brief Nodes grouped by dependency depth, in increasing depth order. */
  std::vector<std::vector<uri>> waves;
};

/**
 * @brief Build the wavefront layout for @p plan.
 *
 * Walks `load_order()` once (already dependency-first) and assigns each node
 * the depth `1 + max(dependency depth)`. Dependencies outside the load set must
 * be materialized inputs; a missing dependency is a plan inconsistency and
 * throws `std::invalid_argument`.
 *
 * @param plan Validated, immutable load plan.
 * @return Wavefront layout; empty when the plan has no load nodes.
 *
 * @throw std::invalid_argument When a node has no definition or a dependency
 *        is neither produced by the plan nor materialized.
 * @throw std::bad_alloc When allocating the layout fails.
 */
[[nodiscard]] execution_layout build_execution_layout(const load_plan& plan);

/**
 * @brief Per-job execution options for async_evaluate_plan().
 *
 * The context is copied into the execution coroutine and must not outlive it.
 */
struct load_execution_context {
  /**
   * @brief Cooperative cancellation token owned by the job's observer state.
   *
   * The executor checks it between waves and forwards it to every wave, so a
   * request stops in-flight producers cooperatively and prevents later waves
   * from starting.
   */
  stdexec::inplace_stop_token stop{};

  /**
   * @brief Optional wave-granularity progress reporter.
   *
   * Invoked once per completed wave with `completed / total` in [0, 1]; also
   * invoked with 1.0 for an empty plan. It is called from the execution
   * coroutine's thread and must be thread-safe.
   */
  std::function<void(float)> on_progress;
};

/**
 * @brief Evaluate every load node of @p plan with wavefront concurrency.
 *
 * Nodes inside one wave run concurrently through
 * `runtime::execution::async_when_all`; waves run one after another, so a node
 * observes every dependency value without further synchronization. The task
 * owns the plan for its lifetime and produces either every load-node value or
 * a single error:
 * - first producer failure stops the remaining nodes of the wave, waits for
 *   them to finish, and returns that error; later waves never start;
 * - cancellation before a wave returns `operation_canceled`;
 * - the task never commits, publishes, or advances a generation.
 *
 * `results.values` is empty on failure and on an empty plan. Slots are indexed
 * by `load_order()`, so the produced map order is deterministic.
 *
 * @param plan Immutable plan snapshot; null returns `invalid_argument`.
 * @param scheduler Pool scheduler that runs the wave nodes; the caller must
 *                  ensure it is still valid (a live task_scope or scheduler).
 * @param context Cancellation token and optional progress reporter.
 * @return Task completing with produced values or the failure error.
 */
[[nodiscard]] stdexec::task<load_result> async_evaluate_plan(std::shared_ptr<const load_plan> plan,
                                                             runtime::execution::pool_scheduler scheduler,
                                                             load_execution_context context);

} // namespace detail
} // namespace resource
} // namespace cyberverse
