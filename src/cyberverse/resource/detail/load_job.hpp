/**
 * @file load_job.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief One admitted loading job owned by the load coordinator
 * @version 0.3
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <system_error>
#include <unordered_map>

#include "cyberverse/resource/detail/load_claims.hpp"
#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/load_request.hpp"
#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Lifecycle of an activated load job.
 *
 * The coordinator advances the state while it holds its own mutex and records a
 * terminal value immediately before it releases the job, so the state documents
 * the completion path rather than an externally observable status. A job that
 * was never admitted has no state: the pending queue stores `load_request`
 * values instead.
 */
enum class load_job_state : std::uint8_t {
  /** @brief Runtime tasks are executing */
  running = 0,
  /** @brief Execution finished successfully; the coordinator is applying the commit */
  committing,
  /** @brief Commit succeeded and the job can be released */
  completed,
  /** @brief Execution or commit failed; manager state was not changed */
  failed,
  /** @brief Coordinator/runtime cancelled the job */
  cancelled,
};

/**
 * @brief Values produced by one successful loading operation.
 *
 * `values` is keyed by the produced asset URI. `error` is success by default;
 * a non-success error means the job failed and no values may be committed.
 */
struct load_result {
  /** @brief Produced shared owners keyed by URI. */
  std::unordered_map<uri, std::shared_ptr<const shared_owner>> values;

  /** @brief Failure reason; default-constructed error means success. */
  std::error_code error;
};

/**
 * @brief One admitted loading job owned by the load coordinator.
 *
 * The queue holds `load_request` values; `pump()` creates a `load_job` only
 * after it has derived a validated plan and admitted the request. `request`,
 * `plan`, and `claims` are fixed at creation. The plan is an immutable snapshot
 * shared with the wavefront executor task, so execution never borrows the
 * coordinator's registry entry: the job keeps the snapshot alive for the whole
 * task. `completion` is the task-side state behind the typed handle returned by
 * `load_coordinator::spawn_load()`; the coordinator reports the result,
 * progress, and cancellation through it, while the caller observes the same
 * state through the returned handle.
 *
 * `result` and `state` are written by the coordinator under its own mutex.
 * `result` is assigned exactly once, when execution finishes, and is the sole
 * commit input; `state` records the lifecycle of that completion path. `plan`
 * is immutable and `completion` is internally synchronized, so copies may share
 * them safely.
 *
 * This is an aggregate value stored by the coordinator's active registry, keyed
 * by submission sequence. It is movable and copyable; copies share the plan and
 * the completion state.
 */
struct load_job {
  /** @brief Result carried by the caller's typed observer handle. */
  using outcome_type = std::expected<void, std::error_code>;

  /** @brief Task-side completion state observed by the caller's handle. */
  using completion_state_type = runtime::execution::handle_state<outcome_type>;

  /** @brief Typed observation handle over @c completion returned by `spawn_load()`. */
  using handle_type = runtime::execution::handle<outcome_type>;

  /** @brief Original request that produced this job. */
  load_request request;

  /** @brief Immutable execution snapshot derived at activation. */
  std::shared_ptr<const load_plan> plan;

  /** @brief Read/write claims used for active conflict checks. */
  load_claims claims;

  /** @brief Terminal execution result written by the coordinator before commit. */
  load_result result;

  /** @brief Completion state shared with the caller's handle. */
  std::shared_ptr<completion_state_type> completion;

  /** @brief Current lifecycle state. */
  load_job_state state = load_job_state::running;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
