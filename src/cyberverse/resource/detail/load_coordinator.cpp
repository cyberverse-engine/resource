/**
 * @file load_coordinator.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Queueing, graph validation, and commit for recipe loading
 * @version 0.2
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_coordinator.hpp"

#include <cassert>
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
#include "cyberverse/resource/detail/slot_table.hpp"
#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/runtime/execution/error.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

load_coordinator::load_coordinator(manager::state& state, std::shared_ptr<slot_table> anchor_slots)
    : state_(state), anchor_slots_(std::move(anchor_slots)) {
  assert(anchor_slots_ != nullptr);
}

load_coordinator::~load_coordinator() {
  {
    std::lock_guard lock(mutex_);
    closing_ = true;

    // Ask every active job to stop cooperatively. The job's completion state
    // owns the stop source, and the executor forwards the token to the running
    // wave.
    for (auto& [sequence, job] : active_) {
      (void)sequence;
      (void)job.completion->request_stop();
    }

    // No job can be admitted after this point: pump() and spawn_job_locked()
    // both check closing_ under mutex_. Closing the scope rejects new
    // submissions; the join below waits for the accepted ones.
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
      scope_->join();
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
        for (const auto& [sequence, job] : active_) {
          (void)sequence;
          for (const auto& definition : job.request.definitions) {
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

          std::expected<std::shared_ptr<const load_plan>, load_plan_error> plan_result;
          {
            std::shared_lock state_lock(state_.mutex);
            const published_data_lookup published_data = [this](uri target) {
              return anchor_slots_->published_owner(target);
            };
            switch (next.request.kind) {
            case load_request_kind::update:
              plan_result = build_load_plan(state_.graph, next.request, published_data);
              break;
            case load_request_kind::acquire:
              plan_result = build_acquire_plan(state_.graph, next.request.targets, published_data);
              break;
            case load_request_kind::reload:
              plan_result = std::unexpected(load_plan_error{
                  .code = std::make_error_code(std::errc::operation_not_supported),
                  .reason = load_plan_error_reason::unsupported_request,
              });
              break;
            }
          }

          if (!plan_result) {
            const load_plan_error& error = plan_result.error();
            const bool provided_by_pending =
                (error.reason == load_plan_error_reason::missing_dependency &&
                 provider_targets.contains(error.dependency)) ||
                (error.reason == load_plan_error_reason::unknown_target && provider_targets.contains(error.target));
            if (provided_by_pending) {
              // A provider is still pending/active; the live graph cannot
              // satisfy this dependency/target until that request commits.
              deferred.push_back(std::move(next));
              continue;
            }
            complete(next.completion, std::unexpected(error.code));
            progress = true;
            continue;
          }

          // A caller may have cancelled this request while it was deferred.
          // Skip the dispatch entirely: the executor's head check would return
          // operation_canceled immediately, so the observable outcome is the
          // same and the pool never starts a job that is already abandoned.
          // The check sits after planning so an invalid plan still reports its
          // own error, and it is advisory: cancellation can still arrive after
          // admission, where the running task observes it through the stop
          // token.
          if (next.completion->stop_requested()) {
            complete(next.completion, std::unexpected(std::make_error_code(std::errc::operation_canceled)));
            progress = true;
            continue;
          }

          load_claims claims = derive_load_claims(**plan_result);
          bool conflict = false;
          for (const auto& [sequence, job] : active_) {
            (void)sequence;
            if (claims.conflicts_with(job.claims)) {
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
                          load_job{
                              .request = std::move(next.request),
                              .plan = std::move(*plan_result),
                              .claims = std::move(claims),
                              .result = {},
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

    load_job& job = active->second;
    // The coordinator owns the job from admission until commit: a completion
    // callback must find a fresh job, because the previous (and only) terminal
    // transition erases it. Reaching a terminal state here would mean the
    // execution reported twice.
    assert(job.state == load_job_state::running);
    completion = job.completion;
    job.result = std::move(result);

    if (job.result.error) {
      // A cancelled execution is not a failure of the job itself: keep the two
      // terminal states distinct so the recorded lifecycle matches why the job
      // ended.
      const bool cancelled = job.result.error == std::make_error_code(std::errc::operation_canceled);
      job.state = cancelled ? load_job_state::cancelled : load_job_state::failed;
      outcome = std::unexpected(job.result.error);
    } else {
      job.state = load_job_state::committing;
      std::unique_lock state_lock(state_.mutex);
      std::error_code commit_error;
      try {
        commit_error = commit_plan(job);
      } catch (const std::bad_alloc&) {
        commit_error = std::make_error_code(std::errc::not_enough_memory);
      } catch (...) {
        commit_error = std::make_error_code(std::errc::io_error);
      }
      state_lock.unlock();
      if (commit_error) {
        job.state = load_job_state::failed;
        outcome = load_result_type{ std::unexpected(commit_error) };
      } else {
        job.state = load_job_state::completed;
      }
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

std::error_code load_coordinator::spawn_job_locked(std::uint64_t sequence) {
  const auto active = active_.find(sequence);
  if (active == active_.end()) {
    return {};
  }

  const load_job& job = active->second;
  auto& scheduler = runtime::execution::default_scheduler();

  // The coordinator owns one child scope for all of its jobs. It is created on
  // first use because a manager may be constructed before the global scheduler
  // is initialized; the scope keeps the pool handle and is drained by
  // scheduler::close() even if the manager outlives the scheduler object.
  if (!scope_) {
    try {
      auto created = scheduler.make_scope();
      if (!created) {
        return runtime::execution::make_error_code(runtime::execution::scheduler_errc::not_initialized);
      }
      scope_.emplace(std::move(*created));
    } catch (const std::system_error& error) {
      // A manager may be used before default_scheduler().init(); the scheduler
      // throws instead of returning an error code, so translate it back into
      // the coordinator's error-code contract.
      return error.code();
    }
  }

  const auto pool = scope_->scheduler();
  if (!pool) {
    // The scheduler began closing between scope creation and this submission.
    return runtime::execution::make_error_code(runtime::execution::scheduler_errc::closed);
  }

  load_execution_context context;
  context.stop = job.completion->stop_token();
  context.on_progress = [completion = job.completion](float value) {
    completion->set_progress(value);
  };

  auto task = async_evaluate_plan(job.plan, *pool, std::move(context));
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

  // task_scope::submit defers the job body to the pool, so no job code runs
  // while the coordinator mutex is held.
  return scope_->submit(std::move(terminal));
}

std::error_code load_coordinator::commit_plan(const load_job& job) {
  const std::shared_ptr<const load_plan>& plan = job.plan;
  const load_result& result = job.result;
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

  // TODO(transaction): commit is not atomic. `merge_sub_graph` mutates the graph
  // before publication and gives only the basic guarantee: a `bad_alloc` while
  // it removes old edges or installs new nodes/edges can leave a partially
  // merged graph. The graph revision is advanced immediately after a successful
  // merge, so a later publication failure leaves the graph and its revision
  // changed while the asset generation is not advanced. Publication is the
  // second half of the same transaction and can also fail after some slots were
  // already replaced. Completing this needs a staged merge/publication applied
  // atomically (or rolled back on failure) before revision/generation
  // advancement.
  // Graph merge is the structural commit. Validation above happens first so a
  // bad publication set cannot leave the graph changed. Only an update changes
  // definitions/topology; an acquire plan was derived from the committed graph
  // and publishes values without merging that graph back into itself.
  std::vector<uri> downgraded_uris;
  if (job.request.kind == load_request_kind::update) {
    // Role changes must be explicit. A terminal recipe may only become
    // intermediate when no live anchor owns its slot; otherwise existing
    // anchors would silently point at a resource that no longer accepts
    // requests. The state unique lock is held here, and make_anchor keeps
    // its state shared lock across slot creation, so no new URI owner can be
    // created between this check and the retirement below.
    for (const auto& definition : job.request.definitions) {
      if (!definition) {
        continue;
      }
      const recipe_node* existing = state_.graph.find(definition->uri());
      const desc::recipe_role old_role = existing != nullptr && existing->definition() != nullptr
                                             ? existing->definition()->role()
                                             : definition->role();
      if (old_role == definition->role()) {
        continue;
      }
      if (definition->role() == desc::recipe_role::intermediate) {
        if (anchor_slots_->uri_slot_has_owners(definition->uri())) {
          return std::make_error_code(std::errc::device_or_resource_busy);
        }
        downgraded_uris.push_back(definition->uri());
      }
    }
    if (!state_.graph.merge_sub_graph(plan->sub_graph())) {
      return std::make_error_code(std::errc::invalid_argument);
    }
    // The merge stamped every node it wrote with revision() + 1. Advance the
    // graph to that same value so updated nodes compare equal to the graph
    // revision; acquire commits never touch graph revision.
    state_.graph.advance_revision();
  }

  for (uri target : downgraded_uris) {
    // Pre-validation under the state unique lock guarantees the slot is still
    // unowned here. If a slot appeared concurrently, reject instead of leaving
    // anchors pointing at a non-persistent slot.
    if (!anchor_slots_->retire_uri_slot(target)) {
      return std::make_error_code(std::errc::device_or_resource_busy);
    }
  }

  // Only terminal recipes are persistent resources. Ensure their stable URI
  // slots exist even when this commit produced no new version for them; the
  // intermediate outputs below stay transient in the load plan.
  try {
    state_.graph.for_each_node([this](const recipe_node& node) {
      const std::shared_ptr<const recipe_definition> definition = node.definition();
      if (definition && definition->role() == desc::recipe_role::terminal) {
        anchor_slots_->ensure_uri_slot(node.uri());
      }
    });
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  if (result.values.empty()) {
    return {};
  }

  // Second half of the transaction; see the TODO above.
  try {
    for (const auto& [target, data] : result.values) {
      const recipe_node* node = state_.graph.find(target);
      if (node == nullptr || node->definition() == nullptr ||
          node->definition()->role() != desc::recipe_role::terminal) {
        // Intermediate outputs live only in this plan. They are never
        // published to a URI slot.
        continue;
      }
      if (!data) {
        return std::make_error_code(std::errc::invalid_argument);
      }
      anchor_slots_->publish(target, data);
    }
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  return {};
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
