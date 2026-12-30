/**
 * @file load_coordinator.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal recipe-load scheduling and commit coordinator
 * @version 0.4
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <stdexec/execution.hpp>

#include "cyberverse/resource/detail/load_job.hpp"
#include "cyberverse/resource/detail/load_request.hpp"
#include "cyberverse/resource/manager.hpp"
#include "cyberverse/runtime/execution/handle.hpp"
#include "cyberverse/runtime/execution/task_scope.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Coordinates recipe-load admission, graph validation, and commit.
 *
 * The coordinator is owned by manager. It receives recipe updates and
 * acquire requests as `load_request` values, queues them, validates the
 * resulting plan when a request reaches the front of the queue, and keeps the
 * request active until its execution result is reported.
 *
 * Execution:
 * - `spawn_load()` queues a request and immediately calls `pump()`;
 * - `pump()` derives a validated load plan and claims, then admits every
 *   non-conflicting request;
 * - an update request whose dependency, or an acquire request whose target,
 *   may be supplied by an active/pending update is deferred and retried after a
 *   commit;
 * - every admitted request becomes one `detail::load_job` in the active
 *   registry; the job owns the plan, claims, result, and completion state, and
 *   `on_job_finished()` commits from that job instead of from loose fields;
 * - an admitted request is evaluated by `detail::async_evaluate_plan`, which
 *   runs the plan as concurrent dependency waves on `default_scheduler()`;
 * - the job task is spawned into a coordinator-owned
 *   `runtime::execution::task_scope` (created lazily on the first admitted job
 *   because a manager may be constructed before the global scheduler is
 *   initialized), so the coordinator owns and joins every submitted job instead
 *   of relying on the global scheduler's lifetime;
 * - `on_job_finished()` commits the validated operation on success: an update
 *   merges its plan subgraph, while an acquire only publishes its produced
 *   values (the acquire plan mirrors the already-committed graph). Failure
 *   leaves state unchanged except for errors after graph mutation, which still
 *   need a rollback TODO.
 *
 * Completion handles are typed as
 * `runtime::execution::handle<std::expected<void, std::error_code>>`.
 * Validation/prebuild/cancellation failures complete the expected value with
 * `std::unexpected(error)`, so callers must inspect `value()` after
 * `success()`; the handle's own error channel remains `std::exception_ptr`.
 * The observer's stop token is forwarded to the execution waves, so
 * `handle::cancel()` cooperatively cancels in-flight producers and prevents
 * later waves from starting.
 *
 * Locking:
 * - `mutex_` protects the pending/active registries and `closing_`;
 * - `manager::state::mutex` protects the graph and slots;
 * - the coordinator mutex is always acquired before the state mutex, never the
 *   reverse;
 * - job spawning happens while `mutex_` is held so that admission and scope
 *   closure cannot interleave; the spawned job body starts asynchronously on
 *   the pool after the lock is released;
 * - `on_job_finished()` never throws; it is the terminal stdexec callback.
 *
 * Admission uses plan-derived claims. Multiple non-conflicting requests may be
 * active at once; conflicting requests stay pending. A missing dependency that
 * can still be supplied by an active/pending request is deferred rather than
 * failed immediately.
 *
 * The caller must initialize `runtime::execution::default_scheduler()` before
 * submitting work. The destructor requests stop for every active job, closes
 * the coordinator's `task_scope`, and joins all in-flight jobs; it blocks, so it
 * must not run on a worker of that same pool. `scheduler::close()` cancels and
 * joins every child scope before releasing the pool while holding a strong
 * reference to each live scope state. The manager may outlive the scheduler
 * object, and its destruction may run concurrently with `close()`; both paths
 * drain the same shared scope and serialize their joins.
 */
class load_coordinator {
public:
  /** @brief Result carried by a spawned load or update handle. */
  using load_result_type = load_job::outcome_type;

  /** @brief Non-owning typed observer returned by `spawn_load()`. */
  using load_handle_type = load_job::handle_type;

  /**
   * @brief Create a coordinator bound to the manager's private state.
   *
   * Producer resolution already happened in `manager::make_recipe_definition()`
   * before a request reaches the coordinator, so the coordinator needs no
   * registry: every definition carries the resolved non-owning producer pointer.
   *
   * @param state Manager state containing the graph, slots, and state lock
   * @param anchor_slots Manager-owned table receiving terminal URI versions
   *
   * @pre @p state outlives this coordinator
   */
  explicit load_coordinator(manager::state& state, std::shared_ptr<slot_table> anchor_slots);

  load_coordinator(const load_coordinator&) = delete;
  load_coordinator(load_coordinator&&) = delete;
  load_coordinator& operator=(const load_coordinator&) = delete;
  load_coordinator& operator=(load_coordinator&&) = delete;
  ~load_coordinator();

