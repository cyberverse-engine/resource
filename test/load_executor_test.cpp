/**
 * @file load_executor_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Tests for wavefront load-plan execution
 * @version 0.1
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <stdexec/execution.hpp>

#include "cyberverse/resource.hpp"
#include "cyberverse/resource/detail/load_executor.hpp"
#include "cyberverse/resource/detail/load_job.hpp"
#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/load_plan_build.hpp"
#include "cyberverse/resource/detail/producer_registry.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/runtime/execution/error.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

namespace load_executor_test {

struct material_data_stub {
  int value = 0;
};

struct wrong_data_stub {
  int value = 0;
};

} // namespace load_executor_test

namespace {

using cyberverse::resource::kind;
using cyberverse::resource::make_shared_owner;
using cyberverse::resource::must_make_uri;
using cyberverse::resource::producer_base;
using cyberverse::resource::shared_owner;
using cyberverse::resource::uri;
using cyberverse::resource::desc::producer;
using cyberverse::resource::desc::recipe_role;
using cyberverse::resource::detail::async_evaluate_plan;
using cyberverse::resource::detail::build_acquire_plan;
using cyberverse::resource::detail::build_execution_layout;
using cyberverse::resource::detail::execution_layout;
using cyberverse::resource::detail::load_execution_context;
using cyberverse::resource::detail::load_plan;
using cyberverse::resource::detail::load_plan_error_reason;
using cyberverse::resource::detail::load_result;
using cyberverse::resource::detail::published_data_lookup;
using cyberverse::resource::detail::recipe_definition;
using cyberverse::resource::detail::recipe_graph;
using cyberverse::runtime::execution::pool_scheduler;
using cyberverse::runtime::execution::scheduler;
using cyberverse::runtime::execution::scheduler_errc;
using cyberverse::runtime::execution::scheduler_init_options;
using cyberverse::runtime::execution::task_scope;

/** @brief Retry/scheduling helper shared by the spinning test producers. */
[[nodiscard]] bool past_deadline(const std::chrono::steady_clock::time_point& deadline) {
  return std::chrono::steady_clock::now() > deadline;
}

/**
 * @brief Producer whose behavior is selected by the test.
 *
 * All coordination state is atomic because producers run on pool workers.
 * Every wait is bounded by a deadline so a broken executor fails the test
 * instead of hanging it.
 */
class executor_producer final : public producer_base {
public:
  /** @brief Behavior of one execute() call. */
  enum class behavior {
    /** @brief Produce a value immediately. */
    success,
    /** @brief Throw a runtime_error immediately. */
    throw_now,
    /** @brief Return a null owner. */
    null_result,
    /** @brief Wait until `expected` concurrent calls arrived, then succeed. */
    rendezvous,
    /** @brief Wait for cooperative cancellation, then succeed. */
    wait_for_stop,
    /** @brief Wait until the peer started, then throw. */
    throw_after_peer,
    /** @brief Return an asset whose kind does not match the target. */
    wrong_kind,
  };

