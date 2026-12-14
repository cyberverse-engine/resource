/**
 * @file resource_flow_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief End-to-end manager, producer, and acquire flow tests
 * @version 0.3
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <boost/describe.hpp>
#include <stdexec/execution.hpp>

#include "cyberverse/resource.hpp"
#include "cyberverse/resource/desc/format/json/recipe_json.hpp"
#include "cyberverse/resource/desc/format_decoder.hpp"
#include "cyberverse/runtime/execution/scheduler.hpp"

// Two kinds that the component tests do not use, so this translation unit can
// own their data-type specializations without colliding with another test TU.
namespace resource_flow_test {

/** @brief Produced script payload. */
struct script_payload {
  std::string text;
  std::string tag;
};

/** @brief Produced binary payload. */
struct binary_payload {
  std::size_t byte_count = 0;
  std::string tag;
};

/** @brief Decoded parameters for the script source producer. */
struct script_params {
  int length = 0;
  std::string tag;
};

/** @brief Decoded parameters for the binary pack producer. */
struct binary_params {
  int factor = 0;
  std::string tag;
};

BOOST_DESCRIBE_STRUCT(script_params, (), (length, tag))
BOOST_DESCRIBE_STRUCT(binary_params, (), (factor, tag))

} // namespace resource_flow_test

namespace cyberverse {
namespace resource {

template <>
struct asset_data_impl_type<kind::script> {
  using type = resource_flow_test::script_payload;
};

template <>
struct asset_data_impl_type<kind::binary> {
  using type = resource_flow_test::binary_payload;
};

} // namespace resource
} // namespace cyberverse

namespace {

using cyberverse::resource::asset_data;
using cyberverse::resource::asset_set;
using cyberverse::resource::create_kind;
using cyberverse::resource::initial_generation;
using cyberverse::resource::initial_revision;
using cyberverse::resource::kind;
using cyberverse::resource::make_asset_data;
using cyberverse::resource::manager;
using cyberverse::resource::must_make_uri;
using cyberverse::resource::producer_base;
using cyberverse::resource::uri;
using cyberverse::resource::desc::params_decoder;
using cyberverse::resource::desc::parse_recipe_json;
using cyberverse::resource::desc::recipe;
using cyberverse::resource::desc::recipe_role;
using cyberverse::runtime::execution::default_scheduler;
using cyberverse::runtime::execution::handle_status;
using cyberverse::runtime::execution::scheduler_errc;
using cyberverse::runtime::execution::scheduler_init_options;

constexpr std::string_view script_uri_text = "@script/cyberverse-engine/flow_source";
constexpr std::string_view pack_uri_text = "@binary/cyberverse-engine/flow_pack";

/** @brief URIs used by the mock configuration. */
struct flow_uris {
  uri script;
  uri pack;
};

/** @brief Register the two flow URIs. */
[[nodiscard]] flow_uris make_flow_uris() {
  return flow_uris{ .script = must_make_uri(script_uri_text), .pack = must_make_uri(pack_uri_text) };
}

/** @brief Source producer that turns decoded params into a script payload. */
class script_source_producer final : public producer_base {
public:
  [[nodiscard]] bool
  validate(std::uint32_t version, const params_type& params, std::span<input_declaration_type> inputs) const override {
    const auto* decoded = params.as<resource_flow_test::script_params>();
    return version == 1 && inputs.empty() && decoded != nullptr && decoded->length > 0;
  }

  [[nodiscard]] task_type execute(std::uint32_t, const params_type& params, std::span<input_data_type>) const override {
    execute_calls.fetch_add(1);
    const auto* decoded = params.as<resource_flow_test::script_params>();
    const int length = decoded == nullptr ? 0 : decoded->length;
    const std::string tag = decoded == nullptr ? std::string{} : decoded->tag;
    co_return make_asset_data<kind::script>(create_kind::recipe,
                                            resource_flow_test::script_payload{
                                                .text = std::string(static_cast<std::size_t>(length), 's'),
                                                .tag = std::move(tag),
                                            });
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type& params) const override {
    load_params_calls.fetch_add(1);
    resource_flow_test::script_params decoded{};
    auto result = params_decoder<resource_flow_test::script_params>{}.decode(params, decoded);
    if (!result) {
      return std::unexpected(result.error());
    }
    return std::make_shared<const resource_flow_test::script_params>(std::move(decoded));
  }

