/**
 * @file resource_model_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Contract tests for the resource data model API
 * @version 0.8
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource.hpp"

#include "cyberverse/resource/detail/asset_slot_set.hpp"
#include "cyberverse/resource/detail/load_claims.hpp"
#include "cyberverse/resource/detail/load_coordinator.hpp"
#include "cyberverse/resource/detail/load_job.hpp"
#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/load_plan_build.hpp"
#include "cyberverse/resource/detail/load_request.hpp"
#include "cyberverse/resource/detail/producer_registry.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/detail/recipe_node.hpp"
#include "cyberverse/runtime/execution/error.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

// The data model is not tied to one concrete data type. These stubs stand in
// for the real kind implementations that modules such as render-core will
// register through asset_data_impl_type specializations.
namespace {

/**
 * @brief Whether @p handle reports a terminal observation status.
 *
 * handle no longer exposes done(); tests that only care about "terminal or not"
 * use this helper instead of repeating the two non-terminal status values.
 */
template <typename Handle>
bool observed_terminal(const Handle& handle) {
  const auto status = handle.status();
  return status != cyberverse::runtime::execution::handle_status::running &&
         status != cyberverse::runtime::execution::handle_status::unattached;
}

} // namespace

namespace res_desc = cyberverse::resource::desc;

namespace resource_model_test {

struct mesh_data_stub {
  int vertex_count = 0;
};

struct texture_data_stub {
  int width = 0;
};

struct producer_params_stub {
  int format = 0;
  std::string label;
};

} // namespace resource_model_test

namespace cyberverse {
namespace resource {

template <>
struct asset_data_impl_type<kind::mesh> {
  using type = resource_model_test::mesh_data_stub;
};

template <>
struct asset_data_impl_type<kind::texture> {
  using type = resource_model_test::texture_data_stub;
};

} // namespace resource
} // namespace cyberverse

namespace resource_model_test {

/** @brief Minimal producer implementation used to satisfy definition pointers. */
class producer_stub final : public cyberverse::resource::producer_base {
public:
  [[nodiscard]] bool
  validate(std::uint32_t, const params_type& params, std::span<input_declaration_type>) const override {
    const auto* decoded = params.empty() ? nullptr : params.as<producer_params_stub>();
    validate_params_format = decoded != nullptr ? decoded->format : -1;
    if (throw_validate) {
      throw std::runtime_error("producer validate failed");
    }
    return validation_result;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type>) const override {
    execute_calls.fetch_add(1);
    if (throw_execute) {
      throw std::runtime_error("producer execute failed");
    }
    if (return_null_result) {
      co_return nullptr;
    }
    if (reuse_output) {
      std::lock_guard lock(output_mutex);
      if (cached_output) {
        co_return cached_output;
      }
    }
    std::shared_ptr<cyberverse::resource::asset_data> produced;
    if (output_kind == cyberverse::resource::kind::texture) {
      produced = make_asset_data<cyberverse::resource::kind::texture>(cyberverse::resource::create_kind::recipe,
                                                                      texture_data_stub{ .width = 4 });
    } else {
      produced = make_asset_data<cyberverse::resource::kind::mesh>(cyberverse::resource::create_kind::recipe,
                                                                   mesh_data_stub{ .vertex_count = 1 });
    }
    if (reuse_output) {
      std::lock_guard lock(output_mutex);
      cached_output = produced;
    }
    co_return produced;
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t version, const params_type& params) const override {
    load_params_calls.fetch_add(1);
    last_params_version = version;
    last_params_state = params.state();
    if (throw_load_params) {
      throw std::runtime_error("producer load_params failed");
    }
    if (load_params_error) {
      return std::unexpected(load_params_error);
    }
    return params_result;
  }

  cyberverse::resource::kind output_kind = cyberverse::resource::kind::mesh;
  bool validation_result = true;
  bool throw_validate = false;
  bool throw_load_params = false;
  bool throw_execute = false;
  bool return_null_result = false;

  /**
   * @brief Reuse the first produced value pointer on every later execution.
   *
   * Used to verify that recipe revision and asset pointer identity are
   * independent: a commit may advance revision while publishing the same
   * `asset_data` pointer.
   */
  bool reuse_output = false;

  /** @brief Serializes the cached output so reuse_output is thread-safe. */
  mutable std::mutex output_mutex;
  /** @brief First output retained when reuse_output is set. */
  mutable std::shared_ptr<cyberverse::resource::asset_data> cached_output;

  /** @brief Recorded load_params call count; load_params is called synchronously. */
  mutable std::atomic<int> load_params_calls{ 0 };

  /** @brief Recorded execute() call count. */
  mutable std::atomic<int> execute_calls{ 0 };

  /** @brief Version passed to the last load_params call. */
  mutable std::uint32_t last_params_version = 0;

  /** @brief State passed to the last load_params call. */
  mutable params_type::value_state last_params_state = params_type::value_state::empty;

  /** @brief Successful load_params result; null means no parameters. */
  std::shared_ptr<const void> params_result;

  /** @brief Non-zero load_params error returned to the caller. */
  std::error_code load_params_error{};

  /** @brief Format of the decoded params passed to validate(), or -1. */
  mutable int validate_params_format = -1;
};

/**
 * @brief Producer that blocks until its stop token is requested.
 *
 * Coordination state is shared through shared_ptr so a test can observe the
 * producer after the manager (and its registry) has been destroyed.
 */
class blocking_producer final : public cyberverse::resource::producer_base {
public:
  [[nodiscard]] bool validate(std::uint32_t, const params_type&, std::span<input_declaration_type>) const override {
    return true;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type>) const override {
    started->store(true);
    const auto token = co_await stdexec::get_stop_token();
    // Bounded wait so a broken cancellation path fails the test instead of
    // hanging it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!token.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
    }
    observed->store(token.stop_requested());
    co_return make_asset_data<cyberverse::resource::kind::mesh>(cyberverse::resource::create_kind::recipe,
                                                                mesh_data_stub{ .vertex_count = 1 });
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type&) const override {
    return {};
  }

  /** @brief Set once execute() starts. */
  std::shared_ptr<std::atomic<bool>> started = std::make_shared<std::atomic<bool>>(false);

  /** @brief Set to whether the stop token was requested when execute() ended. */
  std::shared_ptr<std::atomic<bool>> observed = std::make_shared<std::atomic<bool>>(false);
};

/**
 * @brief Producer that blocks until a test releases its gate or asks to stop.
 *
 * All state is shared through shared_ptr so the test can observe and release it
 * after the producer has been moved into the manager registry.
 */
class gated_producer final : public cyberverse::resource::producer_base {
public:
  [[nodiscard]] bool validate(std::uint32_t, const params_type&, std::span<input_declaration_type>) const override {
    return true;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type>) const override {
    calls.fetch_add(1);
    started->store(true);
    const auto token = co_await stdexec::get_stop_token();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!release->load() && !token.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
    }
    stop_observed->store(token.stop_requested());
    co_return make_asset_data<cyberverse::resource::kind::mesh>(cyberverse::resource::create_kind::recipe,
                                                                mesh_data_stub{ .vertex_count = 2 });
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type&) const override {
    return {};
  }

  std::shared_ptr<std::atomic<bool>> started = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> release = std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<bool>> stop_observed = std::make_shared<std::atomic<bool>>(false);
  mutable std::atomic<int> calls{ 0 };
};

/**
 * @brief Producer that records the input names and values it receives.
 *
 * Copies data pointers before suspending because producer_base lends the input
 * span only until execute() completes.
 */
class recording_producer final : public cyberverse::resource::producer_base {
public:
  [[nodiscard]] bool validate(std::uint32_t, const params_type&, std::span<input_declaration_type>) const override {
    return true;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type&, std::span<input_data_type> inputs) const override {
    calls.fetch_add(1);
    {
      std::lock_guard lock(mutex);
      names.clear();
      values.clear();
      for (const auto& [name, data] : inputs) {
        names.push_back(name);
        values.push_back(data);
      }
    }
    co_return make_asset_data<cyberverse::resource::kind::mesh>(cyberverse::resource::create_kind::recipe,
                                                                mesh_data_stub{ .vertex_count = 3 });
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type&) const override {
    return {};
  }

  mutable std::atomic<int> calls{ 0 };
  mutable std::mutex mutex;
  mutable std::vector<std::string> names;
  mutable std::vector<std::shared_ptr<cyberverse::resource::asset_data>> values;
};

/** @brief Wait until @p condition becomes true or a short deadline expires. */
[[nodiscard]] inline bool wait_for_flag(const std::shared_ptr<std::atomic<bool>>& flag,
                                        std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!flag->load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return flag->load();
}

/** @brief Stable producer pointer for definitions built in these tests. */
[[nodiscard]] inline producer_stub& test_producer() {
  static producer_stub producer;
  return producer;
}

/** @brief Build a minimal recipe description for manager import tests. */
[[nodiscard]] inline res_desc::recipe
make_recipe(std::string uri,
            std::initializer_list<std::pair<std::string_view, std::string_view>> dependencies = {},
            std::string producer_id = "mesh.decode") {
  std::unordered_map<std::string, res_desc::recipe_dependency> dependency_map;
  for (const auto& [name, dependency_uri] : dependencies) {
    dependency_map.emplace(std::string{ name }, res_desc::recipe_dependency{ .uri = std::string{ dependency_uri } });
  }
  return res_desc::recipe{
    .uri = std::move(uri),
    .role = res_desc::recipe_role::intermediate,
    .dependencies = std::move(dependency_map),
    .producer =
        res_desc::producer{
            .id = std::move(producer_id),
            .version = 1,
            .params = std::nullopt,
        },
  };
}

/** @brief Initialize the process-wide scheduler used by coordinator tests. */
inline void ensure_default_scheduler() {
  // Two workers keep the manager concurrency tests meaningful even on a
  // single-core CI host. Later calls accept already_initialized.
  const auto error = cyberverse::runtime::execution::default_scheduler().init(
      cyberverse::runtime::execution::scheduler_init_options{ .thread_count = 2 });
  if (error && error != cyberverse::runtime::execution::make_error_code(
                            cyberverse::runtime::execution::scheduler_errc::already_initialized)) {
    throw std::system_error(error);
  }
}

/** @brief Build a producer map containing the standard test producers. */
[[nodiscard]] inline cyberverse::resource::manager::producer_map_type make_producer_map() {
  cyberverse::resource::manager::producer_map_type producers;
  auto mesh = std::make_unique<producer_stub>();
  mesh->output_kind = cyberverse::resource::kind::mesh;
  producers.emplace("mesh.decode", std::move(mesh));
  auto texture = std::make_unique<producer_stub>();
  texture->output_kind = cyberverse::resource::kind::texture;
  producers.emplace("texture.decode", std::move(texture));
  return producers;
}

} // namespace resource_model_test

using namespace cyberverse::resource;
using namespace cyberverse::resource::detail;

namespace {

using params_type = res_desc::producer_params;

/** @brief Detects a public `get()` on a lease-like type. */
template <typename T>
concept ExposesLeaseGetter = requires(const T& lease) { lease.get(); };

/** @brief Detects the removed multi-get result type. */
template <typename T>
concept HasMultiGetResult = requires { typename T::multi_get_result; };

/** @brief Detects a URI-list `async_load()` overload. */
template <typename T>
concept HasAsyncLoad = requires(T& value, std::span<const uri> targets) { value.async_load(targets); };

/** @brief Detects a URI-list `async_update()` overload. */
template <typename T>
concept HasAsyncUpdate = requires(T& value, std::span<const uri> targets) { value.async_update(targets); };

/** @brief Detects the removed synchronous `upsert_recipe()` entry point. */
template <typename T>
concept HasUpsertRecipe =
    requires(T& value, std::span<const res_desc::recipe> descriptions) { value.upsert_recipe(descriptions); };

/** @brief Detects an eager `start_load()` overload. */
template <typename T>
concept HasStartLoad = requires(T& value, std::vector<uri> targets) { value.start_load(targets); };

/** @brief Detects an instance-style generation accessor. */
template <typename T>
concept ExposesGeneration = requires(const T& value) { value.generation(); };

/** @brief Detects the removed candidate-subgraph validate() entry point. */
template <typename T>
concept HasRecipeValidate = requires(T& graph) { graph.validate(); };

/** @brief Detects the removed external-dependency observer. */
template <typename T>
concept HasExternalDependencyCount = requires(const T& graph) { graph.external_dependency_count(); };

/** @brief Detects a removed asynchronous bulk acquire entry point. */
template <typename T>
concept HasAsyncAcquire = requires(T& value, std::span<const uri> targets) { value.async_acquire(targets); };

/** @brief Detects a removed eager bulk acquire entry point. */
template <typename T>
concept HasStartAcquire = requires(T& value, std::vector<uri> targets) { value.start_acquire(targets); };

/** @brief Detects the old unprefixed manager slot query. */
template <typename T>
concept HasManagerContains = requires(const T& value, uri target) { value.contains(target); };

/** @brief Detects the old unprefixed manager generation accessor. */
template <typename T>
concept HasManagerGeneration = requires(const T& value) { value.generation(); };

/** @brief Detects the old unprefixed manager demand observer. */
template <typename T>
concept HasManagerUseCount = requires(const T& value, uri target) { value.use_count(target); };

/** @brief Move the lease out of a manager acquire result, dropping the handle. */
template <class LoadHandle>
[[nodiscard]] asset_lease take_lease(std::tuple<asset_lease, LoadHandle> acquired) {
  return std::move(std::get<0>(acquired));
}

} // namespace

// ---------------------------------------------------------------------------
// Compile-time contract: the API shape and the type-level properties that the
// design relies on. If any of these change, the design changed.
// ---------------------------------------------------------------------------

static_assert(std::is_final_v<asset_data>);
static_assert(!std::is_polymorphic_v<asset_data>);
static_assert(!std::has_virtual_destructor_v<asset_data>);
static_assert(!std::is_copy_constructible_v<asset_data>);
static_assert(!std::is_move_constructible_v<asset_data>);
static_assert(std::is_same_v<asset_data_impl_type_t<kind::mesh>, resource_model_test::mesh_data_stub>);
static_assert(std::is_same_v<decltype(make_asset_data<kind::mesh>(create_kind::manual,
                                                                  std::declval<resource_model_test::mesh_data_stub>())),
                             std::shared_ptr<asset_data>>);
static_assert(
    std::is_same_v<decltype(std::declval<asset_data&>().cast<kind::mesh>()), resource_model_test::mesh_data_stub*>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().cast<kind::mesh>()),
                             const resource_model_test::mesh_data_stub*>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().kind()), kind>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().create_by()), create_kind>);
// Asset data no longer records a publication generation; a changed value is
// detected by shared_ptr identity in manager::compute_updates.
static_assert(!ExposesGeneration<asset_data>);

// asset_lease is a multi-URI demand set: it never exposes its asset pointers.
static_assert(!ExposesLeaseGetter<asset_lease>);
static_assert(std::is_nothrow_default_constructible_v<asset_lease>);
static_assert(std::is_copy_constructible_v<asset_lease>);
static_assert(std::is_nothrow_move_constructible_v<asset_lease>);
static_assert(std::is_nothrow_move_assignable_v<asset_lease>);
static_assert(std::is_nothrow_destructible_v<asset_lease>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().is_attached()), bool>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().size()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().erase(std::declval<uri>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().erase(std::declval<std::span<const uri>>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().merge(std::declval<const asset_lease&>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().merge(std::declval<asset_lease&&>())), void>);

static_assert(!std::is_copy_constructible_v<recipe_node>);
static_assert(!std::is_move_constructible_v<recipe_node>);
static_assert(std::is_same_v<recipe_node::node_set, std::unordered_set<recipe_node*>>);
static_assert(
    std::is_same_v<decltype(std::declval<const recipe_node&>().dependencies()), const recipe_node::dependency_map&>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().dependents()), const recipe_node::node_set&>);