  [[nodiscard]] bool validate(std::uint32_t, const params_type&, std::span<input_declaration_type>) const override {
    return true;
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type&) const override {
    return {};
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type> inputs) const override {
    calls.fetch_add(1);
    {
      std::lock_guard lock(input_mutex);
      last_input_names.clear();
      last_input_values.clear();
      for (const producer_base::input_data_type& input : inputs) {
        last_input_names.push_back(input.name);
        last_input_values.push_back(input.value);
      }
    }
    switch (mode) {
    case behavior::throw_now:
      throw std::runtime_error("executor producer failure");
    case behavior::null_result:
      co_return nullptr;
    case behavior::rendezvous: {
      arrived.fetch_add(1);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (arrived.load() < expected) {
        if (past_deadline(deadline)) {
          throw std::runtime_error("executor nodes did not run concurrently");
        }
        co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
      }
      break;
    }
    case behavior::throw_after_peer: {
      started.store(true);
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!peer_started->load()) {
        if (past_deadline(deadline)) {
          throw std::runtime_error("peer producer never started");
        }
        co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
      }
      throw std::runtime_error("executor producer failure");
    }
    case behavior::wait_for_stop: {
      started.store(true);
      const auto token = co_await stdexec::get_stop_token();
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!token.stop_requested()) {
        if (past_deadline(deadline)) {
          break;
        }
        co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
      }
      observed_stop.store(token.stop_requested());
      break;
    }
    case behavior::wrong_kind:
      co_return cyberverse::resource::make_shared_owner(
          std::make_shared<load_executor_test::wrong_data_stub>(load_executor_test::wrong_data_stub{ .value = 9 }));
    case behavior::success:
      break;
    }
    co_return cyberverse::resource::make_shared_owner(
        std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 1 }));
  }

  /** @brief Selected behavior for the next calls. */
  behavior mode = behavior::success;
  /** @brief Number of execute() calls. */
  mutable std::atomic<int> calls{ 0 };
  /** @brief Number of concurrent arrivals for the rendezvous behavior. */
  mutable std::atomic<int> arrived{ 0 };
  /** @brief Required concurrent arrivals for the rendezvous behavior. */
  int expected = 2;
  /** @brief Set when the producer body started. */
  mutable std::atomic<bool> started{ false };
  /** @brief Set once the wait_for_stop behavior observed its token. */
  mutable std::atomic<bool> observed_stop{ false };
  /** @brief Peer flag polled by throw_after_peer. */
  const std::atomic<bool>* peer_started = nullptr;
  /** @brief Input names captured by the most recent execute() call. */
  mutable std::mutex input_mutex;
  mutable std::vector<std::string> last_input_names;
  mutable std::vector<std::shared_ptr<const cyberverse::resource::shared_owner>> last_input_values;
};

/** @brief Build one immutable definition with the standard test producer. */
[[nodiscard]] std::shared_ptr<const recipe_definition>
make_definition(uri target, std::vector<recipe_definition::dependency_type> dependencies, producer_base* producer) {
  return std::make_shared<const recipe_definition>(
      target,
      target.kind(),
      recipe_role::terminal,
      std::move(dependencies),
      producer,
      cyberverse::resource::desc::producer{ .id = "test.producer", .version = 1, .params = {} });
}

/**
 * @brief Build a validated plan from complete definitions.
 *
 * The subgraph is dependency-closed: every definition is added first, then all
 * named edges, matching how the plan builder hands a closure to a load_plan.
 */
[[nodiscard]] std::shared_ptr<const load_plan>
make_plan(std::vector<std::shared_ptr<const recipe_definition>> definitions,
          std::vector<uri> load_order,
          load_plan::input_map materialized_inputs = {}) {
  auto sub_graph = std::make_unique<recipe_graph>();
  for (const auto& definition : definitions) {
    (void)sub_graph->add_node(definition->uri(), definition);
  }
  for (const auto& definition : definitions) {
    for (const auto& dependency : definition->dependencies()) {
      (void)sub_graph->add_dependency(definition->uri(), dependency.name, dependency.uri);
    }
  }

  load_plan::uri_set load_nodes{ load_order.begin(), load_order.end() };
  load_plan::uri_set dirty_nodes = load_nodes;
  return std::make_shared<const load_plan>(std::move(sub_graph),
                                           std::move(dirty_nodes),
                                           std::move(load_nodes),
                                           std::move(materialized_inputs),
                                           std::move(load_order));
}

/** @brief Build a dependency-closed graph from complete definitions. */
[[nodiscard]] std::unique_ptr<recipe_graph>
make_graph(const std::vector<std::shared_ptr<const recipe_definition>>& definitions) {
  auto graph = std::make_unique<recipe_graph>();
  for (const auto& definition : definitions) {
    (void)graph->add_node(definition->uri(), definition);
  }
  for (const auto& definition : definitions) {
    for (const auto& dependency : definition->dependencies()) {
      (void)graph->add_dependency(definition->uri(), dependency.name, dependency.uri);
    }
  }
  return graph;
}

