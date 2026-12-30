/**
 * @file error.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource URI and registration errors
 * @version 0.1
 * @date 2026-12-04
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <string_view>
#include <system_error>
#include <type_traits>

namespace cyberverse {
namespace resource {

/**
 * @brief URI registration and parsing errors
 *
 * Parsing errors are produced by make_uri. `too_many_uris` is a registry
 * state error and uses the same category so the URI factory has a single
 * error domain.
 */
enum class errc {
  empty = 1,
  missing_prefix,
  missing_type,
  missing_org,
  missing_path,
  unknown_type,
  invalid_character,
  empty_segment,
  out_of_memory,
  too_many_uris,
};

/** @brief Error category for every resource URI error. */
[[nodiscard]] const std::error_category& error_category() noexcept;

/** @brief Build a resource error code. */
[[nodiscard]] inline std::error_code make_error_code(errc error) noexcept {
  return std::error_code{ static_cast<int>(error), error_category() };
}

/** @brief Human-readable resource error name. */
[[nodiscard]] constexpr std::string_view to_string(errc error) noexcept {
  switch (error) {
  case errc::empty:
    return "empty";
  case errc::missing_prefix:
    return "missing_prefix";
  case errc::missing_type:
    return "missing_type";
  case errc::missing_org:
    return "missing_org";
  case errc::missing_path:
    return "missing_path";
  case errc::unknown_type:
    return "unknown_type";
  case errc::invalid_character:
    return "invalid_character";
  case errc::empty_segment:
    return "empty_segment";
  case errc::out_of_memory:
    return "out_of_memory";
  case errc::too_many_uris:
    return "too_many_uris";
  }
  return "unknown";
}

} // namespace resource
} // namespace cyberverse

namespace std {

template <>
struct is_error_code_enum<cyberverse::resource::errc> : true_type {};

} // namespace std