static_assert(std::ranges::input_range<recipe_node::dependency_map>);
static_assert(std::ranges::input_range<recipe_node::node_set>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().dependency(std::declval<std::string_view>())),
                             recipe_node*>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().revision()), revision_type>);

// A recipe graph is a fixed node registry: build_sub_graph returns a separate
// owned graph, so the graph itself never moves and its node addresses stay
// valid.
static_assert(std::is_default_constructible_v<recipe_graph>);
static_assert(!std::is_copy_constructible_v<recipe_graph>);
static_assert(!std::is_move_constructible_v<recipe_graph>);
static_assert(!std::is_move_assignable_v<recipe_graph>);

static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().add_node(std::declval<uri>())), recipe_node&>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().erase_node(std::declval<uri>())), void>);
static_assert(
    std::is_same_v<decltype(std::declval<recipe_graph&>().erase_node(std::declval<std::span<const uri>>())), void>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().find(std::declval<uri>())), recipe_node*>);
static_assert(
    std::is_same_v<decltype(std::declval<const recipe_graph&>().find(std::declval<uri>())), const recipe_node*>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().add_dependency(
                                 std::declval<uri>(), std::declval<std::string>(), std::declval<uri>())),
                             bool>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().remove_dependency(
                                 std::declval<uri>(), std::declval<std::string_view>())),
                             bool>);
static_assert(
    std::is_same_v<decltype(std::declval<recipe_graph&>().remove_dependency(std::declval<uri>(), std::declval<uri>())),
                   bool>);
static_assert(
    std::is_same_v<decltype(std::declval<const recipe_graph&>().build_sub_graph(std::declval<std::span<const uri>>())),
                   std::unique_ptr<recipe_graph>>);
static_assert(
    std::is_same_v<decltype(std::declval<recipe_graph&>().merge_sub_graph(std::declval<const recipe_graph&>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().size()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().edge_count()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().revision()), revision_type>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().advance_revision()), void>);

static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().add_node(
                                 std::declval<uri>(), std::declval<std::shared_ptr<const recipe_definition>>())),
                             recipe_node&>);
static_assert(!HasRecipeValidate<recipe_graph>);
static_assert(!HasExternalDependencyCount<recipe_graph>);

// res_desc::recipe is a copyable description DTO. Its recipe-specific helper types
// are nested so they do not add namespace-level names.
static_assert(std::is_aggregate_v<res_desc::recipe>);
static_assert(std::is_aggregate_v<res_desc::recipe_dependency>);
static_assert(std::is_aggregate_v<res_desc::producer>);
static_assert(std::is_default_constructible_v<res_desc::recipe>);
static_assert(std::is_copy_constructible_v<res_desc::recipe>);
static_assert(std::is_move_constructible_v<res_desc::recipe>);
static_assert(std::is_same_v<std::underlying_type_t<res_desc::recipe_role>, std::uint8_t>);
static_assert(static_cast<std::uint8_t>(res_desc::recipe_role::intermediate) == 0);
static_assert(static_cast<std::uint8_t>(res_desc::recipe_role::terminal) == 1);
static_assert(std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::recipe>().uri)>, std::string>);
static_assert(
    std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::recipe>().role)>, res_desc::recipe_role>);
static_assert(std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::recipe>().dependencies)>,
                             std::optional<std::unordered_map<std::string, res_desc::recipe_dependency>>>);
static_assert(std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::producer>().params)>,
                             std::optional<res_desc::producer_params>>);
static_assert(
    std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::recipe>().producer)>, res_desc::producer>);
static_assert(
    std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::recipe_dependency>().uri)>, std::string>);
static_assert(std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::producer>().id)>, std::string>);
static_assert(
    std::is_same_v<std::remove_reference_t<decltype(std::declval<res_desc::producer>().version)>, std::uint32_t>);
static_assert(std::is_default_constructible_v<res_desc::producer_params>);
static_assert(std::is_copy_constructible_v<res_desc::producer_params>);
static_assert(std::is_nothrow_move_constructible_v<res_desc::producer_params>);
static_assert(std::is_same_v<decltype(std::declval<const res_desc::producer_params&>().empty()), bool>);
static_assert(std::is_same_v<decltype(std::declval<const res_desc::producer_params&>().state()),
                             res_desc::producer_params::value_state>);
static_assert(std::is_same_v<decltype(res_desc::producer_params::from_source(res_desc::recipe_format::json,
                                                                             std::declval<std::string>())),
                             res_desc::producer_params>);
static_assert(std::is_same_v<decltype(std::declval<const res_desc::producer_params&>().get()), const void*>);

// recipe_definition is the immutable, parsed payload stored by recipe nodes and
// load plans. Its constructor normalizes dependencies; the accessors are the
// only public surface.
static_assert(std::is_copy_constructible_v<recipe_definition>);
static_assert(std::is_move_constructible_v<recipe_definition>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_definition&>().uri()), uri>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_definition&>().kind()), kind>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_definition&>().role()), res_desc::recipe_role>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_definition&>().dependencies()),
                             std::span<const recipe_definition::dependency_type>>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_definition&>().producer()), producer_base*>);
static_assert(
    std::is_same_v<decltype(std::declval<const recipe_definition&>().producer_desc()), const res_desc::producer&>);
static_assert(std::is_constructible_v<recipe_definition,
                                      uri,
                                      kind,
                                      res_desc::recipe_role,
                                      std::vector<recipe_definition::dependency_type>,
                                      producer_base*,
                                      res_desc::producer>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().definition()),
                             std::shared_ptr<const recipe_definition>>);

// load_plan is an immutable, move-only snapshot: one failure domain in
// this stage, with pinned inputs and a dependency-first load order.
static_assert(!std::is_copy_constructible_v<load_plan>);
static_assert(std::is_nothrow_move_constructible_v<load_plan>);
static_assert(std::is_same_v<load_plan::uri_set, std::unordered_set<uri>>);
static_assert(std::is_same_v<load_plan::input_map, std::unordered_map<uri, std::shared_ptr<asset_data>>>);
static_assert(std::is_constructible_v<load_plan,
                                      std::unique_ptr<const recipe_graph>,
                                      load_plan::uri_set,
                                      load_plan::uri_set,
                                      load_plan::input_map,
                                      std::vector<uri>>);
static_assert(std::is_same_v<decltype(std::declval<const load_plan&>().sub_graph()), const recipe_graph&>);
static_assert(std::is_same_v<decltype(std::declval<const load_plan&>().dirty_nodes()), const load_plan::uri_set&>);
static_assert(std::is_same_v<decltype(std::declval<const load_plan&>().load_nodes()), const load_plan::uri_set&>);
static_assert(
    std::is_same_v<decltype(std::declval<const load_plan&>().materialized_inputs()), const load_plan::input_map&>);
static_assert(std::is_same_v<decltype(std::declval<const load_plan&>().load_order()), std::span<const uri>>);

// The graph base exposes read-only node iteration for load-plan validation.
static_assert(requires(const recipe_graph& graph) {
  graph.for_each_node([](const recipe_node&) {
  });
});

// asset_slot_set owns the slot map and the asset generation; the manager state
// lock is external to the set.
static_assert(!std::is_copy_constructible_v<asset_slot_set>);
static_assert(!std::is_move_constructible_v<asset_slot_set>);
static_assert(std::is_same_v<decltype(std::declval<const asset_slot_set&>().find(std::declval<uri>())),
                             std::shared_ptr<asset_slot>>);
static_assert(std::is_same_v<decltype(std::declval<asset_slot_set&>().find_or_create(std::declval<uri>())),
                             std::shared_ptr<asset_slot>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_slot_set&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const asset_slot_set&>().size()), std::size_t>);
static_assert(
    std::is_same_v<decltype(std::declval<const asset_slot_set&>().use_count(std::declval<uri>())), std::size_t>);
static_assert(std::is_same_v<decltype(asset_slot_set::data_of(std::declval<std::shared_ptr<asset_slot>>())),
                             std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_slot_set&>().generation()), generation_type>);
static_assert(std::is_same_v<decltype(std::declval<asset_slot_set&>().publish(
                                 std::declval<uri>(), std::declval<std::shared_ptr<asset_data>>())),
                             void>);
static_assert(std::is_same_v<decltype(std::declval<asset_slot_set&>().advance_generation()), void>);

// Producer metadata is immutable after construction.
static_assert(!std::is_copy_constructible_v<producer_registry>);
static_assert(std::is_move_constructible_v<producer_registry>);
static_assert(std::is_same_v<producer_registry::producer_map_type,
                             std::unordered_map<std::string, std::unique_ptr<producer_base>>>);
static_assert(std::is_same_v<producer_registry::producer_params_type, res_desc::producer_params>);
static_assert(
    std::is_same_v<decltype(std::declval<const producer_registry&>().contains(std::declval<std::string_view>())),
                   bool>);
static_assert(std::is_same_v<decltype(std::declval<const producer_registry&>().find(std::declval<std::string_view>())),
                             producer_base*>);
static_assert(
    std::is_same_v<decltype(std::declval<const producer_registry&>().validate(std::declval<res_desc::producer>())),
                   bool>);
static_assert(std::is_same_v<decltype(std::declval<const producer_registry&>().load_params(
                                 std::declval<std::string_view>(),
                                 std::declval<std::uint32_t>(),
                                 std::declval<const producer_registry::producer_params_type&>())),
                             std::expected<producer_registry::producer_params_type, std::error_code>>);
static_assert(std::is_same_v<decltype(std::declval<const producer_registry&>().bind_params(
                                 std::declval<const producer_base&>(), std::declval<const res_desc::producer&>())),
                             std::expected<producer_registry::producer_params_type, std::error_code>>);

// producer_base is the type-erased, URI-agnostic producer implementation.
static_assert(std::is_abstract_v<producer_base>);
static_assert(std::has_virtual_destructor_v<producer_base>);
static_assert(std::is_same_v<producer_base::input_declaration_type, std::tuple<std::string, kind>>);
static_assert(std::is_same_v<producer_base::input_data_type, std::tuple<std::string, std::shared_ptr<asset_data>>>);
static_assert(std::is_same_v<producer_base::task_type, stdexec::task<std::shared_ptr<asset_data>>>);
static_assert(std::is_same_v<producer_base::params_type, res_desc::producer_params>);
static_assert(std::is_same_v<decltype(std::declval<const producer_base&>().validate(
                                 std::declval<std::uint32_t>(),
                                 std::declval<const producer_base::params_type&>(),
                                 std::declval<std::span<producer_base::input_declaration_type>>())),
                             bool>);
static_assert(std::is_same_v<decltype(std::declval<const producer_base&>().execute(
                                 std::declval<std::uint32_t>(),
                                 std::declval<const producer_base::params_type&>(),
                                 std::declval<std::span<producer_base::input_data_type>>())),
                             producer_base::task_type>);
static_assert(std::is_same_v<decltype(std::declval<const producer_base&>().load_params(
                                 std::declval<std::uint32_t>(), std::declval<const producer_base::params_type&>())),
                             std::expected<std::shared_ptr<const void>, std::error_code>>);

// A queued request is intent only; claims are derived when the coordinator
// admits the request.
static_assert(std::is_aggregate_v<load_request>);
static_assert(std::is_copy_constructible_v<load_request>);
static_assert(std::is_same_v<decltype(load_request::kind), load_request_kind>);
static_assert(
    std::is_same_v<decltype(load_request::definitions), std::vector<std::shared_ptr<const recipe_definition>>>);
static_assert(std::is_same_v<decltype(load_request::targets), std::vector<uri>>);
static_assert(static_cast<std::uint8_t>(load_request_kind::acquire) == 2);
static_assert(std::is_same_v<decltype(load_request::submission_sequence), std::uint64_t>);
static_assert(std::is_same_v<decltype(load_claims::reads), std::unordered_set<uri>>);
static_assert(std::is_same_v<decltype(load_claims::writes), std::unordered_set<uri>>);
static_assert(
    std::is_same_v<decltype(std::declval<const load_claims&>().conflicts_with(std::declval<const load_claims&>())),
                   bool>);

// An active job owns its immutable plan snapshot, derived claims, terminal
// result, and the completion state shared with the caller's handle.
static_assert(std::is_aggregate_v<load_job>);
static_assert(std::is_move_constructible_v<load_job>);
static_assert(std::is_same_v<decltype(load_job::request), load_request>);
static_assert(std::is_same_v<decltype(load_job::plan), std::shared_ptr<const load_plan>>);
static_assert(std::is_same_v<decltype(load_job::claims), load_claims>);
static_assert(std::is_same_v<decltype(load_job::result), load_result>);
static_assert(std::is_same_v<decltype(load_job::completion), std::shared_ptr<load_job::completion_state_type>>);
static_assert(std::is_same_v<decltype(load_job::state), load_job_state>);
static_assert(std::is_same_v<load_job::outcome_type, std::expected<void, std::error_code>>);
static_assert(std::is_same_v<load_job::handle_type,
                             cyberverse::runtime::execution::handle<std::expected<void, std::error_code>>>);
static_assert(std::is_same_v<load_coordinator::load_handle_type, load_job::handle_type>);
static_assert(std::is_same_v<decltype(load_result::values), std::unordered_map<uri, std::shared_ptr<asset_data>>>);
static_assert(std::is_same_v<decltype(load_result::error), std::error_code>);

// The coordinator merges scheduling and execution orchestration. It accesses
// the manager's private state through friendship; the constructor cannot be
// named here because manager::state is private.
static_assert(!std::is_copy_constructible_v<load_coordinator>);
static_assert(!std::is_move_constructible_v<load_coordinator>);
static_assert(std::is_same_v<decltype(std::declval<load_coordinator&>().spawn_load(std::declval<load_request>())),
                             load_coordinator::load_handle_type>);
static_assert(std::is_same_v<decltype(std::declval<load_coordinator&>().pump()), void>);
static_assert(std::is_same_v<decltype(std::declval<load_coordinator&>().on_job_finished(std::declval<std::uint64_t>(),
                                                                                        std::declval<load_result>())),
                             void>);
static_assert(std::is_same_v<decltype(std::declval<const load_coordinator&>().active_count()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const load_coordinator&>().has_pending()), bool>);

using data_map = std::unordered_map<uri, std::shared_ptr<asset_data>>;
using held_entries = std::vector<std::pair<uri, std::shared_ptr<asset_data>>>;
using manager_load_handle = cyberverse::runtime::execution::handle<std::expected<void, std::error_code>>;
using manager_acquire_result = std::tuple<asset_lease, manager_load_handle>;

static_assert(!std::is_copy_constructible_v<manager>);
static_assert(!std::is_move_constructible_v<manager>);
static_assert(
    std::is_same_v<manager::producer_map_type, std::unordered_map<std::string, std::unique_ptr<producer_base>>>);