/** @brief Run a plan to completion on the calling thread. */
[[nodiscard]] load_result
run_plan(const std::shared_ptr<const load_plan>& plan, pool_scheduler sched, load_execution_context context = {}) {
  auto [result] = stdexec::sync_wait(async_evaluate_plan(plan, sched, std::move(context))).value();
  return std::move(result);
}

} // namespace

TEST_CASE("build_execution_layout groups a chain into one node per wave", "[resource][executor]") {
  executor_producer producer;
  const uri a = must_make_uri("@material/cyberverse-engine/layout_a");
  const uri b = must_make_uri("@material/cyberverse-engine/layout_b");
  const uri c = must_make_uri("@material/cyberverse-engine/layout_c");

  const auto plan = make_plan({ make_definition(a, {}, &producer),
                                make_definition(b, { { "input", a } }, &producer),
                                make_definition(c, { { "input", b } }, &producer) },
                              { a, b, c });

  const execution_layout layout = build_execution_layout(*plan);
  REQUIRE(layout.waves.size() == 3);
  CHECK(layout.waves[0] == std::vector<uri>{ a });
  CHECK(layout.waves[1] == std::vector<uri>{ b });
  CHECK(layout.waves[2] == std::vector<uri>{ c });
  CHECK(layout.index.at(a) == 0);
  CHECK(layout.index.at(b) == 1);
  CHECK(layout.index.at(c) == 2);
}

TEST_CASE("build_execution_layout puts independent siblings in one wave", "[resource][executor]") {
  executor_producer producer;
  const uri root = must_make_uri("@material/cyberverse-engine/layout_root");
  const uri left = must_make_uri("@material/cyberverse-engine/layout_left");
  const uri right = must_make_uri("@material/cyberverse-engine/layout_right");
  const uri sink = must_make_uri("@material/cyberverse-engine/layout_sink");

  const auto plan = make_plan({ make_definition(root, {}, &producer),
                                make_definition(left, { { "input", root } }, &producer),
                                make_definition(right, { { "input", root } }, &producer),
                                make_definition(sink, { { "left", left }, { "right", right } }, &producer) },
                              { root, left, right, sink });

  const execution_layout layout = build_execution_layout(*plan);
  REQUIRE(layout.waves.size() == 3);
  REQUIRE(layout.waves[0].size() == 1);
  CHECK(layout.waves[0][0] == root);
  REQUIRE(layout.waves[1].size() == 2);
  CHECK(layout.waves[1][0] == left);
  CHECK(layout.waves[1][1] == right);
  REQUIRE(layout.waves[2].size() == 1);
  CHECK(layout.waves[2][0] == sink);
}

TEST_CASE("build_execution_layout keeps materialized dependencies out of the waves", "[resource][executor]") {
  executor_producer producer;
  const uri input = must_make_uri("@material/cyberverse-engine/layout_materialized");
  const uri target = must_make_uri("@material/cyberverse-engine/layout_consumer");

  const auto value = make_shared_owner(
      std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 7 }));
  const auto plan =
      make_plan({ make_definition(input, {}, &producer), make_definition(target, { { "input", input } }, &producer) },
                { target },
                load_plan::input_map{ { input, value } });

  const execution_layout layout = build_execution_layout(*plan);
  REQUIRE(layout.waves.size() == 1);
  CHECK(layout.waves[0] == std::vector<uri>{ target });
  CHECK(layout.index.size() == 1);
}

TEST_CASE("build_execution_layout of an empty plan has no waves", "[resource][executor]") {
  const auto plan = make_plan({}, {});
  const execution_layout layout = build_execution_layout(*plan);
  CHECK(layout.waves.empty());
  CHECK(layout.index.empty());
}