  /**
   * @brief Queue @p request and attempt to admit it immediately.
   *
   * The request is assigned the next submission sequence, appended to the
   * pending queue, and `pump()` is called after the registry lock is released.
   * A plan-derivation error completes the returned handle with
   * `std::unexpected(error)` and removes the request. A valid request becomes
   * active and is spawned into the coordinator-owned job scope. A request that
   * arrives while the coordinator is shutting down completes with
   * `operation_canceled` without being queued.
   * Scheduler submission errors complete the handle with that error. Update and
   * acquire requests are supported; reload requests still complete with
   * `operation_not_supported`.
   *
   * @param request Loading intent
   * @return Attached observer for the request's expected result
   *
   * @throw std::bad_alloc When queue/completion-state allocation fails
   */
  [[nodiscard]] load_handle_type spawn_load(load_request request);

  /**
   * @brief Try to validate and activate the next pending request.
   *
   * The pending queue is scanned repeatedly. Invalid requests complete their
   * handles with the derivation error and are discarded. Requests whose plans
   * conflict, whose update dependency is still missing, or whose acquire target
   * may be defined by an active/pending update stay pending; all other requests
   * become active and are spawned into the job scope while the coordinator
   * mutex is held, so admission cannot race scope closure. A later commit or
   * failure retries deferred requests.
   *
   * @note Graph validation is performed under the manager state shared lock,
   *       which is always acquired after the coordinator mutex.
   */
  void pump();

  /**
   * @brief Handle completion of an active request.
   *
   * The execution result is stored on the active job, which also records the
   * lifecycle state. On success, an update commits its validated plan subgraph
   * and an acquire publishes only its produced values, both under the state
   * unique lock. On failure, the graph is unchanged. The returned expected
   * result is written to the job's completion state and the next pending
   * request is pumped.
   *
   * Never throws: it is the terminal receiver callback of the job task, and an
   * exception would unwind into stdexec. Internal failures (including
   * allocation failures during commit) are reported through the completion
   * handle instead.
   *
   * @param sequence Submission sequence assigned by `spawn_load()`
   * @param result Produced values or failure error; it becomes the active job's
   *        terminal result and non-empty values are published during commit
   */
  void on_job_finished(std::uint64_t sequence, load_result result) noexcept;

  /**
   * @brief Number of active jobs.
   *
   * @return Number of admitted jobs awaiting execution completion
   */
  [[nodiscard]] std::size_t active_count() const noexcept {
    std::lock_guard lock(mutex_);
    return active_.size();
  }

  /**
   * @brief Whether at least one request is waiting.
   *
   * @return True when the pending queue is non-empty
   */
  [[nodiscard]] bool has_pending() const noexcept {
    std::lock_guard lock(mutex_);
    return !pending_.empty();
  }

private:
  /** @brief Completion state shared by the coordinator and caller handle. */
  using completion_state_type = load_job::completion_state_type;

  /** @brief One queued request and its completion state. */
  struct pending_load {
    load_request request;
    std::shared_ptr<completion_state_type> completion;
  };

  /**
   * @brief Apply one admitted job's plan subgraph to the live graph.
   *
   * The caller must hold the manager state unique lock and must pass the active
   * registry entry: the job is the single commit source for its immutable plan
   * and its terminal execution result. The plan subgraph supplies definitions
   * and named edges for every node in the snapshot, while dependents outside
   * the snapshot are preserved. Values are published and the slot generation
   * advances only after the graph merge validates.
   *
   * @param job Admitted job holding the validated plan and produced values
   * @return Success, or a validation/publication error
   */
  [[nodiscard]] std::error_code commit_plan(const load_job& job);

  /**
   * @brief Write @p result to @p completion if it has not completed yet.
   *
   * @param completion Completion state to update; must be non-null
   * @param result Expected success or validation/execution error
   */
  static void complete(const std::shared_ptr<completion_state_type>& completion, load_result_type result) {
    completion->set_value(std::move(result));
  }

  /**
   * @brief Spawn the wavefront execution task for one admitted job.
   *
   * Requires @c mutex_ to be held: spawning and `close()` must not interleave,
   * otherwise a job could be admitted after the scope was closed and would
   * never run. The spawned coroutine starts asynchronously on the pool, so the
   * lock is released before any job code runs.
   *
   * @param sequence Active request sequence
   * @return Success, or the submit/lifecycle error to report through
   *         `on_job_finished()`
   *
   * @pre `mutex_` is held by the calling thread
   */
  [[nodiscard]] std::error_code spawn_job_locked(std::uint64_t sequence);

  /** @brief Manager state shared with the manager facade. */
  manager::state& state_;

  /** @brief Terminal/bindless slot table owned by the manager. */
  std::shared_ptr<slot_table> anchor_slots_;

  /** @brief Protects @c pending_ and @c active_. */
  mutable std::mutex mutex_;

  /** @brief True once the coordinator is shutting down; guarded by mutex_. */
  bool closing_ = false;

  /** @brief Owns every spawned job so destruction can join them. */
  std::optional<runtime::execution::task_scope> scope_;

  /** @brief Requests waiting for admission, in submission order. */
  std::deque<pending_load> pending_;

  /** @brief Admitted jobs awaiting execution completion, keyed by sequence. */
  std::unordered_map<std::uint64_t, load_job> active_;

  /** @brief Next submission sequence. */
  std::uint64_t next_sequence_ = 1;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
