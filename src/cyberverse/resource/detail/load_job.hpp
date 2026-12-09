/**
 * @file load_job.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Active loading job metadata and runtime lifecycle state
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <memory>
#include <system_error>
#include <unordered_map>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/detail/load_claims.hpp"
#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/load_request.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/** @brief Lifecycle of an activated load job. */
enum class load_job_state : std::uint8_t {
  /** @brief Runtime tasks are executing */
  running = 0,
  /** @brief Execution finished; the coordinator is applying the commit */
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
  /** @brief Produced asset data keyed by URI. */
  std::unordered_map<uri, std::shared_ptr<asset_data>> values;

  /** @brief Failure reason; default-constructed error means success. */
  std::error_code error;
};

/**
 * @brief One active loading job owned by the load coordinator.
 *
 * The queue holds `load_request` values; a `load_job` exists only after the
 * coordinator has derived a plan and admitted the job. `plan` and `claims` are
 * immutable once the job is active. `state`, `result`, and `handle` are updated
 * by the coordinator while it holds its mutex.
 *
 * `load_plan` is move-only, so this aggregate is move-only. The non-owning
 * runtime handle observes the submitted task; the plan keeps the pinned input
 * data and definitions alive while the job runs.
 */
// TODO(lifecycle): the coordinator currently keeps a slimmer active_load
// (request, immutable plan, claims, completion) because execution shares the
// plan with the executor. Converge this job shape with the active registry when
// result/handle/state lifecycle management is consolidated.
struct load_job {
  /** @brief Original request that produced this job. */
  load_request request;

  /** @brief Immutable execution snapshot derived at activation. */
  load_plan plan;

  /** @brief Read/write claims used for active conflict checks. */
  load_claims claims;

  /** @brief Result written by the runtime completion path. */
  load_result result;

  /** @brief Non-owning observation handle for the submitted runtime task. */
  runtime::execution::handle<> handle;

  /** @brief Current lifecycle state. */
  load_job_state state = load_job_state::running;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
