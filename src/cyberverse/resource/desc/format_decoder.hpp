/**
 * @file format_decoder.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Typed decoder from a recipe description format into Boost.Describe types
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cmath>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <boost/describe.hpp>
#include <boost/mp11.hpp>

#include "cyberverse/resource/desc/format_config.hpp"
#include "cyberverse/resource/desc/format_error.hpp"
#include "cyberverse/resource/desc/recipe.hpp"

#if CYBERVERSE_RESOURCE_HAS_JSON
#include "cyberverse/resource/desc/format/json/json_reader.hpp"
#endif

namespace cyberverse {
namespace resource {
namespace desc {

namespace detail {

/**
 * @brief Whether @p key names a public Boost.Describe member of @p T.
 *
 * The aggregate decoder uses this to reject unknown source fields before
 * decoding known ones. Only public members participate; types with private
 * described members need a `params_decoder<T>` specialization.
 *
 * @tparam T Described aggregate
 * @param key Object key
 * @return True when one public described member has exactly this name
 */
template <class T>
[[nodiscard]] bool has_described_member(std::string_view key) noexcept {
  bool found = false;
  boost::mp11::mp_for_each<boost::describe::describe_members<T, boost::describe::mod_public>>([&](auto member) {
    if (key == std::string_view{ member.name }) {
      found = true;
    }
  });
  return found;
}

} // namespace detail

/**
 * @brief Format-dispatch base for one typed description decoder.
 *
 * `decode()` owns the runtime format switch and constructs the matching
 * format reader; the derived `params_decoder<T>` specialization owns only the
 * value mapping (`decode_value`). A format that is not compiled globally has
 * no case and falls through to `unsupported_format`.
 *
 * This base is a friend of `producer_params`, so it can read the private source
 * format/text without exposing them publicly.
 *
 * @tparam T Concrete parameter type
 * @tparam Derived CRTP derived decoder, normally `params_decoder<T>`
 */
template <class T, class Derived>
class params_decoder_base {
public:
  /**
   * @brief Decode @p params into @p value.
   *
   * @param params Source parameters (`state() == value_state::source`)
   * @param value Output value; partially written when decoding fails
   * @return Success, or a description-format error
   */
  [[nodiscard]] std::expected<void, std::error_code> decode(const producer_params& params, T& value) const {
    if (params.state() != producer_params::value_state::source) {
      return std::unexpected(make_error_code(format_errc::invalid_state));
    }
    if (!params.text_) {
      return std::unexpected(make_error_code(format_errc::invalid_state));
    }
    switch (params.format_) {
#if CYBERVERSE_RESOURCE_HAS_JSON
    case recipe_format::json: {
      json_reader reader{ *params.text_ };
      if (!reader.valid()) {
        return std::unexpected(reader.error());
      }
      return static_cast<const Derived&>(*this).decode_value(reader, value);
    }
#endif
    default:
      return std::unexpected(make_error_code(format_errc::unsupported_format));
    }
  }
};

/**
 * @brief Primary typed decoder for public Boost.Describe aggregates.
 *
 * The primary template is selected for a described struct. It rejects unknown
 * object fields, decodes every present described member recursively, and
 * leaves absent members at their `T{}` default. Scalars, strings, containers,
 * options, and enums have partial/full specializations below; a producer may
 * add a full specialization for a type with custom semantics.
 *
 * @tparam T Described aggregate
 * @tparam Enable SFINAE selector used by specializations
 */
template <class T, class Enable = void>
class params_decoder : public params_decoder_base<T, params_decoder<T, Enable>> {
public:
  /**
   * @brief Decode one source value into @p value.
   *
   * @tparam Reader Format reader
   * @param reader Source value
   * @param value Output aggregate
   * @return Success or the first field error
   */
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, T& value) const;
};

template <class T, class Enable>
template <class Reader>
std::expected<void, std::error_code> params_decoder<T, Enable>::decode_value(const Reader& reader, T& value) const {
  static_assert(boost::describe::has_describe_members<T>::value,
                "params_decoder<T>: describe the type with BOOST_DESCRIBE_STRUCT/CLASS or provide a specialization");

  // Keep the describe alias in the selected branch: a type with no describe
  // members would make the alias itself ill-formed before the static_assert.
  if constexpr (!boost::describe::has_describe_members<T>::value) {
    return std::unexpected(make_error_code(format_errc::type_mismatch));
  } else {
    using members = boost::describe::describe_members<T, boost::describe::mod_public>;
    static_assert(boost::mp11::mp_size<members>::value > 0,
                  "params_decoder<T>: no public described members; provide a params_decoder<T> specialization");

    // Reject unknown object fields before mutating the output. This catches
    // configuration typos instead of silently ignoring them.
    auto unknown =
        reader.for_each_member([&](std::string_view key, const Reader&) -> std::expected<void, std::error_code> {
          if (!detail::has_described_member<T>(key)) {
            return std::unexpected(make_error_code(format_errc::unknown_field));
          }
          return {};
        });
    if (!unknown) {
      return unknown;
    }

    std::optional<std::error_code> failure;
    boost::mp11::mp_for_each<members>([&](auto member) {
      if (failure) {
        return;
      }
      auto child = reader.member(member.name);
      if (!child) {
        return;
      }
      using member_type = std::remove_cvref_t<decltype(value.*member.pointer)>;
      auto result = params_decoder<member_type>{}.decode_value(*child, value.*member.pointer);
      if (!result) {
        failure = result.error();
      }
    });
    if (failure) {
      return std::unexpected(*failure);
    }
    return {};
  }
}

/**
 * @brief Decoder for `bool`.
 */