  /** @brief Number of execute() calls. */
  mutable std::atomic<int> execute_calls{ 0 };
  /** @brief Number of load_params() calls. */
  mutable std::atomic<int> load_params_calls{ 0 };
};

/**
 * @brief Pack producer that consumes a script input and decoded params.
 *
 * With @c block set, the producer reports @c started and waits for
 * @c release, which lets the test exercise the coordinator's deferred acquire
 * path while an update is still in flight.
 */
class binary_pack_producer final : public producer_base {
public:
  [[nodiscard]] bool
  validate(std::uint32_t version, const params_type& params, std::span<input_declaration_type> inputs) const override {
    const auto* decoded = params.as<resource_flow_test::binary_params>();
    if (version != 1 || decoded == nullptr || decoded->factor <= 0 || inputs.size() != 1) {
      return false;
    }
    return std::get<0>(inputs[0]) == "source" && std::get<1>(inputs[0]) == kind::script;
  }

  [[nodiscard]] task_type
  execute(std::uint32_t, const params_type& params, std::span<input_data_type> inputs) const override {
    execute_calls.fetch_add(1);
    const auto* decoded = params.as<resource_flow_test::binary_params>();
    const int factor = decoded == nullptr ? 0 : decoded->factor;
    const std::string tag = decoded == nullptr ? std::string{} : decoded->tag;
    const std::shared_ptr<asset_data> source = inputs.empty() ? nullptr : std::get<1>(inputs[0]);
    {
      std::lock_guard lock(mutex);
      input_names.clear();
      if (!inputs.empty()) {
        input_names.push_back(std::get<0>(inputs[0]));
      }
      last_input = source;
    }

    if (block) {
      started->store(true);
      const auto token = co_await stdexec::get_stop_token();
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!release->load() && !token.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        co_await stdexec::starts_on(stdexec::inline_scheduler{}, stdexec::just());
      }
    }

    const auto* source_payload = source == nullptr ? nullptr : source->cast<kind::script>();
    const std::size_t source_size = source_payload == nullptr ? 0 : source_payload->text.size();
    const std::string source_tag = source_payload == nullptr ? std::string{} : source_payload->tag;
    co_return make_asset_data<kind::binary>(create_kind::recipe,
                                            resource_flow_test::binary_payload{
                                                .byte_count = source_size * static_cast<std::size_t>(factor),
                                                .tag = tag + "-" + source_tag,
                                            });
  }

  [[nodiscard]] std::expected<std::shared_ptr<const void>, std::error_code>
  load_params(std::uint32_t, const params_type& params) const override {
    load_params_calls.fetch_add(1);
    resource_flow_test::binary_params decoded{};
    auto result = params_decoder<resource_flow_test::binary_params>{}.decode(params, decoded);
    if (!result) {
      return std::unexpected(result.error());
    }
    if (decoded.factor <= 0) {
      return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    return std::make_shared<const resource_flow_test::binary_params>(std::move(decoded));
  }

  /** @brief Whether execute() blocks until release is set. */
  bool block = false;
  /** @brief Set once execute() reaches the blocking section. */
  std::shared_ptr<std::atomic<bool>> started = std::make_shared<std::atomic<bool>>(false);
  /** @brief Set by the test to release a blocked execute(). */
  std::shared_ptr<std::atomic<bool>> release = std::make_shared<std::atomic<bool>>(false);
  /** @brief Number of execute() calls. */
  mutable std::atomic<int> execute_calls{ 0 };
  /** @brief Number of load_params() calls. */
  mutable std::atomic<int> load_params_calls{ 0 };
  /** @brief Guards the recorded input fields. */
  mutable std::mutex mutex;
  /** @brief Input names recorded by the most recent execute(). */
  mutable std::vector<std::string> input_names;
  /** @brief Input value recorded by the most recent execute(). */
  mutable std::shared_ptr<asset_data> last_input;
};

/** @brief Build the standard two-recipe wire configuration. */
[[nodiscard]] std::string make_flow_config(std::string_view pack_params = R"({"factor":3,"tag":"out"})") {
  std::string json = R"({"schema":1,"recipes":[{"uri":")";
  json += script_uri_text;
  json +=
      R"(","role":"intermediate","producer":{"id":"script.source","version":1,"params":{"length":4,"tag":"src"}}},{"uri":")";
  json += pack_uri_text;
  json += R"(","role":"terminal","dependencies":{"source":{"uri":")";
  json += script_uri_text;
  json += R"("}},"producer":{"id":"binary.pack","version":1,"params":)";
  json += pack_params;
  json += "}}]}";
  return json;
}

/** @brief Parse a flow configuration and fail the test on diagnostics. */
[[nodiscard]] std::vector<recipe> load_flow_config(std::string_view json) {
  auto parsed = parse_recipe_json(json, "flow");
  REQUIRE(parsed.has_value());
  return std::move(*parsed);
}