static_assert(std::is_constructible_v<manager, manager::producer_map_type>);
static_assert(std::is_same_v<
              decltype(std::declval<manager&>().spawn_upsert_recipe(std::declval<std::span<const res_desc::recipe>>())),
              manager::load_handle_type>);
static_assert(std::is_same_v<manager::load_handle_type, manager_load_handle>);
static_assert(std::is_same_v<load_coordinator::load_handle_type, manager_load_handle>);
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<uri>())), std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().asset_contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().asset_generation()), generation_type>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().recipe_revision()), revision_type>);
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().asset_use_count(std::declval<uri>())), std::size_t>);
static_assert(!HasManagerContains<manager>);
static_assert(!HasManagerGeneration<manager>);
static_assert(!HasManagerUseCount<manager>);

// uri is a small trivially copyable handle: the single-URI overloads take it by
// value, not by const reference.
static_assert(std::is_same_v<decltype(std::declval<manager&>().acquire(std::declval<uri>())), manager_acquire_result>);
using manager_single_acquire = manager_acquire_result (manager::*)(uri);
static_assert(std::is_same_v<decltype(static_cast<manager_single_acquire>(&manager::acquire)), manager_single_acquire>);
// Bulk acquire returns one multi-URI lease plus a load observer.
static_assert(std::is_same_v<decltype(std::declval<manager&>().acquire(std::declval<std::span<const uri>>())),
                             manager_acquire_result>);

// Range get returns a plain asset-data map and writes the generation through
// an optional out-parameter; multi_get_result no longer exists.
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::span<const uri>>())), data_map>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::span<const uri>>(),
                                                                         std::declval<generation_type*>())),
                             data_map>);
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::array<uri, 1>>())), data_map>);
static_assert(!HasMultiGetResult<manager>);

static_assert(std::is_same_v<decltype(std::declval<const manager&>().compute_updates(std::declval<held_entries&>())),
                             manager::updates_diff>);
// asset_set hands its own map to compute_updates: the tracked map is traversed
// directly, without a per-call transform view or copy.
static_assert(std::is_same_v<decltype(std::declval<const manager&>().compute_updates(std::declval<const data_map&>())),
                             manager::updates_diff>);
static_assert(std::is_same_v<decltype(manager::updates_diff::generation), generation_type>);
static_assert(std::is_same_v<decltype(manager::updates_diff::updated), data_map>);

// The async load/update families were removed; acquire starts the load itself
// and returns its typed observer.
static_assert(!HasAsyncLoad<manager>);
static_assert(!HasAsyncUpdate<manager>);
static_assert(!HasUpsertRecipe<manager>);
static_assert(!HasStartLoad<manager>);
static_assert(!HasAsyncAcquire<manager>);
static_assert(!HasStartAcquire<manager>);

static_assert(std::is_constructible_v<asset_set, manager&>);
static_assert(!std::is_copy_constructible_v<asset_set>);
static_assert(std::is_move_constructible_v<asset_set>);
static_assert(
    std::is_same_v<decltype(std::declval<asset_set&>().acquire(std::declval<uri>())), asset_set::load_handle_type>);
static_assert(std::is_same_v<decltype(std::declval<asset_set&>().acquire(std::declval<std::span<const uri>>())),
                             asset_set::load_handle_type>);
static_assert(std::is_same_v<asset_set::load_handle_type, manager_load_handle>);
static_assert(std::is_same_v<decltype(std::declval<asset_set&>().update()), asset_set::update_result>);
static_assert(
    std::is_same_v<decltype(std::declval<const asset_set&>().get(std::declval<uri>())), std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set&>().pin()), asset_set::snapshot>);
static_assert(std::is_same_v<decltype(asset_set::update_result::updated), bool>);
static_assert(std::is_same_v<decltype(asset_set::update_result::generation), generation_type>);
static_assert(std::is_same_v<decltype(asset_set::update_result::acquired_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::loaded_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::updated_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::missing_count), std::size_t>);

static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().get(std::declval<uri>())),
                             std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().size()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().generation()), generation_type>);
static_assert(std::is_copy_constructible_v<asset_set::snapshot>);
static_assert(std::is_move_constructible_v<asset_set::snapshot>);

// ---------------------------------------------------------------------------
// Runtime contract: the trivially correct bookkeeping semantics of the data
// model. Loading, recipe evaluation, publication, and reaping are not
// implemented in this stage.
// ---------------------------------------------------------------------------

TEST_CASE("create_kind has stable canonical names", "[resource][model]") {
  REQUIRE(to_string(create_kind::manual) == "manual");
  REQUIRE(to_string(create_kind::recipe) == "recipe");
  REQUIRE(initial_generation == generation_type{ 0 });
  REQUIRE(initial_revision == revision_type{ 0 });
}

TEST_CASE("make_asset_data stores one typed immutable value", "[resource][model]") {
  auto mesh =
      make_asset_data<kind::mesh>(create_kind::manual, resource_model_test::mesh_data_stub{ .vertex_count = 12 });
  REQUIRE(mesh != nullptr);
  REQUIRE(mesh->kind() == kind::mesh);
  REQUIRE(mesh->create_by() == create_kind::manual);

  auto* typed = mesh->cast<kind::mesh>();
  REQUIRE(typed != nullptr);
  REQUIRE(typed->vertex_count == 12);

  // A kind mismatch is a null result, not an exception and not a reinterpreting
  // cast, so no RTTI is involved.
  REQUIRE(mesh->cast<kind::texture>() == nullptr);

  const asset_data& read_only = *mesh;
  REQUIRE(read_only.cast<kind::mesh>() == typed);
  REQUIRE(read_only.cast<kind::texture>() == nullptr);

  // Recipe-created values carry only their creation origin; recipe identity
  // lives on the graph node revision, not on asset_data. A publication pass
  // identifies the value by shared_ptr identity, not by a stored generation.
  auto recipe_mesh =
      make_asset_data<kind::mesh>(create_kind::recipe, resource_model_test::mesh_data_stub{ .vertex_count = 3 });
  REQUIRE(recipe_mesh->create_by() == create_kind::recipe);
  REQUIRE(recipe_mesh != mesh);
}

