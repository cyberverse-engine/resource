/**
 * @file load_executor.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Wavefront execution of an immutable load plan
 * @version 0.1
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_executor.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <stdexec/execution.hpp>

#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/recipe_node.hpp"
#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"
#include "cyberverse/runtime/execution/when_all.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

namespace {

/**
 * @brief Translate a stable load error reason into a thrown system error.
 *
 * Node bodies run as stdexec tasks, so a failure is reported through the
 * task's exception_ptr completion. std::system_error carries the error code
 * that the executor maps back into load_result::error.
 *
 * @param code Error code to report.
 */
[[noreturn]] void throw_load_error(std::errc code) { throw std::system_error(std::make_error_code(code)); }

/**
 * @brief Evaluate one load node and store its value in its result slot.
 *
 * Inputs are assembled in the definition's normalized dependency order. A
 * dependency is read from the result slots when it is produced by this plan,
 * otherwise from the plan's pinned materialized inputs. The input vector lives
 * in this coroutine frame, so it stays valid across the producer's suspension,
 * matching producer_base's borrowed-span contract.
 *
 * All parameters except @p values are owned by the driver coroutine, which
 * joins every node before returning; the references and the span therefore
 * stay valid for the whole node operation.
 *
 * @param plan Plan snapshot that owns the definitions.
 * @param target Node to evaluate.
 * @param index Load node URI to result-slot mapping.
 * @param values Result slots shared by the wave.
 */
stdexec::task<void> async_evaluate_node(const load_plan& plan,
                                        uri target,
                                        const std::unordered_map<uri, std::size_t>& index,
                                        std::span<std::shared_ptr<asset_data>> values) {
  const recipe_node* node = plan.sub_graph().find(target);
  if (node == nullptr || !node->definition()) {
    throw_load_error(std::errc::no_such_file_or_directory);
  }

  const std::shared_ptr<const recipe_definition> definition = node->definition();
  producer_base* producer = definition->producer();
  if (producer == nullptr) {
    throw_load_error(std::errc::invalid_argument);
  }

  std::vector<producer_base::input_data_type> inputs;
  inputs.reserve(definition->dependencies().size());
  for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
    std::shared_ptr<asset_data> input;
    const auto produced = index.find(dependency.uri);
    if (produced != index.end()) {
      input = values[produced->second];
    } else {
      const auto materialized = plan.materialized_inputs().find(dependency.uri);
      if (materialized != plan.materialized_inputs().end()) {
        input = materialized->second;
      }
    }
    if (!input) {
      throw_load_error(std::errc::no_such_file_or_directory);
    }
    inputs.emplace_back(dependency.name, std::move(input));
  }

  std::shared_ptr<asset_data> produced = co_await producer->execute(
      definition->producer_desc().version, definition->producer_desc().params, std::span{ inputs });
  if (!produced) {
    throw_load_error(std::errc::io_error);
  }
  if (produced->kind() != target.kind()) {
    throw_load_error(std::errc::invalid_argument);
  }
  values[index.at(target)] = std::move(produced);
}

} // namespace

execution_layout build_execution_layout(const load_plan& plan) {
  execution_layout layout;
  layout.index.reserve(plan.load_order().size());
  for (std::size_t position = 0; position < plan.load_order().size(); ++position) {
    layout.index.emplace(plan.load_order()[position], position);
  }

  // load_order() is dependency-first, so every produced dependency already has
  // a depth when its dependent is visited. Materialized dependencies do not
  // constrain the depth because their values are available before wave 0.
  std::unordered_map<uri, std::size_t> depth;
  depth.reserve(plan.load_order().size());
  for (uri target : plan.load_order()) {
    const recipe_node* node = plan.sub_graph().find(target);
    if (node == nullptr || !node->definition()) {
      throw std::invalid_argument("load plan node has no definition");
    }

    std::size_t node_depth = 0;
    for (const recipe_definition::dependency_type& dependency : node->definition()->dependencies()) {
      const auto produced = depth.find(dependency.uri);
      if (produced != depth.end()) {
        node_depth = std::max(node_depth, produced->second + 1);
        continue;
      }
      if (!plan.materialized_inputs().contains(dependency.uri)) {
        throw std::invalid_argument("load plan dependency is neither produced nor materialized");
      }
    }

    depth.emplace(target, node_depth);
    if (layout.waves.size() <= node_depth) {
      layout.waves.resize(node_depth + 1);
    }
    layout.waves[node_depth].push_back(target);
  }

  return layout;
}

