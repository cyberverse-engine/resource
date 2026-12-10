/**
 * @file format_decoder_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Unit tests for the Boost.Describe-based typed description decoder
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/describe.hpp>

#include "cyberverse/resource/desc/format_decoder.hpp"

namespace decoder_test {

/** @brief Test-only enum used to verify described enumerator decoding. */
enum class mode : std::uint8_t { fast = 0, safe = 1 };

/** @brief Nested described aggregate. */
struct nested {
  int x = 0;
};

/** @brief Broad aggregate covering scalars, containers, optionals, and enums. */
struct params {
  int count = 0;
  std::string label;
  nested child;
  std::vector<int> values;
  std::map<std::string, int> table;
  std::optional<nested> maybe;
  mode selected = mode::fast;
};

/** @brief Small integral used for range checking. */
struct small_params {
  std::uint8_t value = 0;
};

/** @brief Special type with a library-style custom decoder. */
struct celsius {
  double value = 0;
};

/** @brief In-memory test value tree. */
struct test_value {
  enum class kind : std::uint8_t { null, boolean, integer, number, string, array, object };

  kind type = kind::null;
  bool boolean = false;
  std::int64_t integer = 0;
  double number = 0;
  std::string string;
  std::vector<test_value> array;
  std::vector<std::pair<std::string, test_value>> object;
};

[[nodiscard]] inline test_value make_null() { return {}; }

[[nodiscard]] inline test_value make_bool(bool value) {
  test_value result;
  result.type = test_value::kind::boolean;
  result.boolean = value;
  return result;
}

[[nodiscard]] inline test_value make_int(std::int64_t value) {
  test_value result;
  result.type = test_value::kind::integer;
  result.integer = value;
  return result;
}

[[nodiscard]] inline test_value make_number(double value) {
  test_value result;
  result.type = test_value::kind::number;
  result.number = value;
  return result;
}

[[nodiscard]] inline test_value make_string(std::string value) {
  test_value result;
  result.type = test_value::kind::string;
  result.string = std::move(value);
  return result;
}

[[nodiscard]] inline test_value make_array(std::vector<test_value> value) {
  test_value result;
  result.type = test_value::kind::array;
  result.array = std::move(value);
  return result;
}

[[nodiscard]] inline test_value make_object(std::vector<std::pair<std::string, test_value>> members) {
  test_value result;
  result.type = test_value::kind::object;
  result.object = std::move(members);
  return result;
}

/**
 * @brief Minimal reader implementing the decoder's reader interface.
 *
 * It owns no document; the test value tree outlives every reader. It lets the
 * decoder tests exercise the generic traversal without Boost.JSON.
 */
class test_reader {
public:
  explicit test_reader(const test_value& value) : value_(&value) {}

  [[nodiscard]] bool valid() const noexcept { return value_ != nullptr; }
  [[nodiscard]] std::error_code error() const noexcept { return {}; }
  [[nodiscard]] bool is_null() const noexcept { return value_ != nullptr && value_->type == test_value::kind::null; }

  [[nodiscard]] std::optional<test_reader> member(std::string_view key) const {
    if (value_ == nullptr || value_->type != test_value::kind::object) {
      return std::nullopt;
    }
    for (const auto& [name, child] : value_->object) {
      if (name == key) {
        return test_reader{ child };
      }
    }
    return std::nullopt;
  }

  template <class F>
  [[nodiscard]] std::expected<void, std::error_code> for_each_member(F&& f) const {
    if (value_ == nullptr) {
      return std::unexpected(
          cyberverse::resource::desc::make_error_code(cyberverse::resource::desc::format_errc::syntax_error));
    }
    if (value_->type != test_value::kind::object) {
      return std::unexpected(
          cyberverse::resource::desc::make_error_code(cyberverse::resource::desc::format_errc::type_mismatch));
    }
    for (const auto& [name, child] : value_->object) {
      const test_reader reader{ child };
      auto result = f(std::string_view{ name }, reader);
      if (!result) {
        return result;
      }
    }
    return {};
  }

  template <class F>
  [[nodiscard]] std::expected<void, std::error_code> for_each_element(F&& f) const {
    if (value_ == nullptr) {
      return std::unexpected(
          cyberverse::resource::desc::make_error_code(cyberverse::resource::desc::format_errc::syntax_error));
    }
    if (value_->type != test_value::kind::array) {
      return std::unexpected(
          cyberverse::resource::desc::make_error_code(cyberverse::resource::desc::format_errc::type_mismatch));
    }
    for (const auto& child : value_->array) {
      const test_reader reader{ child };
      auto result = f(reader);
      if (!result) {
        return result;
      }
    }
    return {};
  }

  [[nodiscard]] std::expected<bool, std::error_code> as_bool() const {
    if (value_ == nullptr) {
      return fail(cyberverse::resource::desc::format_errc::syntax_error);
    }
    if (value_->type != test_value::kind::boolean) {
      return fail(cyberverse::resource::desc::format_errc::type_mismatch);
    }
    return value_->boolean;
  }