TEST_CASE("asset_lease tracks a set of demanded assets", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/lease_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/lease_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/lease_third");
  const uri fourth_uri = must_make_uri("@texture/cyberverse-engine/lease_fourth");
  const uri missing_uri = must_make_uri("@mesh/cyberverse-engine/lease_missing");

  {
    asset_lease empty;
    REQUIRE_FALSE(empty.is_attached());
    REQUIRE(empty.size() == 0);
    REQUIRE_FALSE(empty.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 0);
    empty.erase(first_uri);
    const std::array<uri, 1> no_targets{ first_uri };
    empty.erase(std::span<const uri>{ no_targets });
    empty.merge(empty);
    asset_lease& empty_alias = empty;
    empty.merge(std::move(empty_alias));
    REQUIRE_FALSE(empty.is_attached());

    asset_lease first = take_lease(owner.acquire(first_uri));
    REQUIRE(first.is_attached());
    REQUIRE(first.size() == 1);
    REQUIRE(first.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 1);
    REQUIRE(owner.asset_count() == 1);

    // A second acquire is an independent lease: the demand count adds up.
    asset_lease duplicate = take_lease(owner.acquire(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 2);

    // Copying a lease copies every URI and adds one demand reference per URI.
    asset_lease copied{ first };
    REQUIRE(copied.size() == 1);
    REQUIRE(copied.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 3);

    // Moving transfers the leases without touching the counts.
    asset_lease moved{ std::move(copied) };
    REQUIRE_FALSE(copied.is_attached());
    REQUIRE(moved.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 3);

    asset_lease assigned;
    assigned = moved;
    REQUIRE(assigned.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 4);
    assigned = std::move(moved);
    REQUIRE_FALSE(moved.is_attached());
    REQUIRE(assigned.contains(first_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 3);

    // Bulk acquire returns one lease keyed by URI: the duplicate third_uri
    // collapses into a single demand reference.
    const std::array<uri, 3> targets{ second_uri, third_uri, third_uri };
    asset_lease batch = take_lease(owner.acquire(std::span<const uri>{ targets }));
    REQUIRE(batch.is_attached());
    REQUIRE(batch.size() == 2);
    REQUIRE(batch.contains(second_uri));
    REQUIRE(batch.contains(third_uri));
    REQUIRE(owner.asset_use_count(second_uri) == 1);
    REQUIRE(owner.asset_use_count(third_uri) == 1);

    // A copying merge adds only the missing URIs; the source keeps its entries.
    first.merge(batch);
    REQUIRE(first.size() == 3);
    REQUIRE(first.contains(second_uri));
    REQUIRE(first.contains(third_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 3);
    REQUIRE(owner.asset_use_count(second_uri) == 2);
    REQUIRE(owner.asset_use_count(third_uri) == 2);
    REQUIRE(batch.size() == 2);

    // A copying merge of an overlapping lease keeps the destination entry and
    // leaves the source (and its demand reference) untouched.
    asset_lease overlapping_copy = take_lease(owner.acquire(third_uri));
    first.merge(overlapping_copy);
    REQUIRE(first.size() == 3);
    REQUIRE(overlapping_copy.size() == 1);
    REQUIRE(overlapping_copy.contains(third_uri));
    REQUIRE(owner.asset_use_count(third_uri) == 3);

    // A non-empty self merge is a no-op for both overloads.
    first.merge(first);
    asset_lease& first_alias = first;
    first.merge(std::move(first_alias));
    REQUIRE(first.size() == 3);
    REQUIRE(owner.asset_use_count(first_uri) == 3);
    REQUIRE(owner.asset_use_count(second_uri) == 2);
    REQUIRE(owner.asset_use_count(third_uri) == 3);

    asset_lease extra = take_lease(owner.acquire(fourth_uri));
    asset_lease reassigned = take_lease(owner.acquire(fourth_uri));
    REQUIRE(owner.asset_use_count(fourth_uri) == 2);
    reassigned = assigned;
    REQUIRE(owner.asset_use_count(fourth_uri) == 1);
    REQUIRE(owner.asset_use_count(first_uri) == 4);

    // A moving merge transfers missing URIs and empties the source.
    first.merge(std::move(extra));
    REQUIRE(first.size() == 4);
    REQUIRE(first.contains(fourth_uri));
    REQUIRE_FALSE(extra.is_attached());
    REQUIRE(owner.asset_use_count(fourth_uri) == 1);

    // A moving merge of a duplicate URI releases the source's redundant demand
    // reference and removes the entry, so the moved-from lease becomes empty.
    asset_lease overlapping_move = take_lease(owner.acquire(third_uri));
    REQUIRE(owner.asset_use_count(third_uri) == 4);
    first.merge(std::move(overlapping_move));
    REQUIRE_FALSE(overlapping_move.is_attached());
    REQUIRE(owner.asset_use_count(third_uri) == 3);

    // Erasing is idempotent and drops only this lease's demand reference.
    first.erase(first_uri);
    REQUIRE_FALSE(first.contains(first_uri));
    REQUIRE(first.size() == 3);
    REQUIRE(owner.asset_use_count(first_uri) == 3);

    const std::array<uri, 3> erased{ second_uri, third_uri, missing_uri };
    first.erase(std::span<const uri>{ erased });
    REQUIRE(first.size() == 1);
    REQUIRE(first.contains(fourth_uri));
    REQUIRE(owner.asset_use_count(second_uri) == 1);
    REQUIRE(owner.asset_use_count(third_uri) == 2);

    first.erase(fourth_uri);
    REQUIRE_FALSE(first.is_attached());
    REQUIRE(owner.asset_use_count(fourth_uri) == 0);
  }

  // Every lease above has been destroyed, so all demand references are gone.
  REQUIRE(owner.asset_use_count(first_uri) == 0);
  REQUIRE(owner.asset_use_count(second_uri) == 0);
  REQUIRE(owner.asset_use_count(third_uri) == 0);
  REQUIRE(owner.asset_use_count(fourth_uri) == 0);
  // Releasing demand never removes assets from the manager in this stage.
  REQUIRE(owner.asset_count() == 4);
}

TEST_CASE("asset_lease merge handles duplicate URIs", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/merge_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/merge_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/merge_third");

  {
    asset_lease base = take_lease(owner.acquire(first_uri));
    const std::array<uri, 2> source_targets{ first_uri, second_uri };
    asset_lease source = take_lease(owner.acquire(std::span<const uri>{ source_targets }));
    REQUIRE(owner.asset_use_count(first_uri) == 2);
    REQUIRE(owner.asset_use_count(second_uri) == 1);

    // Copy merge keeps the duplicate in the source and adds only the missing
    // URI to the destination.
    base.merge(source);
    REQUIRE(base.size() == 2);
    REQUIRE(source.size() == 2);
    REQUIRE(base.contains(second_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 2);
    REQUIRE(owner.asset_use_count(second_uri) == 2);

    // Move merge consumes the source completely: the duplicate reference is
    // released, the new URI is transferred, and the source ends up empty.
    const std::array<uri, 2> movable_targets{ first_uri, third_uri };
    asset_lease movable = take_lease(owner.acquire(std::span<const uri>{ movable_targets }));
    REQUIRE(owner.asset_use_count(first_uri) == 3);
    REQUIRE(owner.asset_use_count(third_uri) == 1);

    base.merge(std::move(movable));
    REQUIRE_FALSE(movable.is_attached());
    REQUIRE(base.size() == 3);
    REQUIRE(base.contains(third_uri));
    REQUIRE(owner.asset_use_count(first_uri) == 2);
    REQUIRE(owner.asset_use_count(third_uri) == 1);

    // Non-empty self merges are no-ops.
    base.merge(base);
    asset_lease& base_alias = base;
    base.merge(std::move(base_alias));
    REQUIRE(base.size() == 3);
    REQUIRE(owner.asset_use_count(first_uri) == 2);
    REQUIRE(owner.asset_use_count(second_uri) == 2);
    REQUIRE(owner.asset_use_count(third_uri) == 1);
  }

  REQUIRE(owner.asset_use_count(first_uri) == 0);
  REQUIRE(owner.asset_use_count(second_uri) == 0);
  REQUIRE(owner.asset_use_count(third_uri) == 0);
  REQUIRE(owner.asset_count() == 3);
}

TEST_CASE("recipe_graph manages named dependencies", "[resource][model]") {
  recipe_graph graph;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/graph_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/graph_second");
  const uri missing_uri = must_make_uri("@texture/cyberverse-engine/graph_missing");

  REQUIRE(graph.size() == 0);
  REQUIRE(graph.edge_count() == 0);
  REQUIRE_FALSE(graph.contains(first_uri));
  REQUIRE(graph.find(first_uri) == nullptr);

  recipe_node& first = graph.add_node(first_uri);
  recipe_node& second = graph.add_node(second_uri);
  REQUIRE(first.uri() == first_uri);
  REQUIRE(&graph.add_node(first_uri) == &first);
  REQUIRE(graph.size() == 2);
  REQUIRE(graph.contains(first_uri));
  REQUIRE(graph.find(first_uri) == &first);
  REQUIRE(graph.find(missing_uri) == nullptr);

  REQUIRE(graph.add_dependency(first_uri, "input", second_uri));
  REQUIRE(graph.edge_count() == 1);
  REQUIRE(first.dependencies().size() == 1);
  REQUIRE(first.dependency("input") == &second);
  REQUIRE(second.dependents().contains(&first));

  // Missing nodes, duplicate names/edges, self-edges, and cycles are rejected
  // without changing the adjacency or the edge count.
  REQUIRE_FALSE(graph.add_dependency(first_uri, "input", missing_uri));
  REQUIRE_FALSE(graph.add_dependency(missing_uri, "input", first_uri));
  REQUIRE_FALSE(graph.add_dependency(first_uri, "other", second_uri));
  REQUIRE_FALSE(graph.add_dependency(first_uri, "input", second_uri));
  REQUIRE_FALSE(graph.add_dependency(first_uri, "", second_uri));
  REQUIRE_FALSE(graph.add_dependency(first_uri, "self", first_uri));
  REQUIRE_FALSE(graph.add_dependency(second_uri, "back", first_uri));
  REQUIRE(graph.edge_count() == 1);
  REQUIRE(first.dependency("input") == &second);
  REQUIRE(second.dependents().contains(&first));

  // Removal by name is symmetric and idempotent.
  REQUIRE(graph.remove_dependency(first_uri, "input"));
  REQUIRE(graph.edge_count() == 0);
  REQUIRE(first.dependency("input") == nullptr);
  REQUIRE_FALSE(second.dependents().contains(&first));
  REQUIRE_FALSE(graph.remove_dependency(first_uri, "input"));

  // The URI overload removes the unique edge regardless of its name.
  REQUIRE(graph.add_dependency(first_uri, "texture", second_uri));
  REQUIRE(graph.remove_dependency(first_uri, second_uri));
  REQUIRE_FALSE(first.dependency("texture"));
  REQUIRE_FALSE(graph.remove_dependency(first_uri, missing_uri));
}

TEST_CASE("recipe_graph rejects cycles and keeps named adjacency symmetric", "[resource][model]") {
  recipe_graph graph;
  const uri a_uri = must_make_uri("@mesh/cyberverse-engine/graph_deps_a");
  const uri b_uri = must_make_uri("@texture/cyberverse-engine/graph_deps_b");
  const uri c_uri = must_make_uri("@texture/cyberverse-engine/graph_deps_c");
  const uri d_uri = must_make_uri("@mesh/cyberverse-engine/graph_deps_d");

  recipe_node& a = graph.add_node(a_uri);
  recipe_node& b = graph.add_node(b_uri);
  recipe_node& c = graph.add_node(c_uri);
  recipe_node& d = graph.add_node(d_uri);

  REQUIRE(graph.edge_count() == 0);
  REQUIRE(graph.add_dependency(a_uri, "b_input", b_uri));
  REQUIRE(graph.add_dependency(a_uri, "c_input", c_uri));
  REQUIRE(graph.add_dependency(b_uri, "d_input", d_uri));
  REQUIRE(graph.add_dependency(c_uri, "d_input", d_uri));
  REQUIRE(graph.edge_count() == 4);
  REQUIRE(a.dependencies().size() == 2);
  REQUIRE(a.dependency("b_input") == &b);
  REQUIRE(a.dependency("c_input") == &c);
  REQUIRE(d.dependents().size() == 2);
  REQUIRE(d.dependents().contains(&b));
  REQUIRE(d.dependents().contains(&c));

  // d cannot depend on a or b: a -> b -> d and a -> c -> d are already paths.
  const std::size_t edges_before_cycle = graph.edge_count();
  REQUIRE_FALSE(graph.add_dependency(d_uri, "a_input", a_uri));
  REQUIRE_FALSE(graph.add_dependency(d_uri, "b_input", b_uri));
  REQUIRE(graph.edge_count() == edges_before_cycle);
  REQUIRE_FALSE(d.dependency("a_input"));
  REQUIRE_FALSE(d.dependency("b_input"));

  // Removing by name updates both views and only the edge count.
  REQUIRE(graph.remove_dependency(a_uri, "b_input"));
  REQUIRE(graph.edge_count() == 3);
  REQUIRE_FALSE(a.dependency("b_input"));
  REQUIRE_FALSE(b.dependents().contains(&a));
  REQUIRE_FALSE(graph.remove_dependency(a_uri, "b_input"));

  // Removing by URI finds the unique edge with the remaining name.
  REQUIRE(graph.remove_dependency(a_uri, c_uri));
  REQUIRE(graph.edge_count() == 2);
  REQUIRE_FALSE(a.dependency("c_input"));
  REQUIRE_FALSE(c.dependents().contains(&a));

  // Every remaining directed edge is counted once across the dependency views.
  const std::size_t dependency_sum =
      a.dependencies().size() + b.dependencies().size() + c.dependencies().size() + d.dependencies().size();
  REQUIRE(dependency_sum == graph.edge_count());
}

TEST_CASE("desc::recipe carries producer and named dependencies", "[resource][model]") {
  res_desc::recipe desc{};
  REQUIRE(desc.uri.empty());
  REQUIRE(desc.role == res_desc::recipe_role::intermediate);
  REQUIRE_FALSE(desc.dependencies.has_value());
  REQUIRE(desc.producer.id.empty());
  REQUIRE(desc.producer.version == 0);
  REQUIRE_FALSE(desc.producer.params.has_value());

  desc.uri = "@mesh/cyberverse-engine/desc_mesh";
  desc.role = res_desc::recipe_role::terminal;
  desc.dependencies = std::unordered_map<std::string, res_desc::recipe_dependency>{
    { "albedo", res_desc::recipe_dependency{ .uri = "@texture/cyberverse-engine/desc_albedo" } },
    { "normal", res_desc::recipe_dependency{ .uri = "@texture/cyberverse-engine/desc_normal" } },
  };
  desc.producer.id = "mesh.decode";
  desc.producer.version = 3;
  desc.producer.params =
      res_desc::producer_params{ resource_model_test::producer_params_stub{ .format = 7, .label = "srgb" } };

  const res_desc::recipe copy = desc;
  REQUIRE(copy.uri == desc.uri);
  REQUIRE(copy.role == res_desc::recipe_role::terminal);
  REQUIRE(copy.dependencies.has_value());
  REQUIRE(copy.dependencies->size() == 2);
  REQUIRE(copy.dependencies->at("albedo").uri == "@texture/cyberverse-engine/desc_albedo");
  REQUIRE(copy.producer.id == desc.producer.id);
  REQUIRE(copy.producer.version == 3);
  REQUIRE(copy.producer.params.has_value());
  REQUIRE_FALSE(copy.producer.params->empty());
  REQUIRE(copy.producer.params->as<resource_model_test::producer_params_stub>()->format == 7);
  REQUIRE(copy.producer.params->as<resource_model_test::producer_params_stub>()->label == "srgb");

  const res_desc::recipe designated{
    .uri = "@texture/cyberverse-engine/desc_texture",
    .role = res_desc::recipe_role::terminal,
    .dependencies =
        std::unordered_map<std::string, res_desc::recipe_dependency>{
            { "source", res_desc::recipe_dependency{ .uri = "@texture/cyberverse-engine/desc_source" } },
        },
    .producer = res_desc::producer{ .id = "texture.decode", .version = 2, .params = std::nullopt },
  };
  REQUIRE(designated.dependencies.has_value());
  REQUIRE(designated.dependencies->size() == 1);
  REQUIRE(designated.dependencies->at("source").uri == "@texture/cyberverse-engine/desc_source");

  REQUIRE(to_string(res_desc::recipe_role::intermediate) == "intermediate");
  REQUIRE(to_string(res_desc::recipe_role::terminal) == "terminal");
}

TEST_CASE("producer params carry decoded values or source fragments", "[resource][model]") {
  using state = params_type::value_state;

  const params_type empty;
  REQUIRE(empty.empty());
  REQUIRE(empty.state() == state::empty);
  REQUIRE(empty.get() == nullptr);
  REQUIRE(empty.as<resource_model_test::producer_params_stub>() == nullptr);

  const params_type decoded{ resource_model_test::producer_params_stub{ .format = 7, .label = "srgb" } };
  REQUIRE_FALSE(decoded.empty());
  REQUIRE(decoded.state() == state::decoded);
  REQUIRE(decoded.get() != nullptr);
  REQUIRE(decoded.as<resource_model_test::producer_params_stub>()->format == 7);

  const params_type source =
      params_type::from_source(res_desc::recipe_format::json, R"({"format":9,"label":"source"})");
  REQUIRE_FALSE(source.empty());
  REQUIRE(source.state() == state::source);
  REQUIRE(source.get() == nullptr);
  REQUIRE(source.as<resource_model_test::producer_params_stub>() == nullptr);

  const params_type source_copy = source;
  REQUIRE(source_copy.state() == state::source);

  params_type move_source = source_copy;
  params_type move_target = std::move(move_source);
  REQUIRE(move_target.state() == state::source);
  REQUIRE(move_source.empty());
  REQUIRE(move_source.state() == state::empty);

  params_type assign_target;
  assign_target = std::move(move_target);
  REQUIRE(assign_target.state() == state::source);
  REQUIRE(move_target.empty());
  REQUIRE(move_target.state() == state::empty);

  // Empty source text is the documented no-parameter form.
  const params_type empty_text = params_type::from_source(res_desc::recipe_format::json, "");
  REQUIRE(empty_text.empty());
  REQUIRE(empty_text.state() == state::empty);

  // The factory only stages source text; parsing/validation belongs to the
  // format reader and typed decoder.
  const params_type not_json = params_type::from_source(res_desc::recipe_format::json, "not-json");
  REQUIRE(not_json.state() == state::source);
}

TEST_CASE("recipe_definition normalizes named dependencies", "[resource][model]") {
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/definition_target");
  const uri a_uri = must_make_uri("@texture/cyberverse-engine/definition_a");
  const uri b_uri = must_make_uri("@texture/cyberverse-engine/definition_b");
  const uri c_uri = must_make_uri("@texture/cyberverse-engine/definition_c");

  const recipe_definition definition{
    target_uri,
    kind::mesh,
    res_desc::recipe_role::terminal,
    { { "c_input", c_uri }, { "a_input", a_uri }, { "b_input", b_uri } },
    &resource_model_test::test_producer(),
    res_desc::producer{ .id = "mesh.decode",
                        .version = 2,
                        .params = res_desc::producer_params{ resource_model_test::producer_params_stub{
                            .format = 11, .label = "mesh" } } },
  };

  REQUIRE(definition.uri() == target_uri);
  REQUIRE(definition.kind() == kind::mesh);
  REQUIRE(definition.role() == res_desc::recipe_role::terminal);
  REQUIRE(definition.dependencies().size() == 3);
  REQUIRE(definition.dependencies()[0].name == "a_input");
  REQUIRE(definition.dependencies()[0].uri == a_uri);
  REQUIRE(definition.dependencies()[1].name == "b_input");
  REQUIRE(definition.dependencies()[1].uri == b_uri);
  REQUIRE(definition.dependencies()[2].name == "c_input");
  REQUIRE(definition.dependencies()[2].uri == c_uri);
  REQUIRE(definition.producer() == &resource_model_test::test_producer());
  REQUIRE(definition.producer_desc().id == "mesh.decode");
  REQUIRE(definition.producer_desc().version == 2);
  REQUIRE(definition.producer_desc().params.has_value());
  REQUIRE(definition.producer_desc().params->as<resource_model_test::producer_params_stub>()->format == 11);

  const recipe_definition copy = definition;
  REQUIRE(copy.uri() == target_uri);
  REQUIRE(copy.kind() == kind::mesh);
  REQUIRE(copy.role() == res_desc::recipe_role::terminal);
  REQUIRE(copy.dependencies().size() == 3);
  REQUIRE(copy.dependencies()[0].name == "a_input");
  REQUIRE(copy.dependencies()[0].uri == a_uri);
  REQUIRE(copy.producer() == &resource_model_test::test_producer());
  REQUIRE(copy.producer_desc().id == "mesh.decode");

  CHECK_THROWS_AS(
      recipe_definition(target_uri, kind::mesh, res_desc::recipe_role::terminal, {}, nullptr, res_desc::producer{}),
      std::invalid_argument);
  CHECK_THROWS_AS(recipe_definition(target_uri,
                                    kind::mesh,
                                    res_desc::recipe_role::terminal,
                                    { { "dup", a_uri }, { "dup", b_uri } },
                                    &resource_model_test::test_producer(),
                                    res_desc::producer{}),
                  std::invalid_argument);
  CHECK_THROWS_AS(recipe_definition(target_uri,
                                    kind::mesh,
                                    res_desc::recipe_role::terminal,
                                    { { "a", a_uri }, { "b", a_uri } },
                                    &resource_model_test::test_producer(),
                                    res_desc::producer{}),
                  std::invalid_argument);
  CHECK_THROWS_AS(recipe_definition(target_uri,
                                    kind::mesh,
                                    res_desc::recipe_role::terminal,
                                    { { "", a_uri } },
                                    &resource_model_test::test_producer(),
                                    res_desc::producer{}),
                  std::invalid_argument);
  CHECK_THROWS_AS(recipe_definition(target_uri,
                                    kind::texture,
                                    res_desc::recipe_role::terminal,
                                    {},
                                    &resource_model_test::test_producer(),
                                    res_desc::producer{}),
                  std::invalid_argument);
  CHECK_THROWS_AS(
      recipe_definition(target_uri,
                        kind::mesh,
                        res_desc::recipe_role::terminal,
                        {},
                        &resource_model_test::test_producer(),
                        res_desc::producer{
                            .id = "mesh.decode",
                            .version = 1,
                            .params = res_desc::producer_params::from_source(res_desc::recipe_format::json, "{}"),
                        }),
      std::invalid_argument);
}

TEST_CASE("recipe_node carries an immutable definition", "[resource][model]") {
  recipe_graph graph;
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/node_definition_target");
  const uri topology_uri = must_make_uri("@texture/cyberverse-engine/node_definition_topology");

  const auto definition =
      std::make_shared<const recipe_definition>(target_uri,
                                                kind::mesh,
                                                res_desc::recipe_role::terminal,
                                                std::vector<recipe_definition::dependency_type>{},
                                                &resource_model_test::test_producer(),
                                                res_desc::producer{ .id = "mesh.decode", .version = 1, .params = {} });
  recipe_node& node = graph.add_node(target_uri, definition);
  REQUIRE(node.definition() == definition);

  recipe_node& topology_only = graph.add_node(topology_uri);
  REQUIRE(topology_only.definition() == nullptr);

  const auto replacement =
      std::make_shared<const recipe_definition>(target_uri,
                                                kind::mesh,
                                                res_desc::recipe_role::terminal,
                                                std::vector<recipe_definition::dependency_type>{},
                                                &resource_model_test::test_producer(),
                                                res_desc::producer{ .id = "mesh.decode", .version = 2, .params = {} });
  REQUIRE(&graph.add_node(target_uri, replacement) == &node);
  REQUIRE(node.definition() == replacement);
  REQUIRE(&graph.add_node(target_uri) == &node);
  REQUIRE(node.definition() == replacement);
  REQUIRE(graph.size() == 2);
}

TEST_CASE("load_plan stores a validated closure", "[resource][model]") {
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/load_plan_target");
  const uri input_uri = must_make_uri("@texture/cyberverse-engine/load_plan_input");

  const auto target_definition = std::make_shared<const recipe_definition>(
      target_uri,
      kind::mesh,
      res_desc::recipe_role::terminal,
      std::vector<recipe_definition::dependency_type>{ { "input", input_uri } },
      &resource_model_test::test_producer(),
      res_desc::producer{ .id = "mesh.decode", .version = 1, .params = {} });
  const auto input_definition = std::make_shared<const recipe_definition>(
      input_uri,
      kind::texture,
      res_desc::recipe_role::intermediate,
      std::vector<recipe_definition::dependency_type>{},
      &resource_model_test::test_producer(),
      res_desc::producer{ .id = "texture.decode", .version = 1, .params = {} });

  auto sub_graph = std::make_unique<recipe_graph>();
  (void)sub_graph->add_node(target_uri, target_definition);
  (void)sub_graph->add_node(input_uri, input_definition);
  REQUIRE(sub_graph->add_dependency(target_uri, "input", input_uri));

  const std::shared_ptr<asset_data> input_value =
      make_asset_data<kind::texture>(create_kind::manual, resource_model_test::texture_data_stub{ .width = 4 });

  load_plan plan{ std::move(sub_graph),
                  load_plan::uri_set{ target_uri },
                  load_plan::uri_set{ target_uri },
                  load_plan::input_map{ { input_uri, input_value } },
                  std::vector<uri>{ target_uri } };

  REQUIRE(plan.sub_graph().size() == 2);
  REQUIRE(plan.sub_graph().find(target_uri)->definition() == target_definition);
  REQUIRE(plan.sub_graph().find(input_uri)->definition() == input_definition);
  REQUIRE(plan.dirty_nodes().contains(target_uri));
  REQUIRE(plan.load_nodes().contains(target_uri));
  REQUIRE_FALSE(plan.load_nodes().contains(input_uri));
  REQUIRE(plan.materialized_inputs().at(input_uri) == input_value);
  REQUIRE(plan.load_order().size() == 1);
  REQUIRE(plan.load_order()[0] == target_uri);

  // An empty plan is valid: no nodes, no inputs, and nothing to evaluate.
  load_plan empty_plan{ std::make_unique<recipe_graph>(),
                        load_plan::uri_set{},
                        load_plan::uri_set{},
                        load_plan::input_map{},
                        std::vector<uri>{} };
  REQUIRE(empty_plan.sub_graph().size() == 0);
  REQUIRE(empty_plan.dirty_nodes().empty());
  REQUIRE(empty_plan.load_nodes().empty());
  REQUIRE(empty_plan.materialized_inputs().empty());
  REQUIRE(empty_plan.load_order().empty());
}

TEST_CASE("load_plan rejects malformed plans", "[resource][model]") {
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/load_plan_bad_target");
  const uri input_uri = must_make_uri("@texture/cyberverse-engine/load_plan_bad_input");

  const auto target_definition = std::make_shared<const recipe_definition>(
      target_uri,
      kind::mesh,
      res_desc::recipe_role::terminal,
      std::vector<recipe_definition::dependency_type>{ { "input", input_uri } },
      &resource_model_test::test_producer(),
      res_desc::producer{ .id = "mesh.decode", .version = 1, .params = {} });
  const auto input_definition = std::make_shared<const recipe_definition>(
      input_uri,
      kind::texture,
      res_desc::recipe_role::intermediate,
      std::vector<recipe_definition::dependency_type>{},
      &resource_model_test::test_producer(),
      res_desc::producer{ .id = "texture.decode", .version = 1, .params = {} });
  const std::shared_ptr<asset_data> input_value =
      make_asset_data<kind::texture>(create_kind::manual, resource_model_test::texture_data_stub{ .width = 4 });

  const auto make_sub_graph = [&]() {
    auto graph = std::make_unique<recipe_graph>();
    (void)graph->add_node(target_uri, target_definition);
    (void)graph->add_node(input_uri, input_definition);
    REQUIRE(graph->add_dependency(target_uri, "input", input_uri));
    return graph;
  };

  CHECK_THROWS_AS(load_plan(std::unique_ptr<const recipe_graph>{},
                            load_plan::uri_set{},
                            load_plan::uri_set{},
                            load_plan::input_map{},
                            std::vector<uri>{}),
                  std::invalid_argument);

  CHECK_THROWS_AS(load_plan(make_sub_graph(),
                            load_plan::uri_set{ input_uri },
                            load_plan::uri_set{ target_uri },
                            load_plan::input_map{ { input_uri, input_value } },
                            std::vector<uri>{ target_uri }),
                  std::invalid_argument);

  {
    auto graph = std::make_unique<recipe_graph>();
    (void)graph->add_node(target_uri);
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{},
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = std::make_unique<recipe_graph>();
    (void)graph->add_node(target_uri, target_definition);
    (void)graph->add_node(input_uri, input_definition);
    REQUIRE(graph->add_dependency(target_uri, "renamed", input_uri));
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{ { input_uri, input_value } },
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = make_sub_graph();
    REQUIRE(graph->remove_dependency(target_uri, "input"));
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{ { input_uri, input_value } },
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = make_sub_graph();
    (void)graph->add_node(input_uri, input_definition);
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{},
                              load_plan::uri_set{ target_uri, input_uri },
                              load_plan::input_map{},
                              std::vector<uri>{ target_uri, input_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = make_sub_graph();
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{},
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = make_sub_graph();
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{ { input_uri, nullptr } },
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }

  {
    auto graph = make_sub_graph();
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{},
                              load_plan::uri_set{ target_uri, input_uri },
                              load_plan::input_map{ { input_uri, input_value } },
                              std::vector<uri>{ input_uri, target_uri }),
                    std::invalid_argument);
  }

  {
    const auto empty_producer_definition =
        std::make_shared<const recipe_definition>(target_uri,
                                                  kind::mesh,
                                                  res_desc::recipe_role::terminal,
                                                  std::vector<recipe_definition::dependency_type>{},
                                                  &resource_model_test::test_producer(),
                                                  res_desc::producer{ .id = "", .version = 1, .params = {} });
    auto graph = std::make_unique<recipe_graph>();
    (void)graph->add_node(target_uri, empty_producer_definition);
    CHECK_THROWS_AS(load_plan(std::move(graph),
                              load_plan::uri_set{ target_uri },
                              load_plan::uri_set{ target_uri },
                              load_plan::input_map{},
                              std::vector<uri>{ target_uri }),
                    std::invalid_argument);
  }
}

TEST_CASE("manager acquire returns a demand lease and a failed-load handle", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/manager_acquire_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/manager_acquire_second");

  REQUIRE(owner.asset_generation() == initial_generation);
  REQUIRE(owner.asset_count() == 0);
  REQUIRE(owner.asset_use_count(first_uri) == 0);

  // No recipe is committed, so the acquire request fails its plan synchronously
  // with an unknown target. Demand registration still succeeds.
  auto [single, single_load] = owner.acquire(first_uri);
  REQUIRE(single_load.is_attached());
  REQUIRE(single_load.wait());
  REQUIRE_FALSE(single_load.value().has_value());
  REQUIRE(single_load.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));
  REQUIRE(single.is_attached());
  REQUIRE(single.size() == 1);
  REQUIRE(single.contains(first_uri));
  REQUIRE(owner.asset_use_count(first_uri) == 1);
  REQUIRE(owner.asset_contains(first_uri));
  REQUIRE(owner.get(first_uri) == nullptr);
  REQUIRE(owner.asset_count() == 1);

  // Acquiring an existing URI only adds an independent demand reference; it
  // does not create a second asset.
  auto [repeated, repeated_load] = owner.acquire(first_uri);
  REQUIRE(repeated_load.wait());
  REQUIRE_FALSE(repeated_load.value().has_value());
  REQUIRE(repeated.is_attached());
  REQUIRE(owner.asset_use_count(first_uri) == 2);
  REQUIRE(owner.asset_count() == 1);

  // The bulk overload returns one lease per distinct URI. Duplicates inside
  // the batch collapse into a single demand reference, and all missing targets
  // share one acquire request.
  const std::array<uri, 3> targets{ first_uri, second_uri, second_uri };
  auto [bulk, bulk_load] = owner.acquire(std::span<const uri>{ targets });
  REQUIRE(bulk_load.is_attached());
  REQUIRE(bulk_load.wait());
  REQUIRE_FALSE(bulk_load.value().has_value());
  REQUIRE(bulk.is_attached());
  REQUIRE(bulk.size() == 2);
  REQUIRE(bulk.contains(first_uri));
  REQUIRE(bulk.contains(second_uri));
  REQUIRE(owner.asset_use_count(first_uri) == 3);
  REQUIRE(owner.asset_use_count(second_uri) == 1);
  REQUIRE(owner.asset_count() == 2);
  REQUIRE(owner.asset_generation() == initial_generation);

  // A batch whose targets all already exist takes the shared-lock path and
  // still takes one new demand reference per distinct URI.
  auto [existing, existing_load] = owner.acquire(std::span<const uri>{ targets });
  REQUIRE(existing_load.wait());
  REQUIRE_FALSE(existing_load.value().has_value());
  REQUIRE(existing.size() == targets.size() - 1);
  REQUIRE(owner.asset_use_count(first_uri) == 4);
  REQUIRE(owner.asset_use_count(second_uri) == 2);
  REQUIRE(owner.asset_count() == 2);

  // An empty batch leases nothing, touches no asset, and starts no load.
  auto [no_targets, no_targets_load] = owner.acquire(std::span<const uri>{});
  REQUIRE_FALSE(no_targets_load.is_attached());
  REQUIRE_FALSE(no_targets.is_attached());
  REQUIRE(owner.asset_count() == 2);
}

TEST_CASE("manager acquire does not reload a published asset", "[resource][model]") {
  resource_model_test::ensure_default_scheduler();

  auto producers = resource_model_test::make_producer_map();
  auto* mesh_producer = static_cast<resource_model_test::producer_stub*>(producers["mesh.decode"].get());
  manager owner{ std::move(producers) };

  const std::string text = "@mesh/cyberverse-engine/acquire_published";
  const uri target = must_make_uri(text);
  res_desc::recipe desc = resource_model_test::make_recipe(text);

  auto update = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(mesh_producer->execute_calls.load() == 1);
  const generation_type published_generation = owner.asset_generation();

  auto [lease, load] = owner.acquire(target);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  REQUIRE(mesh_producer->execute_calls.load() == 1);
  REQUIRE(owner.asset_generation() == published_generation);
  REQUIRE(owner.get(target) != nullptr);
}

TEST_CASE("compute_updates ignores recipe revision when the asset pointer is unchanged", "[resource][model]") {
  resource_model_test::ensure_default_scheduler();

  auto producers = resource_model_test::make_producer_map();
  auto* mesh_producer = static_cast<resource_model_test::producer_stub*>(producers["mesh.decode"].get());
  mesh_producer->reuse_output = true;
  manager owner{ std::move(producers) };

  const std::string text = "@mesh/cyberverse-engine/revision_vs_asset_pointer";
  const uri target = must_make_uri(text);
  res_desc::recipe desc = resource_model_test::make_recipe(text);

  auto first = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(first.is_attached());
  REQUIRE(first.wait());
  REQUIRE(first.value().has_value());
  const std::shared_ptr<asset_data> published = owner.get(target);
  REQUIRE(published != nullptr);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  REQUIRE(owner.asset_generation() == initial_generation + 1);

  // Start tracking the published value before the revision-only commit.
  asset_set set{ owner };
  auto load = set.acquire(target);
  REQUIRE(load.is_attached());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  REQUIRE(set.get(target) == nullptr);
  const asset_set::update_result initial = set.update();
  REQUIRE(initial.updated);
  REQUIRE(set.get(target) == published);

  // Re-submitting the same definition executes the producer again. The producer
  // returns the first value pointer, so the recipe graph advances but the
  // published asset value is pointer-identical.
  auto second = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(second.is_attached());
  REQUIRE(second.wait());
  REQUIRE(second.value().has_value());
  REQUIRE(mesh_producer->execute_calls.load() == 2);
  REQUIRE(owner.get(target) == published);
  REQUIRE(owner.recipe_revision() == initial_revision + 2);
  REQUIRE(owner.asset_generation() == initial_generation + 2);

  // compute_updates compares asset pointers, not recipe revisions. The graph
  // revision moved, but the held value is still the current published value.
  const std::unordered_map<uri, std::shared_ptr<asset_data>> held{ { target, published } };
  const manager::updates_diff diff = owner.compute_updates(held);
  REQUIRE(diff.updated.empty());
  REQUIRE(diff.generation == owner.asset_generation());

  // asset_set follows the same contract and records the new asset generation;
  // it does not treat the graph revision as an asset-data change.
  const asset_set::update_result result = set.update();
  REQUIRE_FALSE(result.updated);
  REQUIRE(result.generation == owner.asset_generation());
  REQUIRE(set.get(target) == published);
}

TEST_CASE("manager acquire reports an unknown recipe", "[resource][model]") {
  manager owner{ resource_model_test::make_producer_map() };
  const uri target = must_make_uri("@mesh/cyberverse-engine/acquire_unknown");

  auto [lease, load] = owner.acquire(target);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE(load.wait());
  REQUIRE_FALSE(load.value().has_value());
  REQUIRE(load.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));
  REQUIRE(owner.get(target) == nullptr);
  REQUIRE(owner.asset_generation() == initial_generation);
}

TEST_CASE("manager acquire defers behind an in-flight recipe update", "[resource][model]") {
  resource_model_test::ensure_default_scheduler();

  manager::producer_map_type producers;
  auto gated = std::make_unique<resource_model_test::gated_producer>();
  auto* gated_impl = gated.get();
  producers.emplace("mesh.decode", std::move(gated));
  manager owner{ std::move(producers) };

  const std::string text = "@mesh/cyberverse-engine/acquire_deferred";
  const uri target = must_make_uri(text);
  res_desc::recipe desc = resource_model_test::make_recipe(text);

  auto update = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(update.is_attached());
  REQUIRE(resource_model_test::wait_for_flag(gated_impl->started));

  // The recipe is not committed yet, so the acquire request is deferred behind
  // the active update instead of failing as an unknown target.
  auto [lease, load] = owner.acquire(target);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE_FALSE(observed_terminal(load));

  gated_impl->release->store(true);
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  REQUIRE(owner.get(target) != nullptr);
  // The acquire re-planned to an empty plan after the update published the
  // target; the producer ran exactly once and only the update advanced the
  // generation.
  REQUIRE(gated_impl->calls.load() == 1);
  REQUIRE(owner.asset_generation() == initial_generation + 1);
}

TEST_CASE("manager acquire cancellation is reported through the handle", "[resource][model]") {
  resource_model_test::ensure_default_scheduler();

  manager::producer_map_type producers;
  auto gated = std::make_unique<resource_model_test::gated_producer>();
  auto* gated_impl = gated.get();
  producers.emplace("mesh.decode", std::move(gated));
  manager owner{ std::move(producers) };

  const std::string text = "@mesh/cyberverse-engine/acquire_cancelled";
  res_desc::recipe desc = resource_model_test::make_recipe(text);

  auto update = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(update.is_attached());
  REQUIRE(resource_model_test::wait_for_flag(gated_impl->started));

  auto [lease, load] = owner.acquire(must_make_uri(text));
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  load.cancel();

  gated_impl->release->store(true);
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(load.wait());
  REQUIRE_FALSE(load.value().has_value());
  REQUIRE(load.value().error() == std::make_error_code(std::errc::operation_canceled));
  REQUIRE(gated_impl->calls.load() == 1);
}

TEST_CASE("manager get returns asset data maps and optional generation", "[resource][model]") {
  manager owner;
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/manager_get_target");
  const uri missing_uri = must_make_uri("@mesh/cyberverse-engine/manager_get_missing");
  const std::array<uri, 2> lookup{ target_uri, missing_uri };

  // Every requested URI gets an entry; missing assets map to null and are not
  // created by a read.
  generation_type observed = 123;
  const data_map absent = owner.get(std::span<const uri>{ lookup }, &observed);
  REQUIRE(observed == initial_generation);
  REQUIRE(absent.size() == lookup.size());
  REQUIRE(absent.at(target_uri) == nullptr);
  REQUIRE(absent.at(missing_uri) == nullptr);
  REQUIRE(owner.asset_count() == 0);

  // A demand lease keeps the slot present; the unloaded value is still
  // reported as null together with the current generation.
  {
    auto [acquired_lease, acquired_load] = owner.acquire(target_uri);
    REQUIRE(acquired_lease.is_attached());
    REQUIRE(acquired_load.is_attached());
    generation_type current = 123;
    const data_map values = owner.get(std::span<const uri>{ lookup }, &current);
    REQUIRE(current == initial_generation);
    REQUIRE(values.size() == lookup.size());
    REQUIRE(values.at(target_uri) == nullptr);
    REQUIRE(owner.asset_count() == 1);
    REQUIRE(owner.asset_use_count(target_uri) == 1);

    // The out-generation parameter is optional.
    const data_map plain = owner.get(std::span<const uri>{ lookup });
    REQUIRE(plain.size() == lookup.size());
    REQUIRE(plain.at(target_uri) == nullptr);
  }

  // There is no public reaping entry point in this stage, so releasing the
  // last lease leaves the asset in place for the future update pass.
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_contains(target_uri));
  REQUIRE(owner.asset_use_count(target_uri) == 0);

  // Any URI range can be used, including a plain array, and duplicate URIs
  // collapse into one map entry.
  const std::array<uri, 3> duplicates{ target_uri, missing_uri, target_uri };
  const data_map from_array = owner.get(duplicates);
  REQUIRE(from_array.size() == 2);
  REQUIRE(from_array.at(target_uri) == nullptr);
  REQUIRE(from_array.at(missing_uri) == nullptr);
}

