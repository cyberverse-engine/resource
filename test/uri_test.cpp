/**
 * @file uri_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource URI parsing, literal, and concurrency tests
 * @version 0.5
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <expected>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource.hpp"

using namespace cyberverse::resource;
using namespace cyberverse::resource::literals;

namespace {

bool has_error(const std::expected<uri, std::error_code>& result, errc error) {
  return !result.has_value() && result.error() == make_error_code(error);
}

} // namespace

TEST_CASE("make_uri exposes the exact parsed fields", "[resource][uri]") {
  const auto value = must_make_uri("@texture/org/path");

  REQUIRE(value.is_valid());
  REQUIRE(static_cast<bool>(value));
  REQUIRE(value.uno() != no_uno);
  REQUIRE(value.kind() == kind::texture);
  REQUIRE(value.org() == "org");
  REQUIRE(value.path() == "path");
  REQUIRE(value.text() == "@texture/org/path");
  REQUIRE(value.to_string() == "@texture/org/path");
  REQUIRE(value.hash() == static_cast<std::size_t>(value.uno()));
}

TEST_CASE("make_uri returns the same handle for the same exact text", "[resource][uri]") {
  const auto first = must_make_uri("@mesh/org/uri-duplicate");
  const auto second = must_make_uri("@mesh/org/uri-duplicate");
  const auto other = must_make_uri("@mesh/org/uri-distinct");

  REQUIRE(first == second);
  REQUIRE(first.uno() == second.uno());
  REQUIRE(first.text() == second.text());
  REQUIRE_FALSE(first == other);
  REQUIRE(first.uno() != other.uno());
}

TEST_CASE("make_uri accepts every valid resource kind exactly", "[resource][uri]") {
  for (kind value : all_kinds) {
    if (!is_valid(value)) {
      continue;
    }

    const std::string text = "@" + std::string{ to_string(value) } + "/cyberverse-engine/catalog";
    const auto result = make_uri(text);
    REQUIRE(result.has_value());
    REQUIRE(result->kind() == value);
    REQUIRE(result->text() == text);
    REQUIRE(result->org() == "cyberverse-engine");
    REQUIRE(result->path() == "catalog");
  }
}

TEST_CASE("make_uri rejects malformed and non-exact URIs", "[resource][uri]") {
  REQUIRE(has_error(make_uri(""), errc::empty));
  REQUIRE(has_error(make_uri("texture/org/path"), errc::missing_prefix));
  REQUIRE(has_error(make_uri(" @texture/org/path"), errc::missing_prefix));
  REQUIRE(has_error(make_uri("@/org/path"), errc::missing_type));
  REQUIRE(has_error(make_uri("@texture"), errc::missing_type));
  REQUIRE(has_error(make_uri("@texture/"), errc::missing_org));
  REQUIRE(has_error(make_uri("@texture//path"), errc::missing_org));
  REQUIRE(has_error(make_uri("@texture/org"), errc::missing_path));
  REQUIRE(has_error(make_uri("@texture/org/"), errc::missing_path));
  REQUIRE(has_error(make_uri("@unknown/org/path"), errc::unknown_type));
  REQUIRE(has_error(make_uri("@undefined/org/path"), errc::unknown_type));
  REQUIRE(has_error(make_uri("@binding/org/path"), errc::unknown_type));
  REQUIRE(has_error(make_uri("@buffer/org/path"), errc::unknown_type));

  // Uppercase kind/org/path and every non [a-z0-9_-] character are invalid.
  REQUIRE(has_error(make_uri("@MESH/org/path"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/Org/path"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/org/Path"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/org!/path"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/org/path.with.dot"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/org/path with space"), errc::invalid_character));
  REQUIRE(has_error(make_uri("@texture/org/path//child"), errc::empty_segment));
  REQUIRE(has_error(make_uri("@texture/org/path/"), errc::empty_segment));
}

TEST_CASE("default uri is invalid", "[resource][uri]") {
  const uri value;

  REQUIRE_FALSE(value.is_valid());
  REQUIRE_FALSE(static_cast<bool>(value));
  REQUIRE(value.uno() == no_uno);
  REQUIRE(value.kind() == kind::undefined);
  REQUIRE(value.org().empty());
  REQUIRE(value.path().empty());
  REQUIRE(value.text().empty());
  REQUIRE(value.to_string().empty());
  REQUIRE(value.hash() == static_cast<std::size_t>(no_uno));
  REQUIRE(value == uri{});
}

TEST_CASE("uri errors carry the resource category and message", "[resource][uri]") {
  const std::error_code code = make_error_code(errc::unknown_type);
  REQUIRE(code.category() == error_category());
  REQUIRE(std::string_view{ code.category().name() } == "cyberverse resource");
  REQUIRE(code.value() == static_cast<int>(errc::unknown_type));
  REQUIRE_FALSE(code.message().empty());
  REQUIRE(to_string(errc::unknown_type) == "unknown_type");
  REQUIRE(to_string(errc::too_many_uris) == "too_many_uris");
}

TEST_CASE("uri works as an unordered_map key", "[resource][uri]") {
  const auto first = must_make_uri("@texture/org/uri-map");
  const auto second = must_make_uri("@texture/org/uri-map");
  const auto other = must_make_uri("@texture/org/uri-map-other");

  std::unordered_map<uri, int> values;
  values[first] = 1;
  values[second] = 2;
  values[other] = 3;

  REQUIRE(values.size() == 2);
  REQUIRE(values[first] == 2);
  REQUIRE(values[other] == 3);
}

TEST_CASE("must_make_uri throws std::system_error on invalid text", "[resource][uri]") {
  try {
    (void)must_make_uri("@unknown/org/path");
    FAIL("must_make_uri should throw for invalid text");
  } catch (const std::system_error& error) {
    REQUIRE(error.code() == make_error_code(errc::unknown_type));
  }
}

TEST_CASE("uri literals are validated and split during compilation", "[resource][uri]") {
  constexpr auto literal = "@texture/org/literal"_uri;
  static_assert(literal.text() == "@texture/org/literal");
  static_assert(literal.kind() == kind::texture);
  static_assert(literal.org() == "org");
  static_assert(literal.path() == "literal");
  static_assert(std::is_same_v<std::remove_cv_t<decltype(literal)>, uri_literal<"@texture/org/literal">>);

  const auto registered = make_uri(literal);
  REQUIRE(registered == must_make_uri(literal.text()));
  REQUIRE(registered.text() == "@texture/org/literal");

  const auto direct = make_uri(uri_literal<"@mesh/org/direct">{});
  REQUIRE(direct.kind() == kind::mesh);
  REQUIRE(direct.text() == "@mesh/org/direct");
}

TEST_CASE("make_uri supports concurrent registration", "[resource][uri][thread]") {
  constexpr int thread_count = 4;
  constexpr int per_thread = 25;

  std::vector<std::vector<uri>> handles(thread_count);
  std::atomic<int> failures{ 0 };
  std::vector<std::thread> threads;
  threads.reserve(thread_count);

  for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
    threads.emplace_back([thread_index, &handles, &failures] {
      for (int index = 0; index < per_thread; ++index) {
        const std::string text = "@mesh/org/threaded-" + std::to_string(index);
        const auto first = make_uri(text);
        const auto second = make_uri(text);
        if (!first.has_value() || !second.has_value() || !(*first == *second)) {
          failures.fetch_add(1);
          continue;
        }
        handles[static_cast<std::size_t>(thread_index)].push_back(*first);
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  REQUIRE(failures.load() == 0);

  std::vector<uri> all;
  all.reserve(static_cast<std::size_t>(thread_count * per_thread));
  for (const auto& per_thread_handles : handles) {
    REQUIRE(per_thread_handles.size() == static_cast<std::size_t>(per_thread));
    all.insert(all.end(), per_thread_handles.begin(), per_thread_handles.end());
  }

  std::unordered_set<uno> unique_unos;
  for (const uri value : all) {
    REQUIRE(value.is_valid());
    unique_unos.insert(value.uno());
  }
  REQUIRE(unique_unos.size() == static_cast<std::size_t>(per_thread));

  for (std::size_t thread_index = 0; thread_index < handles.size(); ++thread_index) {
    for (std::size_t index = 0; index < handles[thread_index].size(); ++index) {
      REQUIRE(handles[thread_index][index] == handles[0][index]);
    }
  }
}

TEST_CASE("make_uri supports concurrent distinct registration across shards", "[resource][uri][thread]") {
  constexpr int thread_count = 8;
  constexpr int per_thread = 256;
  constexpr std::size_t total = static_cast<std::size_t>(thread_count) * per_thread;

  const std::size_t before = uri_registry_size();
  std::vector<std::vector<std::string>> texts(thread_count);
  std::vector<std::vector<uri>> handles(thread_count);
  std::atomic<int> ready{ 0 };
  std::atomic<int> failures{ 0 };
  std::vector<std::thread> threads;
  threads.reserve(thread_count);

  for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
    threads.emplace_back([thread_index, &texts, &handles, &ready, &failures] {
      auto& owned_texts = texts[static_cast<std::size_t>(thread_index)];
      auto& owned_handles = handles[static_cast<std::size_t>(thread_index)];
      owned_texts.reserve(per_thread);
      owned_handles.reserve(per_thread);

      // Start every thread together so registrations actually overlap.
      ready.fetch_add(1);
      while (ready.load() < thread_count) {
      }

      for (int index = 0; index < per_thread; ++index) {
        const std::string text = "@mesh/org/parallel-" + std::to_string(thread_index) + "-" + std::to_string(index);
        const auto first = make_uri(text);
        const auto second = make_uri(text);
        if (!first.has_value() || !second.has_value() || !(*first == *second)) {
          failures.fetch_add(1);
          continue;
        }
        owned_texts.push_back(text);
        owned_handles.push_back(*first);
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  REQUIRE(failures.load() == 0);
  REQUIRE(uri_registry_size() == before + total);

  std::unordered_set<uno> unique_unos;
  unique_unos.reserve(total);
  for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
    const auto& owned_texts = texts[static_cast<std::size_t>(thread_index)];
    const auto& owned_handles = handles[static_cast<std::size_t>(thread_index)];
    REQUIRE(owned_texts.size() == static_cast<std::size_t>(per_thread));
    REQUIRE(owned_handles.size() == static_cast<std::size_t>(per_thread));
    for (std::size_t index = 0; index < owned_handles.size(); ++index) {
      REQUIRE(owned_handles[index].is_valid());
      REQUIRE(owned_handles[index].uno() != no_uno);
      REQUIRE(owned_handles[index].text() == owned_texts[index]);
      unique_unos.insert(owned_handles[index].uno());
      REQUIRE(must_make_uri(owned_texts[index]) == owned_handles[index]);
    }
  }
  REQUIRE(unique_unos.size() == total);
}

TEST_CASE("make_uri supports concurrent lookup and registration", "[resource][uri][thread]") {
  constexpr int reader_threads = 4;
  constexpr int writer_threads = 4;
  constexpr int iterations = 256;
  constexpr std::size_t fixture_count = 256;

  std::vector<std::string> fixture_texts;
  std::vector<uri> fixture_handles;
  fixture_texts.reserve(fixture_count);
  fixture_handles.reserve(fixture_count);
  for (std::size_t index = 0; index < fixture_count; ++index) {
    fixture_texts.push_back("@texture/org/mixed-read-" + std::to_string(index));
    fixture_handles.push_back(must_make_uri(fixture_texts.back()));
  }

  const std::size_t before = uri_registry_size();
  std::atomic<int> ready{ 0 };
  std::atomic<int> failures{ 0 };
  std::vector<std::thread> threads;
  threads.reserve(reader_threads + writer_threads);

  for (int thread_index = 0; thread_index < reader_threads; ++thread_index) {
    threads.emplace_back([thread_index, &fixture_texts, &fixture_handles, &ready, &failures] {
      ready.fetch_add(1);
      while (ready.load() < reader_threads + writer_threads) {
      }

      for (int index = 0; index < iterations; ++index) {
        const std::size_t fixture_index = static_cast<std::size_t>((thread_index * iterations + index)) % fixture_count;
        const auto found = make_uri(fixture_texts[fixture_index]);
        if (!found.has_value() || !(*found == fixture_handles[fixture_index])) {
          failures.fetch_add(1);
        }
      }
    });
  }

  for (int thread_index = 0; thread_index < writer_threads; ++thread_index) {
    threads.emplace_back([thread_index, &ready, &failures] {
      ready.fetch_add(1);
      while (ready.load() < reader_threads + writer_threads) {
      }

      for (int index = 0; index < iterations; ++index) {
        const std::string text =
            "@texture/org/mixed-write-" + std::to_string(thread_index) + "-" + std::to_string(index);
        const auto result = make_uri(text);
        if (!result.has_value() || !result->is_valid()) {
          failures.fetch_add(1);
        }
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  REQUIRE(failures.load() == 0);
  REQUIRE(uri_registry_size() == before + static_cast<std::size_t>(writer_threads) * iterations);
}

TEST_CASE("uri_registry_size tracks new interned entries", "[resource][uri]") {
  const std::size_t before = uri_registry_size();

  (void)must_make_uri("@mesh/org/registry-size-probe");
  REQUIRE(uri_registry_size() == before + 1);

  (void)must_make_uri("@mesh/org/registry-size-probe");
  REQUIRE(uri_registry_size() == before + 1);

  (void)must_make_uri("@mesh/org/registry-size-probe-other");
  REQUIRE(uri_registry_size() == before + 2);
}

TEST_CASE("uri writes its exact text to an ostream", "[resource][uri]") {
  const auto value = must_make_uri("@texture/org/stream-value");

  std::ostringstream stream;
  stream << value;
  REQUIRE(stream.str() == "@texture/org/stream-value");

  std::ostringstream invalid;
  invalid << uri{};
  REQUIRE(invalid.str().empty());
}