TEST_CASE("async_evaluate_plan produces every load value in order", "[resource][executor]") {
  executor_producer producer;
  const uri root = must_make_uri("@material/cyberverse-engine/exec_root");
  const uri left = must_make_uri("@material/cyberverse-engine/exec_left");
  const uri right = must_make_uri("@material/cyberverse-engine/exec_right");
  const uri sink = must_make_uri("@material/cyberverse-engine/exec_sink");

  const auto plan = make_plan({ make_definition(root, {}, &producer),
                                make_definition(left, { { "input", root } }, &producer),
                                make_definition(right, { { "input", root } }, &producer),
                                make_definition(sink, { { "left", left }, { "right", right } }, &producer) },
                              { root, left, right, sink });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());

  float progress = 0.0f;
  load_execution_context context;
  context.on_progress = [&progress](float value) {
    progress = value;
  };

  const load_result result = run_plan(plan, sched_scope->scheduler().value(), std::move(context));
  REQUIRE_FALSE(result.error);
  REQUIRE(result.values.size() == 4);
  for (uri target : { root, left, right, sink }) {
    CHECK(result.values.at(target) != nullptr);
  }
  CHECK(progress == 1.0f);
  CHECK(producer.calls.load() == 4);
}

TEST_CASE("async_evaluate_plan runs independent nodes concurrently", "[resource][executor]") {
  executor_producer producer;
  producer.mode = executor_producer::behavior::rendezvous;
  producer.expected = 2;

  const uri first = must_make_uri("@material/cyberverse-engine/exec_parallel_first");
  const uri second = must_make_uri("@material/cyberverse-engine/exec_parallel_second");
  const auto plan =
      make_plan({ make_definition(first, {}, &producer), make_definition(second, {}, &producer) }, { first, second });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 2 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());

  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  CHECK(result.values.size() == 2);
  CHECK(producer.arrived.load() == 2);
}

TEST_CASE("async_evaluate_plan stops siblings and skips later waves on failure", "[resource][executor]") {
  executor_producer failing;
  failing.mode = executor_producer::behavior::throw_after_peer;
  executor_producer stopping;
  stopping.mode = executor_producer::behavior::wait_for_stop;
  failing.peer_started = &stopping.started;

  const uri bad = must_make_uri("@material/cyberverse-engine/exec_failing_root");
  const uri slow = must_make_uri("@material/cyberverse-engine/exec_stopping_root");
  const uri later = must_make_uri("@material/cyberverse-engine/exec_later_node");

  const auto plan = make_plan({ make_definition(bad, {}, &failing),
                                make_definition(slow, {}, &stopping),
                                make_definition(later, { { "input", bad } }, &failing) },
                              { bad, slow, later });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 2 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());

  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  CHECK(result.error == std::make_error_code(std::errc::io_error));
  CHECK(result.values.empty());
  // The sibling observed cooperative cancellation and the dependent wave never
  // started: the failing producer is the only one called on the later node.
  CHECK(stopping.observed_stop.load());
  CHECK(failing.calls.load() == 1);
}

TEST_CASE("async_evaluate_plan does not start nodes for an already cancelled job", "[resource][executor]") {
  executor_producer producer;
  const uri target = must_make_uri("@material/cyberverse-engine/exec_cancelled");
  const auto plan = make_plan({ make_definition(target, {}, &producer) }, { target });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());

  stdexec::inplace_stop_source source;
  REQUIRE(source.request_stop());

  load_execution_context context;
  context.stop = source.get_token();
  const load_result result = run_plan(plan, sched_scope->scheduler().value(), std::move(context));

  CHECK(result.error == std::make_error_code(std::errc::operation_canceled));
  CHECK(producer.calls.load() == 0);
}

TEST_CASE("async_evaluate_plan rejects a null plan", "[resource][executor]") {
  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(nullptr, sched_scope->scheduler().value());
  CHECK(result.error == std::make_error_code(std::errc::invalid_argument));
}