TEST_CASE("manager compute_updates compares held asset data pointers", "[resource][model]") {
  manager owner;
  const uri tracked_uri = must_make_uri("@mesh/cyberverse-engine/compute_updates_tracked");
  const uri untracked_uri = must_make_uri("@texture/cyberverse-engine/compute_updates_untracked");

  auto [lease, load] = owner.acquire(tracked_uri);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_use_count(tracked_uri) == 1);

  // Holding no data (null pointers) while the manager publishes nothing is not
  // a difference. The caller map is handed over directly, exactly like
  // asset_set::update does.
  data_map held_map{ { tracked_uri, nullptr }, { untracked_uri, nullptr } };
  const manager::updates_diff no_change = owner.compute_updates(held_map);
  REQUIRE(no_change.generation == owner.asset_generation());
  REQUIRE(no_change.updated.empty());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_use_count(tracked_uri) == 1);

  // A held value differs from the manager's current null slot, so the URI is
  // reported as changed with a null current value. A null held value for an
  // untracked URI stays unchanged.
  const auto held_data =
      make_asset_data<kind::mesh>(create_kind::manual, resource_model_test::mesh_data_stub{ .vertex_count = 1 });
  held_map.insert_or_assign(tracked_uri, held_data);
  const manager::updates_diff changed = owner.compute_updates(held_map);
  REQUIRE(changed.generation == owner.asset_generation());
  REQUIRE(changed.updated.size() == 1);
  REQUIRE(changed.updated.contains(tracked_uri));
  REQUIRE(changed.updated.at(tracked_uri) == nullptr);

  // A vector of explicit (uri, held data) pairs is accepted too.
  const held_entries held_pairs{ { tracked_uri, held_data }, { untracked_uri, nullptr } };
  const manager::updates_diff pair_changed = owner.compute_updates(held_pairs);
  REQUIRE(pair_changed.generation == owner.asset_generation());
  REQUIRE(pair_changed.updated.size() == 1);
  REQUIRE(pair_changed.updated.contains(tracked_uri));

  // The "held pointer == current non-null pointer" branch is unreachable until
  // the manager publication pass exists; see docs/resource_model.md.

  // compute_updates registers no demand and creates no slot.
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_use_count(tracked_uri) == 1);
}

