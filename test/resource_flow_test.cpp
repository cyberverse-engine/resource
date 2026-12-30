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

// Two kinds and payload types that the component tests do not use, so this
// translation unit owns their concrete test data without colliding with another
// test TU.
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

namespace {

using cyberverse::resource::anchor_handle;
using cyberverse::resource::anchor_set;
using cyberverse::resource::anchor_state;
using cyberverse::resource::anchor_statistics;
using cyberverse::resource::initial_revision;
using cyberverse::resource::kind;
using cyberverse::resource::manager;
using cyberverse::resource::must_make_uri;
using cyberverse::resource::prefetch_set;
using cyberverse::resource::producer_base;
using cyberverse::resource::snapshot;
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
    co_return cyberverse::resource::make_shared_owner(
        std::make_shared<resource_flow_test::script_payload>(resource_flow_test::script_payload{
            .text = std::string(static_cast<std::size_t>(length), 's'),
            .tag = std::move(tag),
        }));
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
    const std::shared_ptr<const cyberverse::resource::shared_owner> source = inputs.empty() ? nullptr : inputs[0].value;
    {
      std::lock_guard lock(mutex);
      input_names.clear();
      if (!inputs.empty()) {
        input_names.push_back(inputs[0].name);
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

    const auto* source_payload = source == nullptr ? nullptr : source->cast<resource_flow_test::script_payload>();
    const std::size_t source_size = source_payload == nullptr ? 0 : source_payload->text.size();
    const std::string source_tag = source_payload == nullptr ? std::string{} : source_payload->tag;
    co_return cyberverse::resource::make_shared_owner(
        std::make_shared<resource_flow_test::binary_payload>(resource_flow_test::binary_payload{
            .byte_count = source_size * static_cast<std::size_t>(factor),
            .tag = tag + "-" + source_tag,
        }));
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
  mutable std::shared_ptr<const cyberverse::resource::shared_owner> last_input;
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

/** @brief Wait until a load request reaches a terminal runtime status. */
template <class Handle>
[[nodiscard]] bool wait_for_completion(const Handle& loading,
                                       std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (loading.status() == handle_status::running && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return loading.status() != handle_status::unattached && loading.status() != handle_status::running;
}

/** @brief Whether @p handle has reached a terminal status. */
template <class Handle>
[[nodiscard]] bool observed_terminal(const Handle& handle) {
  const auto status = handle.status();
  return status != handle_status::running && status != handle_status::unattached;
}

} // namespace

TEST_CASE("config upsert publishes typed values and anchors resolve them", "[resource][flow]") {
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
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  REQUIRE(producers.script->load_params_calls.load() == 1);
  REQUIRE(producers.pack->load_params_calls.load() == 1);
  REQUIRE(producers.script->execute_calls.load() == 1);
  REQUIRE(producers.pack->execute_calls.load() == 1);

  const auto typed_packed = owner.get<resource_flow_test::binary_payload>(uris.pack);
  REQUIRE(typed_packed);
  CHECK(typed_packed->byte_count == 12);
  CHECK(typed_packed->tag == "out-src");
  CHECK_FALSE(owner.get<resource_flow_test::script_payload>(uris.pack));
  CHECK_FALSE(owner.get<resource_flow_test::binary_payload>(uris.script));
  CHECK_FALSE(
      owner.get<resource_flow_test::binary_payload>(must_make_uri("@binary/cyberverse-engine/typed_read_missing")));
  CHECK(owner.use_count(uris.pack) == 0);

  {
    std::lock_guard lock(producers.pack->mutex);
    REQUIRE(producers.pack->input_names == std::vector<std::string>{ "source" });
    REQUIRE(producers.pack->last_input != nullptr);
  }

  anchor_set set{ owner };
  {
    const anchor_handle requested = owner.make_anchor(uris.pack);
    const std::array<anchor_handle, 1> members{ requested };
    set.replace(members);
    CHECK(owner.use_count(uris.pack) == 3);

    const anchor_statistics statistics = set.stats();
    CHECK(statistics.total == 1);
    CHECK(statistics.ready == 1);
    CHECK(statistics.missing == 0);

    const auto loaded = owner.spawn_load(uris.pack);
    REQUIRE(loaded.wait());
    REQUIRE(loaded.value().has_value());
    CHECK(producers.pack->execute_calls.load() == 1);

    const std::shared_ptr<const snapshot> pinned = set.pin();
    REQUIRE(pinned->contains(requested));
    const auto typed_pin = pinned->resolve<resource_flow_test::binary_payload>(requested);
    REQUIRE(typed_pin);
    CHECK(typed_pin.owner() == typed_packed.owner());
  }

  set.replace({});
  owner.reap_pending();
  CHECK(owner.use_count(uris.pack) == 0);

  // Intermediate recipes are never published, but a stable anchor can still be
  // bound before the URI becomes a terminal resource.
  const auto intermediate = owner.make_anchor(uris.script);
  CHECK(owner.query(intermediate).state == anchor_state::unbound);
  CHECK_FALSE(owner.get<resource_flow_test::script_payload>(uris.script));
}

TEST_CASE("anchors bound before the config upsert see the later published version", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  REQUIRE(owner.recipe_revision() == initial_revision);

  REQUIRE_THROWS_AS(owner.make_anchor(uri{}), std::invalid_argument);

  auto prebound = owner.make_anchor(uris.pack);
  CHECK(owner.query(prebound).state == anchor_state::unbound);
  REQUIRE_FALSE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  REQUIRE(owner.recipe_revision() == initial_revision);

  std::array<anchor_handle, 1> members{ prebound };
  const anchor_statistics statistics = owner.stats(members);
  CHECK(statistics.total == 1);
  CHECK(statistics.ready == 0);
  CHECK(statistics.missing == 1);
  CHECK(producers.pack->execute_calls.load() == 0);

  auto failed = owner.spawn_load(uris.pack);
  REQUIRE(failed.is_attached());
  REQUIRE(failed.wait());
  REQUIRE_FALSE(failed.value().has_value());
  CHECK(failed.value().error() == std::make_error_code(std::errc::no_such_file_or_directory));
  const anchor_statistics failed_statistics = owner.stats(members);
  CHECK(failed_statistics.total == 1);
  CHECK(failed_statistics.ready == 0);
  CHECK(failed_statistics.missing == 1);
  CHECK(owner.query(prebound).state == anchor_state::unbound);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  REQUIRE(owner.recipe_revision() == initial_revision + 1);

  CHECK(owner.query(prebound).state == anchor_state::ready);
  const anchor_statistics ready_statistics = owner.stats(members);
  CHECK(ready_statistics.total == 1);
  CHECK(ready_statistics.ready == 1);
  CHECK(ready_statistics.missing == 0);
  const std::shared_ptr<const snapshot> pinned = owner.pin(members);
  const auto packed = pinned->resolve<resource_flow_test::binary_payload>(prebound);
  REQUIRE(packed);
  CHECK(packed->byte_count == 12);
  CHECK(producers.pack->execute_calls.load() == 1);

  // Binding is demand-only; the explicit single-URI spawn_load entry starts a
  // fresh request when the previously published version was released.
  members[0] = anchor_handle{};
  prebound = anchor_handle{};
  owner.reap_pending();
  REQUIRE_FALSE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  auto rebound = owner.make_anchor(uris.pack);
  CHECK(owner.query(rebound).state == anchor_state::unbound);
  auto single_load = owner.spawn_load(uris.pack);
  REQUIRE(single_load.is_attached());
  REQUIRE(single_load.wait());
  REQUIRE(single_load.value().has_value());
  REQUIRE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  CHECK(producers.pack->execute_calls.load() == 2);
}

TEST_CASE("anchor_set statistics are independent of explicit load completion", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());

  // Drop the only published version so the next anchor request has real load
  // work. The terminal graph node and stable URI slot remain.
  {
    auto requested = owner.make_anchor(uris.pack);
  }
  owner.reap_pending();
  CHECK_FALSE(owner.get<resource_flow_test::binary_payload>(uris.pack));

  producers.pack->block = true;
  producers.pack->started->store(false);
  producers.pack->release->store(false);

  auto requested = owner.make_anchor(uris.pack);
  anchor_set set{ owner };
  const std::array<anchor_handle, 1> members{ requested };
  set.replace(members);
  const anchor_statistics before = set.stats();
  CHECK(before.total == 1);
  CHECK(before.ready == 0);
  CHECK(before.missing == 1);
  const auto loading = owner.spawn_load(uris.pack);
  REQUIRE(wait_for_flag(producers.pack->started));
  CHECK(loading.status() == handle_status::running);
  CHECK(set.stats().missing == 1);

  producers.pack->release->store(true);
  REQUIRE(wait_for_completion(loading));
  REQUIRE(loading.status() == handle_status::success);
  REQUIRE(loading.value().has_value());
  const anchor_statistics after = set.stats();
  CHECK(after.total == 1);
  CHECK(after.ready == 1);
  CHECK(after.missing == 0);
  REQUIRE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  CHECK(producers.pack->execute_calls.load() == 2);

  const auto again = owner.spawn_load(uris.pack);
  REQUIRE(again.wait());
  REQUIRE(again.value().has_value());
  CHECK(producers.pack->execute_calls.load() == 2);
}

TEST_CASE("prefetch_set statistics are independent of explicit load completion", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();
  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());

  // Publish once, then release the version; insert only registers demand and
  // spawn_load() starts the explicit request.
  {
    auto requested = owner.make_anchor(uris.pack);
  }
  owner.reap_pending();
  REQUIRE_FALSE(owner.get<resource_flow_test::binary_payload>(uris.pack));

  producers.pack->block = true;
  producers.pack->started->store(false);
  producers.pack->release->store(false);

  prefetch_set prefetches{ owner };
  REQUIRE(prefetches.insert(uris.pack).has_value());
  const anchor_statistics before = prefetches.stats();
  CHECK(before.total == 1);
  CHECK(before.missing == 1);
  const auto loading = owner.spawn_load(uris.pack);
  REQUIRE(wait_for_flag(producers.pack->started));
  CHECK(loading.status() == handle_status::running);
  CHECK(prefetches.stats().missing == 1);
  CHECK(owner.use_count(uris.pack) == 1);

  producers.pack->release->store(true);
  REQUIRE(wait_for_completion(loading));
  REQUIRE(loading.status() == handle_status::success);
  REQUIRE(loading.value().has_value());
  const anchor_statistics after = prefetches.stats();
  CHECK(after.total == 1);
  CHECK(after.ready == 1);
  CHECK(after.missing == 0);
  REQUIRE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  CHECK(producers.pack->execute_calls.load() == 2);

  CHECK(prefetches.erase(uris.pack));
  owner.reap_pending();
  CHECK(owner.use_count(uris.pack) == 0);
}

TEST_CASE("anchor_set follows a config load", "[resource][flow]") {
  ensure_default_scheduler();

  flow_producers producers = make_flow_producers();
  manager owner{ std::move(producers.map) };
  const flow_uris uris = make_flow_uris();

  // A stable anchor can be bound before the config exists. It becomes ready
  // when the later terminal commit publishes into its existing URI slot.
  const auto prebound = owner.make_anchor(uris.pack);
  CHECK(owner.query(prebound).state == anchor_state::unbound);

  auto descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ descriptions });
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());

  // The update commit advanced the graph revision and published the terminal
  // version into the prebound anchor's slot.
  REQUIRE(owner.recipe_revision() == initial_revision + 1);
  const anchor_handle anchor = prebound;
  CHECK(owner.query(anchor).state == anchor_state::ready);
  anchor_set set{ owner };
  set.replace(std::span<const anchor_handle>{ &anchor, 1 });
  REQUIRE(set.size() == 1);
  REQUIRE(set.contains(anchor));

  const std::shared_ptr<const snapshot> pinned = set.pin();
  REQUIRE(pinned->contains(anchor));
  REQUIRE(pinned->size() == 1);
  const auto typed_pack = pinned->resolve<resource_flow_test::binary_payload>(anchor);
  REQUIRE(typed_pack);
  REQUIRE(typed_pack->byte_count == 12);
  REQUIRE(typed_pack->tag == "out-src");
  CHECK_FALSE(pinned->resolve<resource_flow_test::script_payload>(anchor));

  const auto current = owner.get<resource_flow_test::binary_payload>(uris.pack);
  REQUIRE(current);
  CHECK(current.owner() == typed_pack.owner());

  // Membership replacement does not rewrite an already-pinned snapshot.
  set.replace(std::span<const anchor_handle>{});
  REQUIRE(set.size() == 0);
  REQUIRE(pinned->contains(anchor));
  REQUIRE(pinned->resolve<resource_flow_test::binary_payload>(anchor)->byte_count == 12);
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
  CHECK_FALSE(owner.get<resource_flow_test::binary_payload>(uris.pack));
  CHECK(owner.use_count(uris.pack) == 0);
  REQUIRE(producers.pack->execute_calls.load() == 0);
  REQUIRE(producers.pack->load_params_calls.load() == 1);

  auto good_descriptions = load_flow_config(make_flow_config());
  auto update = owner.spawn_upsert_recipe(std::span<const recipe>{ good_descriptions });
  REQUIRE(update.is_attached());
  REQUIRE(update.wait());
  REQUIRE(update.value().has_value());
  const auto packed = owner.get<resource_flow_test::binary_payload>(uris.pack);
  REQUIRE(packed);
  REQUIRE(packed->byte_count == 12);
  REQUIRE(producers.pack->execute_calls.load() == 1);
}