TEST_CASE("async_evaluate_plan maps a null producer result to io_error", "[resource][executor]") {
  executor_producer producer;
  producer.mode = executor_producer::behavior::null_result;
  const uri target = must_make_uri("@material/cyberverse-engine/exec_null_result");
  const auto plan = make_plan({ make_definition(target, {}, &producer) }, { target });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());

  CHECK(result.error == std::make_error_code(std::errc::io_error));
  CHECK(result.values.empty());
}

TEST_CASE("async_evaluate_plan observes cancellation while a wave is running", "[resource][executor]") {
  executor_producer producer;
  producer.mode = executor_producer::behavior::wait_for_stop;
  const uri target = must_make_uri("@material/cyberverse-engine/exec_running_cancel");
  const auto plan = make_plan({ make_definition(target, {}, &producer) }, { target });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());

  stdexec::inplace_stop_source source;
  load_execution_context context;
  context.stop = source.get_token();

  load_result result;
  std::thread runner([&] {
    result = run_plan(plan, sched_scope->scheduler().value(), std::move(context));
  });

  while (!producer.started.load()) {
    std::this_thread::yield();
  }
  REQUIRE(source.request_stop());
  runner.join();

  CHECK(result.error == std::make_error_code(std::errc::operation_canceled));
  CHECK(producer.observed_stop.load());
}

TEST_CASE("async_evaluate_plan passes dependency values by input name", "[resource][executor]") {
  executor_producer root_producer;
  executor_producer sink_producer;
  const uri root = must_make_uri("@material/cyberverse-engine/input_root");
  const uri sink = must_make_uri("@material/cyberverse-engine/input_sink");
  const auto plan = make_plan(
      { make_definition(root, {}, &root_producer), make_definition(sink, { { "material", root } }, &sink_producer) },
      { root, sink });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 2 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  const auto root_value = result.values.at(root);
  REQUIRE(root_value != nullptr);

  std::lock_guard lock(sink_producer.input_mutex);
  REQUIRE(sink_producer.last_input_names == std::vector<std::string>{ "material" });
  REQUIRE(sink_producer.last_input_values.size() == 1);
  CHECK(sink_producer.last_input_values[0] == root_value);
}

TEST_CASE("async_evaluate_plan passes pinned materialized inputs", "[resource][executor]") {
  executor_producer producer;
  const uri input = must_make_uri("@material/cyberverse-engine/exec_materialized_input");
  const uri target = must_make_uri("@material/cyberverse-engine/exec_materialized_target");
  const auto pinned = make_shared_owner(
      std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 41 }));
  const auto plan =
      make_plan({ make_definition(input, {}, &producer), make_definition(target, { { "input", input } }, &producer) },
                { target },
                load_plan::input_map{ { input, pinned } });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  REQUIRE(result.values.size() == 1);
  std::lock_guard lock(producer.input_mutex);
  REQUIRE(producer.last_input_names == std::vector<std::string>{ "input" });
  REQUIRE(producer.last_input_values.size() == 1);
  CHECK(producer.last_input_values[0] == pinned);
}

TEST_CASE("async_evaluate_plan reports monotonically increasing wave progress", "[resource][executor]") {
  executor_producer producer;
  const uri a = must_make_uri("@material/cyberverse-engine/progress_a");
  const uri b = must_make_uri("@material/cyberverse-engine/progress_b");
  const uri c = must_make_uri("@material/cyberverse-engine/progress_c");
  const auto plan = make_plan({ make_definition(a, {}, &producer),
                                make_definition(b, { { "a", a } }, &producer),
                                make_definition(c, { { "b", b } }, &producer) },
                              { a, b, c });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  std::vector<float> progress;
  load_execution_context context;
  context.on_progress = [&progress](float value) {
    progress.push_back(value);
  };

  const load_result result = run_plan(plan, sched_scope->scheduler().value(), std::move(context));
  REQUIRE_FALSE(result.error);
  REQUIRE(progress.size() == 3);
  CHECK(progress[0] > 0.0f);
  CHECK(progress[0] < progress[1]);
  CHECK(progress[1] < progress[2]);
  CHECK(progress.back() == 1.0f);

  std::vector<float> empty_progress;
  load_execution_context empty_context;
  empty_context.on_progress = [&empty_progress](float value) {
    empty_progress.push_back(value);
  };
  const load_result empty_result =
      run_plan(make_plan({}, {}), sched_scope->scheduler().value(), std::move(empty_context));
  REQUIRE_FALSE(empty_result.error);
  CHECK(empty_result.values.empty());
  CHECK(empty_progress == std::vector<float>{ 1.0f });
}