stdexec::task<load_result> async_evaluate_plan(std::shared_ptr<const load_plan> plan,
                                               runtime::execution::scheduler& scheduler,
                                               load_execution_context context) {
  load_result result;
  if (!plan) {
    result.error = std::make_error_code(std::errc::invalid_argument);
    co_return result;
  }
  if (context.stop.stop_requested()) {
    result.error = std::make_error_code(std::errc::operation_canceled);
    co_return result;
  }

  const auto pool = scheduler.pool_scheduler();
  if (!pool) {
    // The caller must initialize the scheduler before the coordinator can start
    // a job. Report the same lifecycle error the old submit path produced.
    result.error = runtime::execution::make_error_code(runtime::execution::scheduler_errc::not_initialized);
    co_return result;
  }

  execution_layout layout;
  try {
    layout = build_execution_layout(*plan);
  } catch (const std::bad_alloc&) {
    result.error = std::make_error_code(std::errc::not_enough_memory);
    co_return result;
  } catch (const std::invalid_argument&) {
    result.error = std::make_error_code(std::errc::invalid_argument);
    co_return result;
  }

  const std::size_t total = plan->load_order().size();
  if (total == 0) {
    if (context.on_progress) {
      context.on_progress(1.0f);
    }
    co_return result;
  }

  // Result slots are indexed by load_order(), so nodes never insert into a
  // shared map concurrently. The wave join provides the happens-before edge
  // that lets the next wave read the slots.
  std::vector<std::shared_ptr<asset_data>> values(total);
  std::size_t completed = 0;

  for (const std::vector<uri>& wave : layout.waves) {
    if (context.stop.stop_requested()) {
      result.error = std::make_error_code(std::errc::operation_canceled);
      co_return result;
    }

    std::vector<stdexec::task<void>> nodes;
    nodes.reserve(wave.size());
    for (uri target : wave) {
      nodes.push_back(async_evaluate_node(*plan, target, layout.index, values));
    }

    try {
      co_await runtime::execution::async_when_all(std::move(nodes), *pool, context.stop);
    } catch (const std::system_error& error) {
      // First producer failure: the wave composition already stopped and
      // joined its siblings. Discard partial values; the plan is one atomic
      // failure domain and commit never sees a partial result.
      result.values.clear();
      result.error = error.code();
      co_return result;
    } catch (const std::bad_alloc&) {
      result.values.clear();
      result.error = std::make_error_code(std::errc::not_enough_memory);
      co_return result;
    } catch (...) {
      result.values.clear();
      result.error = std::make_error_code(std::errc::io_error);
      co_return result;
    }

    completed += wave.size();
    if (context.on_progress) {
      context.on_progress(static_cast<float>(completed) / static_cast<float>(total));
    }
  }

  // A cancellation that arrived while the last wave was running must not be
  // reported as a successful load; the caller asked to abandon the job.
  if (context.stop.stop_requested()) {
    result.error = std::make_error_code(std::errc::operation_canceled);
    co_return result;
  }

  result.values.reserve(total);
  for (std::size_t position = 0; position < total; ++position) {
    if (!values[position]) {
      result.values.clear();
      result.error = std::make_error_code(std::errc::io_error);
      co_return result;
    }
    result.values.emplace(plan->load_order()[position], std::move(values[position]));
  }
  co_return result;
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