TEST_CASE("producer_registry resolves producers and binds params", "[resource][model]") {
  producer_registry::producer_map_type producers;
  producers.emplace("mesh.decode", std::make_unique<resource_model_test::producer_stub>());
  auto throwing = std::make_unique<resource_model_test::producer_stub>();
  throwing->throw_load_params = true;
  producers.emplace("throw.decode", std::move(throwing));

  auto decoding = std::make_unique<resource_model_test::producer_stub>();
  auto* decoding_stub = decoding.get();
  decoding_stub->params_result = std::make_shared<const resource_model_test::producer_params_stub>(
      resource_model_test::producer_params_stub{ .format = 9, .label = "decoded" });
  producers.emplace("params.decode", std::move(decoding));

  producer_registry registry{ std::move(producers) };
  REQUIRE(registry.contains("mesh.decode"));
  REQUIRE_FALSE(registry.contains("missing"));
  REQUIRE(registry.find("mesh.decode") != nullptr);
  REQUIRE(registry.find("missing") == nullptr);

  const res_desc::producer descriptor{
    .id = "mesh.decode",
    .version = 1,
    .params = {},
  };
  REQUIRE(registry.validate(descriptor));

  const auto params =
      registry.load_params("mesh.decode", 1, params_type::from_source(res_desc::recipe_format::json, "{}"));
  REQUIRE(params.has_value());
  REQUIRE(params->empty());
  REQUIRE_FALSE(
      registry.load_params("missing", 1, params_type::from_source(res_desc::recipe_format::json, "{}")).has_value());
  REQUIRE_FALSE(registry.load_params("throw.decode", 1, params_type::from_source(res_desc::recipe_format::json, "{}"))
                    .has_value());

  // A source declaration is decoded through the resolved producer.
  const res_desc::producer source_declaration{
    .id = "params.decode",
    .version = 3,
    .params = res_desc::producer_params::from_source(res_desc::recipe_format::json, R"({"format":9})"),
  };
  const auto source_bound = registry.bind_params(*registry.find("params.decode"), source_declaration);
  REQUIRE(source_bound.has_value());
  REQUIRE(source_bound->as<resource_model_test::producer_params_stub>()->format == 9);
  REQUIRE(decoding_stub->load_params_calls.load() == 1);
  REQUIRE(decoding_stub->last_params_version == 3);
  REQUIRE(decoding_stub->last_params_state == params_type::value_state::source);

  // Decoded and empty declarations pass through without another producer call.
  const res_desc::producer decoded_declaration{
    .id = "params.decode",
    .version = 3,
    .params = res_desc::producer_params{ resource_model_test::producer_params_stub{ .format = 4, .label = "typed" } },
  };
  const auto decoded_bound = registry.bind_params(*registry.find("params.decode"), decoded_declaration);
  REQUIRE(decoded_bound.has_value());
  REQUIRE(decoded_bound->as<resource_model_test::producer_params_stub>()->format == 4);
  REQUIRE(decoding_stub->load_params_calls.load() == 1);

  const res_desc::producer empty_declaration{ .id = "params.decode", .version = 3, .params = {} };
  const auto empty_bound = registry.bind_params(*registry.find("params.decode"), empty_declaration);
  REQUIRE(empty_bound.has_value());
  REQUIRE(empty_bound->empty());
  REQUIRE(decoding_stub->load_params_calls.load() == 1);

  // A producer-returned error code is forwarded unchanged.
  decoding_stub->load_params_error = std::make_error_code(std::errc::illegal_byte_sequence);
  const auto failed = registry.bind_params(*registry.find("params.decode"), source_declaration);
  REQUIRE_FALSE(failed.has_value());
  REQUIRE(failed.error() == std::make_error_code(std::errc::illegal_byte_sequence));

  const auto load_failed =
      registry.load_params("params.decode", 3, params_type::from_source(res_desc::recipe_format::json, "{}"));
  REQUIRE_FALSE(load_failed.has_value());
  REQUIRE(load_failed.error() == std::make_error_code(std::errc::illegal_byte_sequence));

  producer_registry::producer_map_type empty_id;
  empty_id.emplace("", std::make_unique<resource_model_test::producer_stub>());
  CHECK_THROWS_AS(producer_registry{ std::move(empty_id) }, std::invalid_argument);

  producer_registry::producer_map_type null_producer;
  null_producer.emplace("null", nullptr);
  CHECK_THROWS_AS(producer_registry{ std::move(null_producer) }, std::invalid_argument);

  manager::producer_map_type invalid_manager_producers;
  invalid_manager_producers.emplace("", std::make_unique<resource_model_test::producer_stub>());
  CHECK_THROWS_AS(manager{ std::move(invalid_manager_producers) }, std::invalid_argument);
}

TEST_CASE("load_claims detects read/write conflicts", "[resource][model]") {
  const uri first = must_make_uri("@mesh/cyberverse-engine/claims_first");
  const uri second = must_make_uri("@texture/cyberverse-engine/claims_second");

  load_claims lhs;
  lhs.reads.insert(first);
  lhs.writes.insert(second);

  load_claims read_first;
  read_first.reads.insert(first);
  REQUIRE_FALSE(lhs.conflicts_with(read_first));
  REQUIRE_FALSE(read_first.conflicts_with(lhs));

  load_claims write_second;
  write_second.writes.insert(second);
  REQUIRE(lhs.conflicts_with(write_second));
  REQUIRE(write_second.conflicts_with(lhs));

  load_claims write_first;
  write_first.writes.insert(first);
  REQUIRE(lhs.conflicts_with(write_first));
  REQUIRE(write_first.conflicts_with(lhs));

  load_claims read_second;
  read_second.reads.insert(second);
  REQUIRE(lhs.conflicts_with(read_second));
  REQUIRE(read_second.conflicts_with(lhs));

  const load_claims empty;
  REQUIRE_FALSE(lhs.conflicts_with(empty));
  REQUIRE_FALSE(empty.conflicts_with(lhs));

  // A claim always conflicts with itself because its writes overlap.
  REQUIRE(lhs.conflicts_with(lhs));
}

TEST_CASE("manager spawn_upsert_recipe reports prebuild errors through handles", "[resource][model]") {
  manager owner{ resource_model_test::make_producer_map() };
  const std::string mesh_text = "@mesh/cyberverse-engine/spawn_prebuild_mesh";

  const std::array<res_desc::recipe, 0> none{};
  const auto empty = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ none });
  REQUIRE(empty.is_attached());
  REQUIRE(observed_terminal(empty));
  REQUIRE(empty.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE(empty.value().has_value());

  res_desc::recipe invalid_uri = resource_model_test::make_recipe("not-a-uri");
  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &invalid_uri, 1 });
  REQUIRE(handle.is_attached());
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());

  res_desc::recipe unknown_producer = resource_model_test::make_recipe(mesh_text, {}, "not.registered");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &unknown_producer, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));

  res_desc::recipe empty_dependency_name = resource_model_test::make_recipe(
      mesh_text, { { "", "@texture/cyberverse-engine/spawn_missing" } }, "mesh.decode");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &empty_dependency_name, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  res_desc::recipe invalid_dependency_uri =
      resource_model_test::make_recipe(mesh_text, { { "input", "not-a-uri" } }, "mesh.decode");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &invalid_dependency_uri, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());

  res_desc::recipe empty_producer_id = resource_model_test::make_recipe(mesh_text, {}, "");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &empty_producer_id, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  res_desc::recipe duplicate_dependency_uri =
      resource_model_test::make_recipe(mesh_text,
                                       { { "first", "@texture/cyberverse-engine/spawn_missing" },
                                         { "second", "@texture/cyberverse-engine/spawn_missing" } },
                                       "mesh.decode");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &duplicate_dependency_uri, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  res_desc::recipe duplicate_recipe = resource_model_test::make_recipe(mesh_text);
  const std::array<res_desc::recipe, 2> duplicate_batch{ duplicate_recipe, duplicate_recipe };
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ duplicate_batch });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  {
    auto producers = resource_model_test::make_producer_map();
    auto failing = std::make_unique<resource_model_test::producer_stub>();
    failing->validation_result = false;
    producers["mesh.decode"] = std::move(failing);
    manager rejecting_owner{ std::move(producers) };
    res_desc::recipe desc = resource_model_test::make_recipe(mesh_text);
    handle = rejecting_owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
    REQUIRE(observed_terminal(handle));
    REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
    REQUIRE_FALSE(handle.value().has_value());
    REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));
  }

  {
    auto producers = resource_model_test::make_producer_map();
    auto throwing = std::make_unique<resource_model_test::producer_stub>();
    throwing->throw_validate = true;
    producers["mesh.decode"] = std::move(throwing);
    manager throwing_owner{ std::move(producers) };
    res_desc::recipe desc = resource_model_test::make_recipe(mesh_text);
    CHECK_THROWS_AS(throwing_owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 }),
                    std::runtime_error);
  }
}

TEST_CASE("manager binds source producer params at definition conversion", "[resource][model]") {
  resource_model_test::ensure_default_scheduler();

  auto producers = resource_model_test::make_producer_map();
  auto* mesh_producer = static_cast<resource_model_test::producer_stub*>(producers["mesh.decode"].get());
  mesh_producer->params_result = std::make_shared<const resource_model_test::producer_params_stub>(
      resource_model_test::producer_params_stub{ .format = 9, .label = "decoded" });

  manager owner{ std::move(producers) };
  const std::string source_text = "@mesh/cyberverse-engine/spawn_source_mesh";

  res_desc::recipe source_desc = resource_model_test::make_recipe(source_text);
  source_desc.producer.version = 4;
  source_desc.producer.params =
      res_desc::producer_params::from_source(res_desc::recipe_format::json, R"({"format":9,"label":"decoded"})");

  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &source_desc, 1 });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait());
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.value().has_value());
  REQUIRE(mesh_producer->load_params_calls.load() == 1);
  REQUIRE(mesh_producer->last_params_version == 4);
  REQUIRE(mesh_producer->last_params_state == params_type::value_state::source);
  REQUIRE(mesh_producer->validate_params_format == 9);
  REQUIRE(owner.get(must_make_uri(source_text)) != nullptr);

  // Already-decoded parameters bypass the producer's decoding hook.
  const std::string decoded_text = "@mesh/cyberverse-engine/spawn_decoded_mesh";
  res_desc::recipe decoded = resource_model_test::make_recipe(decoded_text);
  decoded.producer.params = res_desc::producer_params{
    resource_model_test::producer_params_stub{ .format = 3, .label = "typed" },
  };
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &decoded, 1 });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait());
  REQUIRE(handle.value().has_value());
  REQUIRE(mesh_producer->load_params_calls.load() == 1);
  REQUIRE(mesh_producer->validate_params_format == 3);
  REQUIRE(owner.get(must_make_uri(decoded_text)) != nullptr);
}