TEST_CASE("async_evaluate_plan discards a successful wave when a later wave fails", "[resource][executor]") {
  executor_producer upstream;
  executor_producer failing;
  failing.mode = executor_producer::behavior::throw_now;
  const uri first = must_make_uri("@material/cyberverse-engine/late_failure_upstream");
  const uri second = must_make_uri("@material/cyberverse-engine/late_failure_sink");
  const auto plan =
      make_plan({ make_definition(first, {}, &upstream), make_definition(second, { { "first", first } }, &failing) },
                { first, second });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  CHECK(result.error == std::make_error_code(std::errc::io_error));
  CHECK(result.values.empty());
  CHECK(upstream.calls.load() == 1);
  CHECK(failing.calls.load() == 1);
}

TEST_CASE("async_evaluate_plan cancels between waves", "[resource][executor]") {
  executor_producer blocking;
  blocking.mode = executor_producer::behavior::wait_for_stop;
  executor_producer later;
  const uri first = must_make_uri("@material/cyberverse-engine/between_wave_first");
  const uri second = must_make_uri("@material/cyberverse-engine/between_wave_second");
  const auto plan =
      make_plan({ make_definition(first, {}, &blocking), make_definition(second, { { "first", first } }, &later) },
                { first, second });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  stdexec::inplace_stop_source source;
  load_execution_context context;
  context.stop = source.get_token();

  load_result result;
  std::thread runner([&] {
    result = run_plan(plan, sched_scope->scheduler().value(), std::move(context));
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!blocking.started.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  REQUIRE(blocking.started.load());
  REQUIRE(source.request_stop());
  runner.join();

  CHECK(result.error == std::make_error_code(std::errc::operation_canceled));
  CHECK(later.calls.load() == 0);
  CHECK(blocking.observed_stop.load());
}

TEST_CASE("async_evaluate_plan assigns the recipe kind to a producer owner", "[resource][executor]") {
  executor_producer producer;
  producer.mode = executor_producer::behavior::wrong_kind;
  const uri target = must_make_uri("@material/cyberverse-engine/exec_wrong_kind");
  const auto plan = make_plan({ make_definition(target, {}, &producer) }, { target });

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  REQUIRE(result.values.contains(target));
  REQUIRE(result.values.at(target) != nullptr);
  CHECK(result.values.at(target)->cast<load_executor_test::material_data_stub>() == nullptr);
}

TEST_CASE("build_acquire_plan loads a missing target closure", "[resource][executor]") {
  executor_producer producer;
  const uri a = must_make_uri("@material/cyberverse-engine/acquire_a");
  const uri b = must_make_uri("@material/cyberverse-engine/acquire_b");
  const uri c = must_make_uri("@material/cyberverse-engine/acquire_c");
  auto graph = make_graph({ make_definition(a, { { "input", b } }, &producer),
                            make_definition(b, { { "input", c } }, &producer),
                            make_definition(c, {}, &producer) });

  const published_data_lookup published = [](uri) -> std::shared_ptr<const shared_owner> {
    return {};
  };
  const std::array<uri, 1> targets{ a };
  const auto plan_result = build_acquire_plan(*graph, std::span<const uri>{ targets }, published);
  REQUIRE(plan_result.has_value());
  const std::shared_ptr<const load_plan>& plan = *plan_result;
  REQUIRE(plan->dirty_nodes() == load_plan::uri_set{ a });
  REQUIRE((plan->load_nodes() == load_plan::uri_set{ a, b, c }));
  REQUIRE(plan->materialized_inputs().empty());
  REQUIRE(plan->load_order().size() == 3);

  const auto position_of = [&](uri target) {
    return static_cast<std::size_t>(std::distance(
        plan->load_order().begin(), std::find(plan->load_order().begin(), plan->load_order().end(), target)));
  };
  REQUIRE(position_of(c) < position_of(b));
  REQUIRE(position_of(b) < position_of(a));

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  REQUIRE(result.values.size() == 3);
  REQUIRE(result.values.at(a) != nullptr);
  REQUIRE(result.values.at(b) != nullptr);
  REQUIRE(result.values.at(c) != nullptr);
  REQUIRE(producer.calls.load() == 3);
}

TEST_CASE("build_acquire_plan materializes a published dependency", "[resource][executor]") {
  executor_producer producer;
  const uri target = must_make_uri("@material/cyberverse-engine/acquire_materialized_target");
  const uri input = must_make_uri("@material/cyberverse-engine/acquire_materialized_input");
  auto graph =
      make_graph({ make_definition(target, { { "input", input } }, &producer), make_definition(input, {}, &producer) });

  const auto input_value = make_shared_owner(
      std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 7 }));
  const published_data_lookup published = [input, input_value](uri queried) -> std::shared_ptr<const shared_owner> {
    return queried == input ? input_value : std::shared_ptr<const shared_owner>{};
  };

  const std::array<uri, 1> targets{ target };
  const auto plan_result = build_acquire_plan(*graph, std::span<const uri>{ targets }, published);
  REQUIRE(plan_result.has_value());
  const std::shared_ptr<const load_plan>& plan = *plan_result;
  REQUIRE(plan->dirty_nodes() == load_plan::uri_set{ target });
  REQUIRE(plan->load_nodes() == load_plan::uri_set{ target });
  REQUIRE(plan->materialized_inputs().size() == 1);
  REQUIRE(plan->materialized_inputs().at(input) == input_value);
  REQUIRE(plan->load_order().size() == 1);

  scheduler sched;
  REQUIRE_FALSE(sched.init(scheduler_init_options{ .thread_count = 1 }));
  auto sched_scope = sched.make_scope();
  REQUIRE(sched_scope.has_value());
  const load_result result = run_plan(plan, sched_scope->scheduler().value());
  REQUIRE_FALSE(result.error);
  REQUIRE(result.values.size() == 1);
  REQUIRE(result.values.at(target) != nullptr);
  REQUIRE(producer.calls.load() == 1);

  std::lock_guard lock(producer.input_mutex);
  REQUIRE(producer.last_input_names == std::vector<std::string>{ "input" });
  REQUIRE(producer.last_input_values.size() == 1);
  REQUIRE(producer.last_input_values[0] == input_value);
}