  [[nodiscard]] std::expected<std::int64_t, std::error_code> as_int64() const {
    if (value_ == nullptr) {
      return fail(cyberverse::resource::desc::format_errc::syntax_error);
    }
    if (value_->type != test_value::kind::integer) {
      return fail(cyberverse::resource::desc::format_errc::type_mismatch);
    }
    return value_->integer;
  }

  [[nodiscard]] std::expected<std::uint64_t, std::error_code> as_uint64() const {
    if (value_ == nullptr) {
      return fail(cyberverse::resource::desc::format_errc::syntax_error);
    }
    if (value_->type != test_value::kind::integer) {
      return fail(cyberverse::resource::desc::format_errc::type_mismatch);
    }
    if (value_->integer < 0) {
      return fail(cyberverse::resource::desc::format_errc::out_of_range);
    }
    return static_cast<std::uint64_t>(value_->integer);
  }

  [[nodiscard]] std::expected<double, std::error_code> as_double() const {
    if (value_ == nullptr) {
      return fail(cyberverse::resource::desc::format_errc::syntax_error);
    }
    if (value_->type == test_value::kind::number) {
      return value_->number;
    }
    if (value_->type == test_value::kind::integer) {
      return static_cast<double>(value_->integer);
    }
    return fail(cyberverse::resource::desc::format_errc::type_mismatch);
  }

  [[nodiscard]] std::expected<std::string_view, std::error_code> as_string() const {
    if (value_ == nullptr) {
      return fail(cyberverse::resource::desc::format_errc::syntax_error);
    }
    if (value_->type != test_value::kind::string) {
      return fail(cyberverse::resource::desc::format_errc::type_mismatch);
    }
    return std::string_view{ value_->string };
  }

private:
  [[nodiscard]] static std::unexpected<std::error_code> fail(cyberverse::resource::desc::format_errc code) {
    return std::unexpected(cyberverse::resource::desc::make_error_code(code));
  }

  const test_value* value_ = nullptr;
};

BOOST_DESCRIBE_ENUM(mode, fast, safe)
BOOST_DESCRIBE_STRUCT(nested, (), (x))
BOOST_DESCRIBE_STRUCT(params, (), (count, label, child, values, table, maybe, selected))
BOOST_DESCRIBE_STRUCT(small_params, (), (value))

} // namespace decoder_test

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Custom decoder proving that a special type only supplies value mapping.
 */
template <>
class params_decoder<decoder_test::celsius>
    : public params_decoder_base<decoder_test::celsius, params_decoder<decoder_test::celsius>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader,
                                                                  decoder_test::celsius& value) const {
    auto parsed = reader.as_double();
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    value.value = *parsed;
    return {};
  }
};

} // namespace desc
} // namespace resource
} // namespace cyberverse

namespace {

using cyberverse::resource::desc::format_errc;
using cyberverse::resource::desc::make_error_code;
using cyberverse::resource::desc::params_decoder;
using cyberverse::resource::desc::producer_params;
using cyberverse::resource::desc::recipe_format;

[[nodiscard]] decoder_test::test_value valid_params_value() {
  return decoder_test::make_object({
      { "count", decoder_test::make_int(7) },
      { "label", decoder_test::make_string("abc") },
      { "child", decoder_test::make_object({ { "x", decoder_test::make_int(3) } }) },
      { "values", decoder_test::make_array({ decoder_test::make_int(1), decoder_test::make_int(2) }) },
      { "table", decoder_test::make_object({ { "a", decoder_test::make_int(4) } }) },
      { "maybe", decoder_test::make_object({ { "x", decoder_test::make_int(5) } }) },
      { "selected", decoder_test::make_string("safe") },
  });
}

TEST_CASE("desc format decoder maps described aggregates", "[resource][format][decoder]") {
  const decoder_test::test_value root = valid_params_value();
  const decoder_test::test_reader reader{ root };

  decoder_test::params value{};
  const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
  REQUIRE(result.has_value());
  REQUIRE(value.count == 7);
  REQUIRE(value.label == "abc");
  REQUIRE(value.child.x == 3);
  REQUIRE(value.values == std::vector<int>{ 1, 2 });
  REQUIRE(value.table.at("a") == 4);
  REQUIRE(value.maybe.has_value());
  REQUIRE(value.maybe->x == 5);
  REQUIRE(value.selected == decoder_test::mode::safe);
}

TEST_CASE("desc format decoder keeps defaults for missing fields", "[resource][format][decoder]") {
  const decoder_test::test_value root = decoder_test::make_object({ { "count", decoder_test::make_int(1) } });
  const decoder_test::test_reader reader{ root };

  decoder_test::params value{};
  const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
  REQUIRE(result.has_value());
  REQUIRE(value.count == 1);
  REQUIRE(value.label.empty());
  REQUIRE(value.child.x == 0);
  REQUIRE(value.values.empty());
  REQUIRE(value.table.empty());
  REQUIRE_FALSE(value.maybe.has_value());
  REQUIRE(value.selected == decoder_test::mode::fast);
}

TEST_CASE("desc format decoder rejects unknown fields", "[resource][format][decoder]") {
  const decoder_test::test_value root = decoder_test::make_object({
      { "count", decoder_test::make_int(1) },
      { "extra", decoder_test::make_int(2) },
  });
  const decoder_test::test_reader reader{ root };

  decoder_test::params value{};
  const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
  REQUIRE_FALSE(result.has_value());
  REQUIRE(result.error() == make_error_code(format_errc::unknown_field));
}

TEST_CASE("desc format decoder reports type, range, and enum errors", "[resource][format][decoder]") {
  SECTION("type mismatch") {
    const decoder_test::test_value root =
        decoder_test::make_object({ { "count", decoder_test::make_string("seven") } });
    const decoder_test::test_reader reader{ root };
    decoder_test::params value{};
    const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error() == make_error_code(format_errc::type_mismatch));
  }

