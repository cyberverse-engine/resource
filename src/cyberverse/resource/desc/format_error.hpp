/**
 * @file format_error.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Errors produced while decoding a recipe description format
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <system_error>

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Error codes produced by the typed description-format decoder.
 *
 * These codes describe failures while decoding a producer-parameter source
 * fragment into a concrete `T`. They are deliberately separate from
 * `recipe_errc`, which describes whole-configuration import/schema failures,
 * and from `errc`, which describes URI registration failures.
 *
 * Enumerator values are stable; append new values.
 */
enum class format_errc : int {
  /** @brief The source format was not compiled into this build */
  unsupported_format = 1,
  /** @brief The params value was not in the source state required for decoding */
  invalid_state,
  /** @brief The source fragment could not be parsed in its declared format */
  syntax_error,
  /** @brief A value did not have the type required by the target field */
  type_mismatch,
  /** @brief The source object contained a field that the target type does not describe */
  unknown_field,
  /** @brief A numeric value did not fit the target type, or was non-finite */
  out_of_range,
  /** @brief An array length did not match a fixed-size target */
  element_count_mismatch,
};

/**
 * @brief Error category for `format_errc`.
 *
 * @return Stable process-wide category
 */
[[nodiscard]] const std::error_category& format_category() noexcept;

/**
 * @brief Build an `std::error_code` for @p value.
 *
 * @param value Description-format error
 * @return Error code using `format_category()`
 */
[[nodiscard]] inline std::error_code make_error_code(format_errc value) noexcept {
  return std::error_code{ static_cast<int>(value), format_category() };
}

} // namespace desc
} // namespace resource
} // namespace cyberverse

namespace std {

template <>
struct is_error_code_enum<cyberverse::resource::desc::format_errc> : true_type {};

} // namespace std