TEST_CASE("build_acquire_plan reloads a dependency subtree with missing data", "[resource][executor]") {
  executor_producer producer;
  const uri a = must_make_uri("@material/cyberverse-engine/acquire_stale_a");
  const uri b = must_make_uri("@material/cyberverse-engine/acquire_stale_b");
  const uri c = must_make_uri("@material/cyberverse-engine/acquire_stale_c");
  auto graph = make_graph({ make_definition(a, { { "input", b } }, &producer),
                            make_definition(b, { { "input", c } }, &producer),
                            make_definition(c, {}, &producer) });

  // b is published, but its dependency c is not, so b's value may be stale and
  // b must be reloaded together with c instead of being pinned as an input.
  const auto b_value = make_shared_owner(
      std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 3 }));
  const published_data_lookup published = [b, b_value](uri queried) -> std::shared_ptr<const shared_owner> {
    return queried == b ? b_value : std::shared_ptr<const shared_owner>{};
  };

  const std::array<uri, 1> targets{ a };
  const auto plan_result = build_acquire_plan(*graph, std::span<const uri>{ targets }, published);
  REQUIRE(plan_result.has_value());
  const std::shared_ptr<const load_plan>& plan = *plan_result;
  REQUIRE(plan->dirty_nodes() == load_plan::uri_set{ a });
  REQUIRE((plan->load_nodes() == load_plan::uri_set{ a, b, c }));
  REQUIRE(plan->materialized_inputs().empty());
  REQUIRE(plan->load_order().size() == 3);
}

