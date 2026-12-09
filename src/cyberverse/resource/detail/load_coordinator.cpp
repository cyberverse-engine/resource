/**
 * @file load_coordinator.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Queueing, graph validation, and commit for recipe loading
 * @version 0.1
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_coordinator.hpp"

#include <cstddef>
#include <deque>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/detail/load_claims.hpp"
#include "cyberverse/resource/detail/load_executor.hpp"
#include "cyberverse/resource/detail/load_plan_build.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

load_coordinator::load_coordinator(manager::state& state, const producer_registry& registry)
    : state_(state), registry_(registry), scope_(std::make_unique<stdexec::counting_scope>()) {}

load_coordinator::~load_coordinator() {
  {
    std::lock_guard lock(mutex_);
    closing_ = true;

    // Ask every active job to stop cooperatively. The job's public handle
    // state owns the stop source, and the executor forwards the token to the
    // running wave.
    for (auto& [sequence, active] : active_) {
      (void)sequence;
      (void)active.completion->request_stop();
    }

    // No job can be admitted after this point: pump() and spawn_job_locked()
    // both check closing_ under mutex_.
    if (scope_) {
      scope_->close();
    }
  }

  // Join every spawned job. Completion callbacks run and re-enter the
  // coordinator, so they must all finish before the manager state this
  // coordinator references is destroyed. The destructor blocks; it must not
  // run on a worker of the same pool (same constraint as scheduler::close()).
  if (scope_) {
    try {
      (void)stdexec::sync_wait(scope_->join());
    } catch (...) {
      // A destructor must not throw. All jobs are still complete at this point
      // (join waits for the scope to drain); only the join's own delivery could
      // fail, for example if the pool has already stopped.
    }
  }

  // Requests that never became active must not leave their observers waiting.
  std::deque<pending_load> leftover;
  {
    std::lock_guard lock(mutex_);
    leftover = std::move(pending_);
    pending_.clear();
  }
  for (pending_load& entry : leftover) {
    try {
      complete(entry.completion, std::unexpected(std::make_error_code(std::errc::operation_canceled)));
    } catch (...) {
      // The destructor must not throw; an observer that cannot be completed is
      // already unreachable from this coordinator.
    }
  }
}

load_coordinator::load_handle_type load_coordinator::spawn_load(load_request request) {
  auto [handle, completion] = runtime::execution::create_handle_and_state<load_result_type>();

  bool rejected = false;
  {
    std::lock_guard lock(mutex_);
    if (closing_) {
      rejected = true;
    } else {
      request.submission_sequence = next_sequence_++;
      pending_.push_back(pending_load{ .request = std::move(request), .completion = completion });
    }
  }

  if (rejected) {
    complete(completion, std::unexpected(std::make_error_code(std::errc::operation_canceled)));
    return handle;
  }

  // Admission is intentionally eager: the caller receives a handle for a
  // request that has already been planned and either completed with an error,
  // admitted as active, or deferred behind an active/pending provider.
  pump();
  return handle;
}

void load_coordinator::pump() {
  std::vector<std::pair<std::uint64_t, std::error_code>> failed_jobs;
  std::deque<pending_load> rejected;
  {
    std::lock_guard lock(mutex_);

    if (closing_) {
      // Shutdown path: no new work may start, and queued observers must be
      // completed instead of hanging forever.
      rejected = std::move(pending_);
      pending_.clear();
    } else {
      // Admission is repeated until a pass makes no progress. A deferred
      // request can become admissible after an earlier pending request is
      // admitted (for claims) or after a provider is removed as invalid.
      bool progress = true;
      while (progress) {
        progress = false;

        std::unordered_set<uri> provider_targets;
        for (const auto& [sequence, active] : active_) {
          (void)sequence;
          for (const auto& definition : active.request.definitions) {
            if (definition) {
              provider_targets.insert(definition->uri());
            }
          }
        }
        for (const pending_load& queued : pending_) {
          for (const auto& definition : queued.request.definitions) {
            if (definition) {
              provider_targets.insert(definition->uri());
            }
          }
        }

        std::deque<pending_load> deferred;
        while (!pending_.empty()) {
          pending_load next = std::move(pending_.front());
          pending_.pop_front();

          if (next.request.kind != load_request_kind::update) {
            complete(next.completion, std::unexpected(std::make_error_code(std::errc::operation_not_supported)));
            progress = true;
            continue;
          }

          std::expected<std::shared_ptr<const load_plan>, load_plan_error> plan_result;
          {
            std::shared_lock state_lock(state_.mutex);
            plan_result = build_load_plan(state_.graph, next.request, [this](uri target) {
              return state_.slots.data_of(state_.slots.find(target));
            });
          }

          if (!plan_result) {
            const load_plan_error& error = plan_result.error();
            if (error.reason == load_plan_error_reason::missing_dependency &&
                provider_targets.contains(error.dependency)) {
              // A provider is still pending/active; the live graph cannot
              // satisfy this dependency until that request commits.
              deferred.push_back(std::move(next));
              continue;
            }
            complete(next.completion, std::unexpected(error.code));
            progress = true;
            continue;
          }

          load_claims claims = derive_load_claims(**plan_result);
          bool conflict = false;
          for (const auto& [sequence, active] : active_) {
            (void)sequence;
            if (claims.conflicts_with(active.claims)) {
              conflict = true;
              break;
            }
          }
          if (conflict) {
            deferred.push_back(std::move(next));
            continue;
          }

          const std::uint64_t sequence = next.request.submission_sequence;
          active_.emplace(sequence,
                          active_load{
                              .request = std::move(next.request),
                              .plan = std::move(*plan_result),
                              .claims = std::move(claims),
                              .completion = std::move(next.completion),
                          });

          // Spawn while the lock is held so that admission and scope closure
          // cannot interleave. The job body still starts asynchronously on the
          // pool after the lock is released.
          const std::error_code spawn_error = spawn_job_locked(sequence);
          if (spawn_error) {
            failed_jobs.emplace_back(sequence, spawn_error);
          }
          progress = true;
        }

        pending_ = std::move(deferred);
      }
    }
  }

  for (pending_load& entry : rejected) {
    complete(entry.completion, std::unexpected(std::make_error_code(std::errc::operation_canceled)));
  }
  for (const auto& [sequence, error] : failed_jobs) {
    // Route a spawn failure through the normal completion path so the active
    // entry is erased and the observer is completed exactly once.
    on_job_finished(sequence, load_result{ .error = error });
  }
}

void load_coordinator::on_job_finished(std::uint64_t sequence, load_result result) noexcept {
  std::shared_ptr<completion_state_type> completion;
  load_result_type outcome;

  try {
    std::lock_guard lock(mutex_);
    auto active = active_.find(sequence);
    if (active == active_.end()) {
      return;
    }

    completion = active->second.completion;
    if (result.error) {
      outcome = std::unexpected(result.error);
    } else {
      std::unique_lock state_lock(state_.mutex);
      std::error_code commit_error;
      try {
        commit_error = commit_plan(active->second.plan, result);
      } catch (const std::bad_alloc&) {
        commit_error = std::make_error_code(std::errc::not_enough_memory);
      } catch (...) {
        commit_error = std::make_error_code(std::errc::io_error);
      }
      state_lock.unlock();
      outcome = commit_error ? load_result_type{ std::unexpected(commit_error) } : load_result_type{};
    }

    active_.erase(active);
  } catch (...) {
    // Failure while updating coordinator bookkeeping: report a stable error
    // instead of unwinding into the stdexec receiver.
    if (completion) {
      try {
        complete(completion, std::unexpected(std::make_error_code(std::errc::io_error)));
      } catch (...) {
      }
    }
    return;
  }

  try {
    complete(completion, std::move(outcome));
  } catch (...) {
  }
  try {
    pump();
  } catch (...) {
  }
}

std::size_t load_coordinator::active_count() const noexcept {
  std::lock_guard lock(mutex_);
  return active_.size();
}

bool load_coordinator::has_pending() const noexcept {
  std::lock_guard lock(mutex_);
  return !pending_.empty();
}

void load_coordinator::complete(const std::shared_ptr<completion_state_type>& completion, load_result_type result) {
  completion->set_value(std::move(result));
}

std::error_code load_coordinator::spawn_job_locked(std::uint64_t sequence) {
  const auto active = active_.find(sequence);
  if (active == active_.end()) {
    return {};
  }

  const active_load& job = active->second;
  auto& scheduler = runtime::execution::default_scheduler();
  const auto pool = scheduler.pool_scheduler();
  if (!pool) {
    // The caller must initialize the global scheduler before submitting work.
    return runtime::execution::make_error_code(runtime::execution::scheduler_errc::not_initialized);
  }

  load_execution_context context;
  context.stop = job.completion->stop_token();
  context.on_progress = [completion = job.completion](float value) {
    completion->set_progress(value);
  };

  auto task = async_evaluate_plan(job.plan, scheduler, std::move(context));
  auto work = stdexec::then(std::move(task), [this, sequence](load_result result) noexcept {
    on_job_finished(sequence, std::move(result));
  });
  auto error_handled = stdexec::upon_error(std::move(work), [this, sequence](std::exception_ptr) noexcept {
    on_job_finished(sequence, load_result{ .error = std::make_error_code(std::errc::io_error) });
  });
  // A stopped job means the execution context was torn down (for example the
  // pool began shutting down while the join sender was scheduled). Route it
  // through the completion path so the observer never waits forever.
  auto terminal = stdexec::upon_stopped(std::move(error_handled), [this, sequence]() noexcept {
    on_job_finished(sequence, load_result{ .error = std::make_error_code(std::errc::operation_canceled) });
  });

  try {
    // starts_on defers the job body to the pool, so no job code runs while the
    // coordinator mutex is held.
    stdexec::spawn(stdexec::starts_on(*pool, std::move(terminal)), scope_->get_token());
  } catch (const std::bad_alloc&) {
    return runtime::execution::make_error_code(runtime::execution::scheduler_errc::submit_failed);
  } catch (...) {
    return runtime::execution::make_error_code(runtime::execution::scheduler_errc::submit_failed);
  }
  return {};
}

std::error_code load_coordinator::commit_plan(const std::shared_ptr<const load_plan>& plan, const load_result& result) {
  if (!plan) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Values must be produced only for plan load nodes. Execution must cover the
  // whole plan, never publish a subset; empty values are valid only for an
  // empty/no-op plan.
  if (!result.values.empty()) {
    for (const auto& [target, data] : result.values) {
      if (!data || !plan->load_nodes().contains(target)) {
        return std::make_error_code(std::errc::invalid_argument);
      }
    }
    if (result.values.size() != plan->load_nodes().size()) {
      return std::make_error_code(std::errc::invalid_argument);
    }
  } else if (!plan->load_nodes().empty()) {
    // A non-empty plan must produce every load node. Empty values are valid
    // only for an empty/no-op plan.
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Graph merge is the structural commit. Validation above happens first so a
  // bad publication set cannot leave the graph changed.
  if (!state_.graph.merge_sub_graph(plan->sub_graph())) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (result.values.empty()) {
    return {};
  }

  // TODO(transaction): if a slot allocation throws here, the graph merge has
  // already been applied. The graph + publication + generation rollback remains
  // unimplemented; this path currently provides only basic exception safety.
  try {
    for (const auto& [target, data] : result.values) {
      state_.slots.publish(target, data);
    }
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  // One commit batch is one published-table version, even when several slots
  // were replaced. Nothing after this point can fail.
  state_.slots.advance_generation();
  return {};
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