/** @brief Producers used by the flow tests and pointers to their test state. */
struct flow_producers {
  manager::producer_map_type map;
  script_source_producer* script = nullptr;
  binary_pack_producer* pack = nullptr;
};

/** @brief Build the producer map for one flow test. */
[[nodiscard]] flow_producers make_flow_producers(bool block_pack = false) {
  flow_producers result;
  auto script = std::make_unique<script_source_producer>();
  result.script = script.get();
  result.map.emplace("script.source", std::move(script));

  auto pack = std::make_unique<binary_pack_producer>();
  pack->block = block_pack;
  result.pack = pack.get();
  result.map.emplace("binary.pack", std::move(pack));
  return result;
}

/** @brief Initialize the process-wide scheduler, ignoring a previous init. */
void ensure_default_scheduler() {
  const auto error = default_scheduler().init(scheduler_init_options{ .thread_count = 2 });
  if (error && error != cyberverse::runtime::execution::make_error_code(scheduler_errc::already_initialized)) {
    throw std::system_error(error);
  }
}

/** @brief Wait until @p flag becomes true or the deadline expires. */
[[nodiscard]] bool wait_for_flag(const std::shared_ptr<std::atomic<bool>>& flag,
                                 std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!flag->load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return flag->load();
}

/** @brief Whether @p handle has reached a terminal status. */
template <class Handle>
[[nodiscard]] bool observed_terminal(const Handle& handle) {
  const auto status = handle.status();
  return status != handle_status::running && status != handle_status::unattached;
}

} // namespace

TEST_CASE("config upsert publishes values and acquire reuses them", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  REQUIRE(owner.recipe_revision() == initial_revision);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(owner.asset_generation() == initial_generation + 1);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  REQUIRE(producers.script->load_params_calls.load() == 1);
  REQUIRE(producers.pack->load_params_calls.load() == 1);
  REQUIRE(producers.script->execute_calls.load() == 1);
  REQUIRE(producers.pack->execute_calls.load() == 1);

  const std::shared_ptr<asset_data> script = owner.get(uris.script);
  const std::shared_ptr<asset_data> packed = owner.get(uris.pack);
  REQUIRE(script != nullptr);
  REQUIRE(packed != nullptr);
  const auto* script_value = script->cast<kind::script>();
  const auto* packed_value = packed->cast<kind::binary>();
  REQUIRE(script_value != nullptr);
  REQUIRE(packed_value != nullptr);
  REQUIRE(script_value->text.size() == 4);
  REQUIRE(script_value->tag == "src");
  REQUIRE(packed_value->byte_count == 12);
  REQUIRE(packed_value->tag == "out-src");

  {
    std::lock_guard lock(producers.pack->mutex);
    REQUIRE(producers.pack->input_names == std::vector<std::string>{ "source" });
    REQUIRE(producers.pack->last_input == script);
  }

  // Acquiring a published target is an attached no-op: the producer does not
  // run again and the published generation/value stay unchanged.
  const auto published_generation = owner.asset_generation();
  auto [lease, load] = owner.acquire(uris.pack);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  REQUIRE(producers.pack->execute_calls.load() == 1);
  REQUIRE(owner.asset_generation() == published_generation);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  REQUIRE(owner.get(uris.pack) == packed);

  // The intermediate source is also already published; acquiring it is a no-op.
  auto [script_lease, script_load] = owner.acquire(uris.script);
  REQUIRE(script_lease.is_attached());
  REQUIRE(script_load.is_attached());
  REQUIRE(script_load.wait());
  REQUIRE(script_load.value().has_value());
  REQUIRE(producers.script->execute_calls.load() == 1);
}

TEST_CASE("acquire before the config upsert fails, then succeeds after", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  REQUIRE(owner.recipe_revision() == initial_revision);

  // No provider is in flight, so acquire cannot wait for a future definition:
  // it completes with an unknown target and keeps the demand lease.
  auto [lease, first] = owner.acquire(uris.pack);
  REQUIRE(lease.is_attached());
  REQUIRE(first.is_attached());
  REQUIRE(first.wait());
  REQUIRE_FALSE(first.value().has_value());
  REQUIRE(first.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));
  REQUIRE(owner.get(uris.pack) == nullptr);
  REQUIRE(owner.asset_generation() == initial_generation);
  REQUIRE(owner.recipe_revision() == initial_revision);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  const auto published_generation = owner.asset_generation();
  REQUIRE(published_generation == initial_generation + 1);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);

  // The second acquire sees the published value and completes immediately.
  auto [again, second] = owner.acquire(uris.pack);
  REQUIRE(again.is_attached());
  REQUIRE(second.is_attached());
  REQUIRE(second.wait());
  REQUIRE(second.value().has_value());
  REQUIRE(producers.pack->execute_calls.load() == 1);
  REQUIRE(owner.asset_generation() == published_generation);
  REQUIRE(owner.get(uris.pack) != nullptr);
  REQUIRE(owner.get(uris.pack)->cast<kind::binary>()->byte_count == 12);
}