TEST_CASE("manager reports producer param decode errors through handles", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto* mesh_producer = static_cast<resource_model_test::producer_stub*>(producers["mesh.decode"].get());

  manager owner{ std::move(producers) };
  const std::string mesh_text = "@mesh/cyberverse-engine/spawn_source_error";

  res_desc::recipe source_desc = resource_model_test::make_recipe(mesh_text);
  source_desc.producer.params =
      res_desc::producer_params::from_source(res_desc::recipe_format::json, R"({"bad":true})");

  mesh_producer->load_params_error = std::make_error_code(std::errc::illegal_byte_sequence);
  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &source_desc, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::illegal_byte_sequence));
  REQUIRE(owner.get(must_make_uri(mesh_text)) == nullptr);
  REQUIRE(owner.asset_generation() == initial_generation);

  // A throwing decode hook is an implementation defect and is reported as
  // invalid_argument instead of unwinding the caller.
  mesh_producer->load_params_error = {};
  mesh_producer->throw_load_params = true;
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &source_desc, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));
  REQUIRE(owner.get(must_make_uri(mesh_text)) == nullptr);
  REQUIRE(owner.asset_generation() == initial_generation);
}

TEST_CASE("manager spawn_upsert_recipe delegates graph validation to coordinator", "[resource][model]") {
  manager owner{ resource_model_test::make_producer_map() };
  const std::string mesh_text = "@mesh/cyberverse-engine/spawn_graph_mesh";
  const std::string texture_text = "@texture/cyberverse-engine/spawn_graph_texture";
  const std::string missing_text = "@texture/cyberverse-engine/spawn_graph_missing";

  res_desc::recipe missing_dependency =
      resource_model_test::make_recipe(mesh_text, { { "input", missing_text } }, "mesh.decode");
  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &missing_dependency, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));

  res_desc::recipe self_dependency =
      resource_model_test::make_recipe(mesh_text, { { "self", mesh_text } }, "mesh.decode");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &self_dependency, 1 });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  res_desc::recipe first = resource_model_test::make_recipe(mesh_text, { { "texture", texture_text } }, "mesh.decode");
  res_desc::recipe second = resource_model_test::make_recipe(texture_text, { { "mesh", mesh_text } }, "texture.decode");
  const std::array<res_desc::recipe, 2> cycle{ first, second };
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ cycle });
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));

  // The same batch without the back edge is valid and is submitted as an
  // asynchronous stdexec task. Waiting observes the completion callback and
  // the graph commit performed by on_job_finished().
  resource_model_test::ensure_default_scheduler();
  res_desc::recipe texture = resource_model_test::make_recipe(texture_text, {}, "texture.decode");
  res_desc::recipe mesh = resource_model_test::make_recipe(mesh_text, { { "texture", texture_text } }, "mesh.decode");
  const std::array<res_desc::recipe, 2> valid_batch{ mesh, texture };
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ valid_batch });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait());
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE(handle.value().has_value());
  REQUIRE(owner.get(must_make_uri(texture_text)) != nullptr);
  REQUIRE(owner.get(must_make_uri(mesh_text)) != nullptr);
  REQUIRE(owner.asset_generation() == initial_generation + 1);

  // A subsequent request that depends on the committed mesh proves that the
  // asynchronous completion path committed the first batch to the graph.
  res_desc::recipe dependent = resource_model_test::make_recipe(
      "@mesh/cyberverse-engine/spawn_graph_dependent", { { "mesh", mesh_text } }, "mesh.decode");
  handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &dependent, 1 });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait());
  REQUIRE(observed_terminal(handle));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE(handle.value().has_value());
  REQUIRE(owner.get(must_make_uri("@mesh/cyberverse-engine/spawn_graph_dependent")) != nullptr);
  REQUIRE(owner.asset_generation() == initial_generation + 2);
}

TEST_CASE("asset_set tracks acquired URIs, updates and pins copies", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/asset_set_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/asset_set_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/asset_set_third");

  asset_set set{ owner };
  REQUIRE(set.pin().size() == 0);
  REQUIRE(set.get(first_uri) == nullptr);

  const auto first_load = set.acquire(first_uri);
  REQUIRE(first_load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_use_count(first_uri) == 1);
  REQUIRE(set.get(first_uri) == nullptr);
  REQUIRE(set.pin().size() == 1);

  // A duplicate acquire keeps one tracked URI and one demand reference: the
  // manager lease is consumed by the set's lease merge.
  const auto duplicate_load = set.acquire(first_uri);
  REQUIRE(duplicate_load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.asset_use_count(first_uri) == 1);
  REQUIRE(set.pin().size() == 1);

  const asset_set::snapshot before = set.pin();
  REQUIRE(before.size() == 1);
  REQUIRE(before.contains(first_uri));
  REQUIRE(before.get(first_uri) == nullptr);
  REQUIRE(before.generation() == owner.asset_generation());

  const std::array<uri, 2> batch{ second_uri, third_uri };
  const auto batch_load = set.acquire(std::span<const uri>{ batch });
  REQUIRE(batch_load.is_attached());
  REQUIRE(owner.asset_count() == 3);
  REQUIRE(owner.asset_use_count(second_uri) == 1);
  REQUIRE(owner.asset_use_count(third_uri) == 1);

  // pin() copies the current map: the old view does not grow with the set.
  REQUIRE(before.size() == 1);
  REQUIRE(set.pin().size() == 3);
  REQUIRE(set.get(second_uri) == nullptr);

  // No asset data has been published by the manager in this stage, so update()
  // applies no changes but still reports bookkeeping.
  const asset_set::update_result result = set.update();
  REQUIRE_FALSE(result.updated);
  REQUIRE(result.updated_count == 0);
  REQUIRE(result.acquired_count == 3);
  REQUIRE(result.loaded_count == 0);
  REQUIRE(result.missing_count == 3);
  REQUIRE(result.generation == owner.asset_generation());

  const asset_set::snapshot after = set.pin();
  REQUIRE(after.size() == 3);
  REQUIRE(after.contains(second_uri));
  REQUIRE(after.get(second_uri) == nullptr);
  REQUIRE(after.generation() == result.generation);
}

TEST_CASE("load_plan builder derives claims and reports missing dependencies", "[resource][model]") {
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/plan_target");
  const uri missing_uri = must_make_uri("@texture/cyberverse-engine/plan_missing");
  recipe_graph graph;

  const auto definition = std::make_shared<const recipe_definition>(
      target_uri,
      kind::mesh,
      res_desc::recipe_role::terminal,
      std::vector<recipe_definition::dependency_type>{ { "texture", missing_uri } },
      &resource_model_test::test_producer(),
      res_desc::producer{ .id = "mesh.decode",
                          .version = 1,
                          .params = res_desc::producer_params{
                              resource_model_test::producer_params_stub{ .format = 1, .label = "missing" } } });

  load_request request;
  request.kind = load_request_kind::update;
  request.definitions.push_back(definition);

  auto result = build_load_plan(graph, request, {});
  REQUIRE_FALSE(result);
  REQUIRE(result.error().reason == load_plan_error_reason::missing_dependency);
  REQUIRE(result.error().dependency == missing_uri);

  load_request empty_request;
  empty_request.kind = load_request_kind::update;
  auto empty_plan = build_load_plan(graph, empty_request, {});
  REQUIRE(empty_plan);
  REQUIRE((*empty_plan)->dirty_nodes().empty());
  REQUIRE((*empty_plan)->load_nodes().empty());
  REQUIRE((*empty_plan)->load_order().empty());
  REQUIRE(derive_load_claims(**empty_plan).writes.empty());
  REQUIRE(derive_load_claims(**empty_plan).reads.empty());
}

TEST_CASE("recipe_graph builds dependency closures and merges candidates", "[resource][model]") {
  auto make_definition = [](uri target) {
    return std::make_shared<const recipe_definition>(
        target,
        target.kind(),
        res_desc::recipe_role::intermediate,
        std::vector<recipe_definition::dependency_type>{},
        &resource_model_test::test_producer(),
        res_desc::producer{ .id = "test.produce",
                            .version = 1,
                            .params = res_desc::producer_params{
                                resource_model_test::producer_params_stub{ .format = 1, .label = "graph" } } });
  };

  const uri a = must_make_uri("@texture/cyberverse-engine/graph_a");
  const uri b = must_make_uri("@texture/cyberverse-engine/graph_b");
  const uri c = must_make_uri("@texture/cyberverse-engine/graph_c");
  const uri d = must_make_uri("@texture/cyberverse-engine/graph_d");
  const uri missing = must_make_uri("@texture/cyberverse-engine/graph_missing");

  recipe_graph graph;
  (void)graph.add_node(a, make_definition(a));
  (void)graph.add_node(b, make_definition(b));
  (void)graph.add_node(c, make_definition(c));
  (void)graph.add_node(d, make_definition(d));
  REQUIRE(graph.add_dependency(a, "b", b));
  REQUIRE(graph.add_dependency(b, "c", c));

  const auto closure = graph.build_sub_graph(std::array{ a, missing });
  REQUIRE(closure != nullptr);
  REQUIRE(closure->size() == 3);
  REQUIRE(closure->contains(a));
  REQUIRE(closure->contains(b));
  REQUIRE(closure->contains(c));
  REQUIRE_FALSE(closure->contains(d));
  REQUIRE(closure->edge_count() == 2);

  // Merging a candidate replaces A's outgoing edge while preserving an
  // external dependent C -> A that is not part of the source graph.
  recipe_graph merge_target;
  (void)merge_target.add_node(a, make_definition(a));
  (void)merge_target.add_node(b, make_definition(b));
  (void)merge_target.add_node(c, make_definition(c));
  REQUIRE(merge_target.add_dependency(a, "b", b));
  REQUIRE(merge_target.add_dependency(c, "a", a));

  // Merging a graph into itself is a no-op that keeps the graph intact.
  REQUIRE(merge_target.merge_sub_graph(merge_target));
  REQUIRE(merge_target.revision() == initial_revision);
  REQUIRE(merge_target.edge_count() == 2);

  recipe_graph candidate;
  (void)candidate.add_node(a, make_definition(a));
  (void)candidate.add_node(d, make_definition(d));
  REQUIRE(candidate.add_dependency(a, "d", d));
  REQUIRE(merge_target.merge_sub_graph(candidate));

  REQUIRE(merge_target.find(a)->dependencies().size() == 1);
  REQUIRE(merge_target.find(a)->dependencies().at("d")->uri() == d);
  REQUIRE(merge_target.find(c)->dependencies().at("a")->uri() == a);
  REQUIRE(merge_target.find(d) != nullptr);
}

TEST_CASE("recipe_graph assigns graph-local revisions on merge", "[resource][model]") {
  auto make_definition = [](uri target) {
    return std::make_shared<const recipe_definition>(
        target,
        target.kind(),
        res_desc::recipe_role::intermediate,
        std::vector<recipe_definition::dependency_type>{},
        &resource_model_test::test_producer(),
        res_desc::producer{ .id = "test.produce",
                            .version = 1,
                            .params = res_desc::producer_params{
                                resource_model_test::producer_params_stub{ .format = 1, .label = "revision" } } });
  };

  const uri a = must_make_uri("@texture/cyberverse-engine/revision_a");
  const uri b = must_make_uri("@texture/cyberverse-engine/revision_b");
  const uri c = must_make_uri("@texture/cyberverse-engine/revision_c");

  recipe_graph target;
  recipe_node& target_a = target.add_node(a, make_definition(a));
  recipe_node& target_b = target.add_node(b, make_definition(b));
  REQUIRE(target.revision() == initial_revision);
  REQUIRE(target_a.revision() == initial_revision);
  REQUIRE(target_b.revision() == initial_revision);

  // The candidate carries its own revisions; the target must ignore them and
  // stamp every source node with the target graph's next revision.
  recipe_graph candidate;
  (void)candidate.add_node(a, make_definition(a));
  candidate.advance_revision();
  candidate.advance_revision();
  recipe_node& candidate_c = candidate.add_node(c, make_definition(c));
  REQUIRE(candidate.revision() == initial_revision + 2);
  REQUIRE(candidate_c.revision() == initial_revision + 2);

  REQUIRE(target.merge_sub_graph(candidate));
  REQUIRE(target.revision() == initial_revision); // merge does not advance
  REQUIRE(target.find(a)->revision() == initial_revision + 1);
  REQUIRE(target.find(c)->revision() == initial_revision + 1);
  REQUIRE(target.find(b)->revision() == initial_revision);
  REQUIRE(candidate.revision() == initial_revision + 2);
  REQUIRE(candidate.find(c)->revision() == initial_revision + 2);

  target.advance_revision();
  REQUIRE(target.revision() == initial_revision + 1);
  REQUIRE(target.find(a)->revision() == target.revision());
  REQUIRE(target.find(c)->revision() == target.revision());
  REQUIRE(target.find(b)->revision() < target.revision());

  // A detached subgraph starts a new revision lineage; source revisions are not
  // copied across graph objects.
  const auto closure = target.build_sub_graph(std::array{ a });
  REQUIRE(closure->revision() == initial_revision);
  REQUIRE(closure->find(a)->revision() == initial_revision);
}

TEST_CASE("recipe_graph rejects cyclic merges without changing the graph", "[resource][model]") {
  auto make_definition = [](uri target) {
    return std::make_shared<const recipe_definition>(
        target,
        target.kind(),
        res_desc::recipe_role::intermediate,
        std::vector<recipe_definition::dependency_type>{},
        &resource_model_test::test_producer(),
        res_desc::producer{ .id = "test.produce",
                            .version = 1,
                            .params = res_desc::producer_params{
                                resource_model_test::producer_params_stub{ .format = 1, .label = "graph" } } });
  };
  const uri a = must_make_uri("@texture/cyberverse-engine/cycle_a");
  const uri b = must_make_uri("@texture/cyberverse-engine/cycle_b");

  recipe_graph target;
  (void)target.add_node(a, make_definition(a));
  (void)target.add_node(b, make_definition(b));
  REQUIRE(target.add_dependency(a, "b", b));

  recipe_graph candidate;
  // A is topology-only here, so it keeps the target's A -> B edge while B is a
  // real replacement and adds B -> A. The merged graph would be cyclic.
  (void)candidate.add_node(a);
  (void)candidate.add_node(b, make_definition(b));
  REQUIRE(candidate.add_dependency(b, "a", a));
  candidate.advance_revision();

  const revision_type target_revision = target.revision();
  const revision_type a_revision = target.find(a)->revision();
  const revision_type b_revision = target.find(b)->revision();
  REQUIRE_FALSE(target.merge_sub_graph(candidate));
  REQUIRE(target.revision() == target_revision);
  REQUIRE(target.find(a)->revision() == a_revision);
  REQUIRE(target.find(b)->revision() == b_revision);
  REQUIRE(target.find(a)->dependencies().size() == 1);
  REQUIRE(target.find(a)->dependencies().begin()->second->uri() == b);
  REQUIRE(target.find(b)->dependencies().empty());
}

TEST_CASE("asset_slot_set publishes values and advances generation", "[resource][model]") {
  asset_slot_set slots;
  const uri target = must_make_uri("@texture/cyberverse-engine/slot_publish_target");

  auto first =
      make_asset_data<kind::texture>(create_kind::manual, resource_model_test::texture_data_stub{ .width = 8 });
  auto second =
      make_asset_data<kind::texture>(create_kind::manual, resource_model_test::texture_data_stub{ .width = 16 });

  REQUIRE(slots.generation() == initial_generation);
  slots.publish(target, first);
  const auto slot = slots.find(target);
  REQUIRE(slot != nullptr);
  REQUIRE(slots.data_of(slot) == first);
  REQUIRE(slots.generation() == initial_generation);

  slots.advance_generation();
  REQUIRE(slots.generation() == initial_generation + 1);

  slots.publish(target, second);
  REQUIRE(slots.data_of(slots.find(target)) == second);
  slots.publish(target, nullptr);
  REQUIRE(slots.data_of(slots.find(target)) == nullptr);

  slots.advance_generation();
  REQUIRE(slots.generation() == initial_generation + 2);
}