TEST_CASE("build_acquire_plan skips published targets and keeps dependents out", "[resource][executor]") {
  executor_producer producer;
  const uri target = must_make_uri("@material/cyberverse-engine/acquire_skip_target");
  const uri dependent = must_make_uri("@material/cyberverse-engine/acquire_skip_dependent");
  auto graph = make_graph(
      { make_definition(target, {}, &producer), make_definition(dependent, { { "input", target } }, &producer) });

  const auto target_value = make_shared_owner(
      std::make_shared<load_executor_test::material_data_stub>(load_executor_test::material_data_stub{ .value = 5 }));
  const published_data_lookup published = [target, target_value](uri queried) -> std::shared_ptr<const shared_owner> {
    return queried == target ? target_value : std::shared_ptr<const shared_owner>{};
  };
  const std::array<uri, 1> targets{ target };

  {
    const auto already_loaded = build_acquire_plan(*graph, std::span<const uri>{ targets }, published);
    REQUIRE(already_loaded.has_value());
    const std::shared_ptr<const load_plan>& plan = *already_loaded;
    REQUIRE(plan->dirty_nodes().empty());
    REQUIRE(plan->load_nodes().empty());
    REQUIRE(plan->load_order().empty());
    REQUIRE(plan->sub_graph().size() == 0);
  }

  {
    const published_data_lookup empty = [](uri) -> std::shared_ptr<const shared_owner> {
      return {};
    };
    const auto missing = build_acquire_plan(*graph, std::span<const uri>{ targets }, empty);
    REQUIRE(missing.has_value());
    const std::shared_ptr<const load_plan>& plan = *missing;
    REQUIRE(plan->dirty_nodes() == load_plan::uri_set{ target });
    REQUIRE(plan->load_nodes() == load_plan::uri_set{ target });
    REQUIRE_FALSE(plan->load_nodes().contains(dependent));
  }
}

TEST_CASE("build_acquire_plan rejects an unknown target", "[resource][executor]") {
  const auto graph = std::make_unique<recipe_graph>();
  const uri missing = must_make_uri("@material/cyberverse-engine/acquire_missing");
  const published_data_lookup empty = [](uri) -> std::shared_ptr<const shared_owner> {
    return {};
  };
  const std::array<uri, 1> targets{ missing };

  const auto plan_result = build_acquire_plan(*graph, std::span<const uri>{ targets }, empty);
  REQUIRE_FALSE(plan_result.has_value());
  REQUIRE(plan_result.error().reason == load_plan_error_reason::unknown_target);
  REQUIRE(plan_result.error().code == std::make_error_code(std::errc::no_such_file_or_directory));
  REQUIRE(plan_result.error().target == missing);
}

TEST_CASE("build_acquire_plan deduplicates targets", "[resource][executor]") {
  executor_producer producer;
  const uri target = must_make_uri("@material/cyberverse-engine/acquire_duplicate");
  auto graph = make_graph({ make_definition(target, {}, &producer) });
  const published_data_lookup empty = [](uri) -> std::shared_ptr<const shared_owner> {
    return {};
  };
  const std::array<uri, 3> targets{ target, target, target };

  const auto plan_result = build_acquire_plan(*graph, std::span<const uri>{ targets }, empty);
  REQUIRE(plan_result.has_value());
  const std::shared_ptr<const load_plan>& plan = *plan_result;
  REQUIRE(plan->dirty_nodes() == load_plan::uri_set{ target });
  REQUIRE(plan->load_nodes() == load_plan::uri_set{ target });
  REQUIRE(plan->load_order().size() == 1);
}