TEST_CASE("acquire defers behind an in-flight config upsert", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers(true);
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  REQUIRE(owner.recipe_revision() == initial_revision);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(wait_for_flag(producers.pack->started));

  // The update is active and has not published yet; the acquire target is an
  // active provider definition, so the acquire request is deferred.
  auto [lease, load] = owner.acquire(uris.pack);
  REQUIRE(lease.is_attached());
  REQUIRE(load.is_attached());
  REQUIRE_FALSE(observed_terminal(load));

  producers.pack->release->store(true);
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  REQUIRE(producers.pack->execute_calls.load() == 1);
  REQUIRE(owner.get(uris.pack) != nullptr);
  REQUIRE(owner.asset_generation() == initial_generation + 1);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
}

TEST_CASE("asset_set follows a config load", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  asset_set set{ owner };

  // Acquire before the config exists: the load fails, but the set tracks the
  // URI as demanded and missing.
  auto initial = set.acquire(uris.pack);
  REQUIRE(initial.is_attached());
  REQUIRE(initial.wait());
  REQUIRE_FALSE(initial.value().has_value());
  const asset_set::update_result before = set.update();
  REQUIRE(before.loaded_count == 0);
  REQUIRE(before.missing_count == 1);
  REQUIRE(set.get(uris.pack) == nullptr);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());

  // The update commit advanced both the graph revision and the published-table
  // generation. compute_updates must still detect the new value by pointer
  // identity; revision is not an asset-data identity.
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  const asset_set::update_result after = set.update();
  REQUIRE(after.updated);
  REQUIRE(after.loaded_count == 1);
  REQUIRE(after.missing_count == 0);
  REQUIRE(after.generation == owner.asset_generation());
  REQUIRE(after.generation == initial_generation + 1);
  REQUIRE(set.get(uris.pack) != nullptr);
  REQUIRE(set.get(uris.pack)->cast<kind::binary>()->byte_count == 12);

  // Holding the just-published pointer is unchanged even though the revision
  // advanced: asset updates are detected by shared_ptr identity.
  const std::vector<std::pair<uri, std::shared_ptr<asset_data>>> held{
    { uris.pack, set.get(uris.pack) },
  };
  const manager::updates_diff unchanged = owner.compute_updates(held);
  REQUIRE(unchanged.updated.empty());
  REQUIRE(unchanged.generation == after.generation);

  const asset_set::snapshot pinned = set.pin();
  REQUIRE(pinned.get(uris.pack) != nullptr);
  REQUIRE(pinned.get(uris.pack)->cast<kind::binary>()->tag == "out-src");
  REQUIRE(pinned.generation() == after.generation);

  // Acquiring the now-published URI through the set is a no-op and the tracked
  // value survives. asset_set owns the lease; only the load handle is returned.
  auto load = set.acquire(uris.pack);
  REQUIRE(load.is_attached());
  REQUIRE(load.wait());
  REQUIRE(load.value().has_value());
  const asset_set::update_result repeat = set.update();
  REQUIRE_FALSE(repeat.updated);
  REQUIRE(repeat.generation == after.generation);
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  REQUIRE(set.get(uris.pack) != nullptr);
  REQUIRE(producers.pack->execute_calls.load() == 1);
}

TEST_CASE("config producer param errors are reported before queueing", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();

  // The pack params fail to decode while make_recipe_definition() binds them;
  // no request is queued and nothing is published.
  auto bad_descriptions = load_flow_config(make_flow_config(R"({"factor":"bad","tag":"out"})"));
  auto failed = owner.spawn_upsert_recipe(std::span<const recipe>{ bad_descriptions });
  REQUIRE(failed.is_attached());
  REQUIRE(failed.wait());
  REQUIRE_FALSE(failed.value().has_value());
  REQUIRE(failed.value().error() == make_error_code(cyberverse::resource::desc::format_errc::type_mismatch));
  REQUIRE(owner.asset_generation() == initial_generation);
  REQUIRE(owner.asset_count() == 0);
  REQUIRE(producers.pack->execute_calls.load() == 0);
  REQUIRE(producers.pack->load_params_calls.load() == 1);

  auto good_descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ good_descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(owner.get(uris.pack) != nullptr);
  REQUIRE(owner.get(uris.pack)->cast<kind::binary>()->byte_count == 12);
  REQUIRE(producers.pack->execute_calls.load() == 1);
}