TEST_CASE("producer execution failures do not commit graph or publish data", "[resource][model]") {
  const std::string null_text = "@mesh/cyberverse-engine/execute_null";
  const std::string throw_text = "@mesh/cyberverse-engine/execute_throw";

  {
    auto producers = resource_model_test::make_producer_map();
    auto failing = std::make_unique<resource_model_test::producer_stub>();
    failing->output_kind = cyberverse::resource::kind::mesh;
    failing->return_null_result = true;
    producers["mesh.decode"] = std::move(failing);
    manager owner{ std::move(producers) };
    resource_model_test::ensure_default_scheduler();
    REQUIRE(owner.recipe_revision() == initial_revision);

    res_desc::recipe desc = resource_model_test::make_recipe(null_text);
    auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
    REQUIRE(handle.wait());
    REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
    REQUIRE_FALSE(handle.value().has_value());
    REQUIRE(owner.get(must_make_uri(null_text)) == nullptr);
    REQUIRE(owner.asset_generation() == initial_generation);
    REQUIRE(owner.recipe_revision() == initial_revision);
  }

  {
    auto producers = resource_model_test::make_producer_map();
    auto failing = std::make_unique<resource_model_test::producer_stub>();
    failing->output_kind = cyberverse::resource::kind::mesh;
    failing->throw_execute = true;
    producers["mesh.decode"] = std::move(failing);
    manager owner{ std::move(producers) };
    resource_model_test::ensure_default_scheduler();
    REQUIRE(owner.recipe_revision() == initial_revision);

    res_desc::recipe desc = resource_model_test::make_recipe(throw_text);
    auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
    REQUIRE(handle.wait());
    REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
    REQUIRE_FALSE(handle.value().has_value());
    REQUIRE(owner.get(must_make_uri(throw_text)) == nullptr);
    REQUIRE(owner.asset_generation() == initial_generation);
    REQUIRE(owner.recipe_revision() == initial_revision);
  }

  {
    auto producers = resource_model_test::make_producer_map();
    auto wrong_kind = std::make_unique<resource_model_test::producer_stub>();
    wrong_kind->output_kind = cyberverse::resource::kind::texture;
    producers["mesh.decode"] = std::move(wrong_kind);
    manager owner{ std::move(producers) };
    resource_model_test::ensure_default_scheduler();

    res_desc::recipe desc = resource_model_test::make_recipe("@mesh/cyberverse-engine/execute_wrong_kind");
    auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
    REQUIRE(handle.wait());
    REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
    REQUIRE_FALSE(handle.value().has_value());
    REQUIRE(handle.value().error() == std::make_error_code(std::errc::invalid_argument));
    REQUIRE(owner.get(must_make_uri("@mesh/cyberverse-engine/execute_wrong_kind")) == nullptr);
    REQUIRE(owner.asset_generation() == initial_generation);
  }
}

TEST_CASE("manager load reports wave progress through the handle", "[resource][model]") {
  manager owner{ resource_model_test::make_producer_map() };
  resource_model_test::ensure_default_scheduler();

  res_desc::recipe desc = resource_model_test::make_recipe("@mesh/cyberverse-engine/progress_target");
  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait());
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE(handle.value().has_value());
  CHECK(handle.progress() == 1.0f);
}

TEST_CASE("manager load cancellation leaves the graph and generation unchanged", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto blocking = std::make_unique<resource_model_test::blocking_producer>();
  auto started = blocking->started;
  auto observed = blocking->observed;
  producers["mesh.decode"] = std::move(blocking);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();
  REQUIRE(owner.recipe_revision() == initial_revision);

  const std::string text = "@mesh/cyberverse-engine/cancel_target";
  res_desc::recipe desc = resource_model_test::make_recipe(text);
  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
  REQUIRE(handle.is_attached());

  while (!started->load()) {
    std::this_thread::yield();
  }
  handle.cancel();
  REQUIRE(handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  CHECK(handle.value().error() == std::make_error_code(std::errc::operation_canceled));
  CHECK(owner.get(must_make_uri(text)) == nullptr);
  CHECK(owner.asset_generation() == initial_generation);
  CHECK(owner.recipe_revision() == initial_revision);
  CHECK(observed->load());
}

TEST_CASE("manager destruction cancels and joins an in-flight load", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto blocking = std::make_unique<resource_model_test::blocking_producer>();
  auto started = blocking->started;
  auto observed = blocking->observed;
  producers["mesh.decode"] = std::move(blocking);

  {
    manager owner{ std::move(producers) };
    resource_model_test::ensure_default_scheduler();

    res_desc::recipe desc = resource_model_test::make_recipe("@mesh/cyberverse-engine/destroy_target");
    auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &desc, 1 });
    REQUIRE(handle.is_attached());
    while (!started->load()) {
      std::this_thread::yield();
    }
    // The manager is destroyed with the job in flight; its destructor must
    // cancel and join the job before the state it references goes away.
  }
  CHECK(observed->load());
}

TEST_CASE("manager defers a dependent request behind an active provider", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto gate_release = gate->release;
  producers["gate.decode"] = std::move(gate);
  auto recorder = std::make_unique<resource_model_test::recording_producer>();
  auto* recorder_observer = recorder.get();
  producers["record.decode"] = std::move(recorder);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string provider_text = "@mesh/cyberverse-engine/deferred_provider";
  const std::string dependent_text = "@mesh/cyberverse-engine/deferred_dependent";
  res_desc::recipe provider = resource_model_test::make_recipe(provider_text, {}, "gate.decode");
  res_desc::recipe dependent =
      resource_model_test::make_recipe(dependent_text, { { "provider", provider_text } }, "record.decode");

  auto provider_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &provider, 1 });
  REQUIRE(resource_model_test::wait_for_flag(gate_started));
  auto dependent_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &dependent, 1 });
  // The provider is not committed yet, so the dependent must stay pending
  // instead of failing immediately.
  CHECK_FALSE(observed_terminal(dependent_handle));

  gate_release->store(true);
  REQUIRE(provider_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(provider_handle.value().has_value());
  REQUIRE(dependent_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(dependent_handle.value().has_value());
  REQUIRE(owner.get(must_make_uri(dependent_text)) != nullptr);
  REQUIRE(owner.asset_generation() == initial_generation + 2);

  const auto provider_data = owner.get(must_make_uri(provider_text));
  std::lock_guard lock(recorder_observer->mutex);
  REQUIRE(recorder_observer->calls.load() == 1);
  REQUIRE(recorder_observer->names == std::vector<std::string>{ "provider" });
  REQUIRE(recorder_observer->values.size() == 1);
  REQUIRE(recorder_observer->values[0] == provider_data);
}

TEST_CASE("manager fails a deferred dependent after its provider is cancelled", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto stop_observed = gate->stop_observed;
  producers["gate.decode"] = std::move(gate);
  auto recorder = std::make_unique<resource_model_test::recording_producer>();
  producers["record.decode"] = std::move(recorder);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string provider_text = "@mesh/cyberverse-engine/cancelled_provider";
  const std::string dependent_text = "@mesh/cyberverse-engine/cancelled_dependent";
  res_desc::recipe provider = resource_model_test::make_recipe(provider_text, {}, "gate.decode");
  res_desc::recipe dependent =
      resource_model_test::make_recipe(dependent_text, { { "provider", provider_text } }, "record.decode");

  auto provider_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &provider, 1 });
  REQUIRE(resource_model_test::wait_for_flag(gate_started));
  auto dependent_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &dependent, 1 });
  CHECK_FALSE(observed_terminal(dependent_handle));

  provider_handle.cancel();
  REQUIRE(provider_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE_FALSE(provider_handle.value().has_value());
  REQUIRE(provider_handle.value().error() == std::make_error_code(std::errc::operation_canceled));
  REQUIRE(dependent_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE_FALSE(dependent_handle.value().has_value());
  CHECK(dependent_handle.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));
  CHECK(owner.get(must_make_uri(dependent_text)) == nullptr);
  CHECK(owner.asset_generation() == initial_generation);
  CHECK(stop_observed->load());
}

TEST_CASE("manager defers a conflicting same-target request and retries it", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto gate_release = gate->release;
  producers["gate.decode"] = std::move(gate);
  auto recorder = std::make_unique<resource_model_test::recording_producer>();
  producers["record.decode"] = std::move(recorder);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string target_text = "@mesh/cyberverse-engine/conflicting_target";
  res_desc::recipe first = resource_model_test::make_recipe(target_text, {}, "gate.decode");
  res_desc::recipe second = resource_model_test::make_recipe(target_text, {}, "record.decode");

  auto first_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &first, 1 });
  REQUIRE(resource_model_test::wait_for_flag(gate_started));
  auto second_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &second, 1 });
  CHECK_FALSE(observed_terminal(second_handle));

  gate_release->store(true);
  REQUIRE(first_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(first_handle.value().has_value());
  REQUIRE(second_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(second_handle.value().has_value());
  REQUIRE(owner.get(must_make_uri(target_text)) != nullptr);
  REQUIRE(owner.asset_generation() == initial_generation + 2);
}

TEST_CASE("manager admits an independent request while another job is active", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto gate_release = gate->release;
  producers["gate.decode"] = std::move(gate);
  auto recorder = std::make_unique<resource_model_test::recording_producer>();
  producers["record.decode"] = std::move(recorder);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string blocked_text = "@mesh/cyberverse-engine/concurrent_blocked";
  const std::string independent_text = "@mesh/cyberverse-engine/concurrent_independent";
  res_desc::recipe blocked = resource_model_test::make_recipe(blocked_text, {}, "gate.decode");
  res_desc::recipe independent = resource_model_test::make_recipe(independent_text, {}, "record.decode");

  auto blocked_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &blocked, 1 });
  REQUIRE(resource_model_test::wait_for_flag(gate_started));
  auto independent_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &independent, 1 });

  REQUIRE(independent_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(independent_handle.value().has_value());
  REQUIRE(owner.get(must_make_uri(independent_text)) != nullptr);

  gate_release->store(true);
  REQUIRE(blocked_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(blocked_handle.value().has_value());
  REQUIRE(owner.asset_generation() == initial_generation + 2);
}

TEST_CASE("manager discards successful earlier waves when a later wave fails", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto failing_texture = std::make_unique<resource_model_test::producer_stub>();
  failing_texture->output_kind = kind::texture;
  failing_texture->return_null_result = true;
  producers["texture.decode"] = std::move(failing_texture);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string upstream_text = "@mesh/cyberverse-engine/partial_upstream";
  const std::string failing_text = "@texture/cyberverse-engine/partial_failure";
  res_desc::recipe upstream = resource_model_test::make_recipe(upstream_text, {}, "mesh.decode");
  res_desc::recipe failing =
      resource_model_test::make_recipe(failing_text, { { "mesh", upstream_text } }, "texture.decode");
  const std::array<res_desc::recipe, 2> batch{ upstream, failing };

  auto handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ batch });
  REQUIRE(handle.is_attached());
  REQUIRE(handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(handle.value().has_value());
  CHECK(owner.get(must_make_uri(upstream_text)) == nullptr);
  CHECK(owner.get(must_make_uri(failing_text)) == nullptr);
  CHECK(owner.asset_generation() == initial_generation);
}

TEST_CASE("manager destruction cancels active jobs and pending dependents", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();
  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto stop_observed = gate->stop_observed;
  producers["gate.decode"] = std::move(gate);
  auto recorder = std::make_unique<resource_model_test::recording_producer>();
  producers["record.decode"] = std::move(recorder);

  load_coordinator::load_handle_type provider_handle;
  load_coordinator::load_handle_type dependent_handle;
  {
    manager owner{ std::move(producers) };
    resource_model_test::ensure_default_scheduler();

    const std::string provider_text = "@mesh/cyberverse-engine/destroy_pending_provider";
    const std::string dependent_text = "@mesh/cyberverse-engine/destroy_pending_dependent";
    res_desc::recipe provider = resource_model_test::make_recipe(provider_text, {}, "gate.decode");
    res_desc::recipe dependent =
        resource_model_test::make_recipe(dependent_text, { { "provider", provider_text } }, "record.decode");

    provider_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &provider, 1 });
    REQUIRE(resource_model_test::wait_for_flag(gate_started));
    dependent_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &dependent, 1 });
    CHECK_FALSE(observed_terminal(dependent_handle));
  }

  REQUIRE(provider_handle.wait_timeout(std::chrono::seconds(5)));
  REQUIRE(dependent_handle.wait_timeout(std::chrono::seconds(5)));
  CHECK_FALSE(provider_handle.value().has_value());
  CHECK_FALSE(dependent_handle.value().has_value());
  CHECK(provider_handle.value().error() == std::make_error_code(std::errc::operation_canceled));
  CHECK(dependent_handle.value().error() == std::make_error_code(std::errc::operation_canceled));
  CHECK(stop_observed->load());
}

TEST_CASE("manager skips dispatching a cancelled deferred request", "[resource][model]") {
  auto producers = resource_model_test::make_producer_map();

  auto gate = std::make_unique<resource_model_test::gated_producer>();
  auto gate_started = gate->started;
  auto gate_release = gate->release;
  auto* gate_observer = gate.get();
  producers["gate.decode"] = std::move(gate);

  // The dependent producer records calls; it must never be dispatched because
  // the request is cancelled while it is deferred.
  auto dependent = std::make_unique<resource_model_test::gated_producer>();
  auto* dependent_observer = dependent.get();
  producers["dependent.decode"] = std::move(dependent);

  manager owner{ std::move(producers) };
  resource_model_test::ensure_default_scheduler();

  const std::string provider_text = "@mesh/cyberverse-engine/cancel_deferred_provider";
  const std::string dependent_text = "@mesh/cyberverse-engine/cancel_deferred_dependent";
  res_desc::recipe provider = resource_model_test::make_recipe(provider_text, {}, "gate.decode");
  res_desc::recipe dependent_desc =
      resource_model_test::make_recipe(dependent_text, { { "provider", provider_text } }, "dependent.decode");

  auto provider_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &provider, 1 });
  REQUIRE(resource_model_test::wait_for_flag(gate_started));

  auto dependent_handle = owner.spawn_upsert_recipe(std::span<const res_desc::recipe>{ &dependent_desc, 1 });
  REQUIRE(dependent_handle.is_attached());
  // The provider is still active, so the dependent cannot be admitted yet.
  CHECK_FALSE(observed_terminal(dependent_handle));

  dependent_handle.cancel();

  gate_release->store(true);
  REQUIRE(provider_handle.wait());
  REQUIRE(dependent_handle.wait());

  REQUIRE(dependent_handle.status() == cyberverse::runtime::execution::handle_status::success);
  REQUIRE_FALSE(dependent_handle.value().has_value());
  CHECK(dependent_handle.value().error() == std::make_error_code(std::errc::operation_canceled));
  CHECK(dependent_observer->calls.load() == 0);
  CHECK(gate_observer->calls.load() == 1);
}