  SECTION("integer range") {
    const decoder_test::test_value root = decoder_test::make_object({ { "value", decoder_test::make_int(300) } });
    const decoder_test::test_reader reader{ root };
    decoder_test::small_params value{};
    const auto result = params_decoder<decoder_test::small_params>{}.decode_value(reader, value);
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error() == make_error_code(format_errc::out_of_range));
  }

  SECTION("enum name") {
    const decoder_test::test_value root =
        decoder_test::make_object({ { "selected", decoder_test::make_string("turbo") } });
    const decoder_test::test_reader reader{ root };
    decoder_test::params value{};
    const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error() == make_error_code(format_errc::type_mismatch));
  }

  SECTION("nullable optional") {
    const decoder_test::test_value root = decoder_test::make_object({ { "maybe", decoder_test::make_null() } });
    const decoder_test::test_reader reader{ root };
    decoder_test::params value{ .maybe = decoder_test::nested{ .x = 99 } };
    const auto result = params_decoder<decoder_test::params>{}.decode_value(reader, value);
    REQUIRE(result.has_value());
    REQUIRE_FALSE(value.maybe.has_value());
  }
}

TEST_CASE("desc format decoder supports custom type strategies", "[resource][format][decoder]") {
  const decoder_test::test_value root = decoder_test::make_number(21.5);
  const decoder_test::test_reader reader{ root };

  decoder_test::celsius value{};
  const auto result = params_decoder<decoder_test::celsius>{}.decode_value(reader, value);
  REQUIRE(result.has_value());
  REQUIRE(value.value == 21.5);
}

TEST_CASE("desc format decoder dispatches source state", "[resource][format][decoder]") {
  using params_type = producer_params;

  decoder_test::params value{};
  const auto empty_result = params_decoder<decoder_test::params>{}.decode(params_type{}, value);
  REQUIRE_FALSE(empty_result.has_value());
  REQUIRE(empty_result.error() == make_error_code(format_errc::invalid_state));

  // YAML has no compiled reader in this stage, so a YAML source must hit the
  // unsupported-format default rather than being parsed as JSON.
  const params_type yaml = params_type::from_source(recipe_format::yaml, "count: 1");
  const auto yaml_result = params_decoder<decoder_test::params>{}.decode(yaml, value);
  REQUIRE_FALSE(yaml_result.has_value());
  REQUIRE(yaml_result.error() == make_error_code(format_errc::unsupported_format));

#if CYBERVERSE_RESOURCE_HAS_JSON
  const params_type source = params_type::from_source(
      recipe_format::json,
      R"({"count":4,"label":"json","child":{"x":8},"values":[9],"table":{"k":2},"maybe":{"x":11},"selected":"safe"})");
  decoder_test::params decoded{};
  const auto result = params_decoder<decoder_test::params>{}.decode(source, decoded);
  REQUIRE(result.has_value());
  REQUIRE(decoded.count == 4);
  REQUIRE(decoded.label == "json");
  REQUIRE(decoded.child.x == 8);
  REQUIRE(decoded.values == std::vector<int>{ 9 });
  REQUIRE(decoded.table.at("k") == 2);
  REQUIRE(decoded.maybe.has_value());
  REQUIRE(decoded.maybe->x == 11);
  REQUIRE(decoded.selected == decoder_test::mode::safe);

  // A malformed params fragment must be reported by the reader before any
  // field decoding starts.
  const params_type malformed = params_type::from_source(recipe_format::json, R"({"count":)");
  decoder_test::params invalid{};
  const auto malformed_result = params_decoder<decoder_test::params>{}.decode(malformed, invalid);
  REQUIRE_FALSE(malformed_result.has_value());
  REQUIRE(malformed_result.error() == make_error_code(format_errc::syntax_error));
#else
  const params_type source = params_type::from_source(recipe_format::json, "{}");
  const auto result = params_decoder<decoder_test::params>{}.decode(source, value);
  REQUIRE_FALSE(result.has_value());
  REQUIRE(result.error() == make_error_code(format_errc::unsupported_format));
#endif
}

} // namespace
