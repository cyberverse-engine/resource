/**
 * @file manager_lifecycle_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Manager/scheduler shutdown lifecycle tests in a dedicated process.
 * @version 0.1
 * @date 2026-12-30
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <thread>
#include <utility>

#include <stdexec/execution.hpp>

#include "cyberverse/resource.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

namespace {

/**
 * @brief Producer that keeps a load active until the test releases it.
 *
 * Stop requests are deliberately ignored so both the manager destructor and
 * scheduler::close() have to wait for the same operation before it can finish.
 */
class lifecycle_producer final : public cyberverse::resource::producer_base {
public:
  explicit lifecycle_producer(std::shared_ptr<std::atomic<bool>> release) noexcept : release_(std::move(release)) {}

  [[nodiscard]] bool validate(std::uint32_t, const params_type&, std::span<input_declaration_type>) const override {
    return true;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type>) const override {
    started_->store(true);
    while (!release_->load()) {
      co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
    }
    co_return cyberverse::resource::make_shared_owner(std::make_shared<int>(1));
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type&) const override {
    return {};
  }

  std::shared_ptr<std::atomic<bool>> started() const noexcept { return started_; }

private:
  std::shared_ptr<std::atomic<bool>> release_;
  std::shared_ptr<std::atomic<bool>> started_ = std::make_shared<std::atomic<bool>>(false);
};

/** @brief Wait until @p flag becomes true or a short deadline expires. */
[[nodiscard]] bool wait_for_flag(const std::atomic<bool>& flag) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!flag.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return flag.load();
}

} // namespace

TEST_CASE("manager destruction can race scheduler close", "[resource][lifecycle]") {
  using cyberverse::resource::anchor_handle;
  using cyberverse::resource::manager;
  using cyberverse::resource::desc::producer;
  using cyberverse::resource::desc::recipe;
  using cyberverse::resource::desc::recipe_role;
  using cyberverse::runtime::execution::default_scheduler;
  using cyberverse::runtime::execution::scheduler_init_options;

  auto& scheduler = default_scheduler();
  REQUIRE_FALSE(scheduler.init(scheduler_init_options{ .thread_count = 2 }));

  auto release = std::make_shared<std::atomic<bool>>(false);
  manager::producer_map_type producers;
  auto producer_impl = std::make_unique<lifecycle_producer>(release);
  const std::shared_ptr<std::atomic<bool>> started = producer_impl->started();
  producers.emplace("lifecycle.blocking", std::move(producer_impl));

  auto owner = std::make_unique<manager>(std::move(producers));
  recipe description{
    .uri = "@mesh/cyberverse-engine/scheduler_close_race",
    .role = recipe_role::terminal,
    .dependencies = std::nullopt,
    .producer = producer{ .id = "lifecycle.blocking", .version = 1, .params = std::nullopt },
  };
  auto load = owner->spawn_upsert_recipe(std::span<const recipe>{ &description, 1 });
  REQUIRE(load.is_attached());
  REQUIRE(wait_for_flag(*started));

  // The producer ignores stop, so both shutdown paths remain blocked until
  // release is set. This forces the manager destructor and scheduler::close()
  // to drain the same task_scope concurrently.
  std::atomic<int> ready{ 0 };
  std::atomic<bool> go{ false };
  std::error_code close_error;
  std::thread closer([&] {
    ready.fetch_add(1);
    while (!go.load()) {
      std::this_thread::yield();
    }
    close_error = scheduler.close();
  });
  std::thread destroyer([&] {
    ready.fetch_add(1);
    while (!go.load()) {
      std::this_thread::yield();
    }
    owner.reset();
  });

  while (ready.load() != 2) {
    std::this_thread::yield();
  }
  go.store(true);
  std::this_thread::sleep_for(std::chrono::milliseconds{ 10 });
  release->store(true);

  closer.join();
  destroyer.join();

  CHECK_FALSE(close_error);
  CHECK(owner == nullptr);
  REQUIRE(load.wait());
  CHECK(load.status() == cyberverse::runtime::execution::handle_status::success);

  // A manager with no in-flight work remains usable after the scheduler closed;
  // only new submissions are rejected by the scheduler.
  manager survivor;
  const anchor_handle anchor = survivor.make_anchor();
  CHECK(anchor);
}