template <>
class params_decoder<bool> : public params_decoder_base<bool, params_decoder<bool>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, bool& value) const {
    auto parsed = reader.as_bool();
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    value = *parsed;
    return {};
  }
};

/**
 * @brief Decoder for `std::string`.
 */
template <>
class params_decoder<std::string> : public params_decoder_base<std::string, params_decoder<std::string>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, std::string& value) const {
    auto parsed = reader.as_string();
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    value.assign(parsed->data(), parsed->size());
    return {};
  }
};

/**
 * @brief Decoder for signed and unsigned integral types.
 *
 * Uses `std::in_range` to reject values that do not fit the concrete field.
 */
template <class T>
class params_decoder<T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>>>
    : public params_decoder_base<
          T,
          params_decoder<T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>>>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, T& value) const {
    if constexpr (std::is_signed_v<T>) {
      auto parsed = reader.as_int64();
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!std::in_range<T>(*parsed)) {
        return std::unexpected(make_error_code(format_errc::out_of_range));
      }
      value = static_cast<T>(*parsed);
    } else {
      auto parsed = reader.as_uint64();
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (!std::in_range<T>(*parsed)) {
        return std::unexpected(make_error_code(format_errc::out_of_range));
      }
      value = static_cast<T>(*parsed);
    }
    return {};
  }
};

/**
 * @brief Decoder for `float` and `double`.
 *
 * Non-finite values and values outside the target range are rejected so the
 * decoded value is deterministic and serializable.
 */
template <class T>
class params_decoder<T, std::enable_if_t<std::is_same_v<T, float> || std::is_same_v<T, double>>>
    : public params_decoder_base<
          T,
          params_decoder<T, std::enable_if_t<std::is_same_v<T, float> || std::is_same_v<T, double>>>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, T& value) const {
    auto parsed = reader.as_double();
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    if (!std::isfinite(*parsed)) {
      return std::unexpected(make_error_code(format_errc::out_of_range));
    }
    if constexpr (std::is_same_v<T, float>) {
      if (std::abs(*parsed) > std::numeric_limits<float>::max()) {
        return std::unexpected(make_error_code(format_errc::out_of_range));
      }
    }
    value = static_cast<T>(*parsed);
    return {};
  }
};

/**
 * @brief Decoder for enums described with `BOOST_DESCRIBE_ENUM`.
 *
 * Enumerators are matched by exact string name. Integer input is deliberately
 * not accepted so configuration files remain readable and stable.
 */
template <class T>
class params_decoder<T, std::enable_if_t<std::is_enum_v<T>>>
    : public params_decoder_base<T, params_decoder<T, std::enable_if_t<std::is_enum_v<T>>>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, T& value) const {
    static_assert(boost::describe::has_describe_enumerators<T>::value,
                  "params_decoder<T>: describe the enum with BOOST_DESCRIBE_ENUM or provide a specialization");
    using enumerators = boost::describe::describe_enumerators<T>;

    auto parsed = reader.as_string();
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    bool found = false;
    boost::mp11::mp_for_each<enumerators>([&](auto enumerator) {
      if (!found && *parsed == std::string_view{ enumerator.name }) {
        value = enumerator.value;
        found = true;
      }
    });
    if (!found) {
      return std::unexpected(make_error_code(format_errc::type_mismatch));
    }
    return {};
  }
};

/**
 * @brief Decoder for `std::vector<T>`.
 *
 * Reads an array and appends decoded elements. `T` must be default
 * constructible.
 */
template <class T>
class params_decoder<std::vector<T>, void>
    : public params_decoder_base<std::vector<T>, params_decoder<std::vector<T>, void>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, std::vector<T>& value) const {
    value.clear();
    return reader.for_each_element([&](const Reader& element_reader) -> std::expected<void, std::error_code> {
      T element{};
      auto result = params_decoder<T>{}.decode_value(element_reader, element);
      if (!result) {
        return result;
      }
      value.push_back(std::move(element));
      return {};
    });
  }
};

/**
 * @brief Decoder for `std::map<std::string, T>`.
 *
 * Reads an object; keys must be unique (a duplicate is a type error) and `T`
 * must be default constructible.
 */
template <class T>
class params_decoder<std::map<std::string, T>, void>
    : public params_decoder_base<std::map<std::string, T>, params_decoder<std::map<std::string, T>, void>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader,
                                                                  std::map<std::string, T>& value) const {
    value.clear();
    return reader.for_each_member(
        [&](std::string_view key, const Reader& element_reader) -> std::expected<void, std::error_code> {
          T element{};
          auto result = params_decoder<T>{}.decode_value(element_reader, element);
          if (!result) {
            return result;
          }
          if (!value.emplace(std::string{ key }, std::move(element)).second) {
            return std::unexpected(make_error_code(format_errc::type_mismatch));
          }
          return {};
        });
  }
};

/**
 * @brief Decoder for `std::optional<T>`.
 *
 * JSON/YAML null resets the option; any other value decodes `T`.
 */
template <class T>
class params_decoder<std::optional<T>, void>
    : public params_decoder_base<std::optional<T>, params_decoder<std::optional<T>, void>> {
public:
  template <class Reader>
  [[nodiscard]] std::expected<void, std::error_code> decode_value(const Reader& reader, std::optional<T>& value) const {
    if (reader.is_null()) {
      value.reset();
      return {};
    }
    T element{};
    auto result = params_decoder<T>{}.decode_value(reader, element);
    if (!result) {
      return result;
    }
    value = std::move(element);
    return {};
  }
};

} // namespace desc
} // namespace resource
} // namespace cyberverse
