/**
 * @file uri_syntax.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Constexpr URI syntax parsing shared by runtime construction and literal validation
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <string_view>

#include "cyberverse/resource/error.hpp"
#include "cyberverse/resource/kind.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Components extracted from one valid URI text.
 *
 * The views point into the parsed input; the parser never allocates and never
 * changes case. Runtime construction copies them into owning strings.
 */
struct uri_syntax {
  resource::kind kind = resource::kind::undefined;
  std::string_view org;
  std::string_view path;
};

/**
 * @brief Whether a URI component character is allowed.
 *
 * org and path components accept only lower-case ASCII letters, digits, '-',
 * and '_'.
 */
constexpr bool is_uri_character(char value) noexcept {
  return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-' || value == '_';
}

/** @brief Whether a non-empty component contains only allowed characters. */
constexpr bool is_uri_component(std::string_view value) noexcept {
  if (value.empty()) {
    return false;
  }
  for (char character : value) {
    if (!is_uri_character(character)) {
      return false;
    }
  }
  return true;
}

/**
 * @brief Validate a URI and split it into its exact-case components.
 *
 * The accepted form is `@kind/org/path`, where:
 * - kind is an exact lower-case canonical name from the kind catalog;
 * - org and every path segment are non-empty and use only `[a-z0-9_-]`;
 * - no case folding, aliasing, or other canonicalization is performed.
 *
 * This function is the single syntax source for both make_uri() and
 * uri_literal<Text>.
 *
 * @param text URI text
 * @return Parsed syntax, or the first errc describing why the text is invalid
 */
inline constexpr std::expected<uri_syntax, errc> parse_uri_syntax(std::string_view text) noexcept {
  if (text.empty()) {
    return std::unexpected(errc::empty);
  }
  if (text.front() != '@') {
    return std::unexpected(errc::missing_prefix);
  }

  const std::string_view body = text.substr(1);
  const std::size_t kind_end = body.find('/');
  if (kind_end == std::string_view::npos || kind_end == 0) {
    return std::unexpected(errc::missing_type);
  }

  const std::string_view kind_text = body.substr(0, kind_end);
  if (!is_uri_component(kind_text)) {
    return std::unexpected(errc::invalid_character);
  }

  const std::optional<resource::kind> parsed_kind = kind_from_string(kind_text);
  if (!parsed_kind.has_value() || *parsed_kind == kind::undefined) {
    return std::unexpected(errc::unknown_type);
  }

  const std::string_view remainder = body.substr(kind_end + 1);
  if (remainder.empty()) {
    return std::unexpected(errc::missing_org);
  }

  const std::size_t org_end = remainder.find('/');
  const std::string_view org_text = remainder.substr(0, org_end);
  if (org_text.empty()) {
    return std::unexpected(errc::missing_org);
  }
  if (!is_uri_component(org_text)) {
    return std::unexpected(errc::invalid_character);
  }
  if (org_end == std::string_view::npos) {
    return std::unexpected(errc::missing_path);
  }

  const std::string_view path_text = remainder.substr(org_end + 1);
  if (path_text.empty()) {
    return std::unexpected(errc::missing_path);
  }

  std::size_t segment_start = 0;
  while (segment_start <= path_text.size()) {
    const std::size_t segment_end = path_text.find('/', segment_start);
    const std::string_view segment = path_text.substr(segment_start, segment_end - segment_start);
    if (segment.empty()) {
      return std::unexpected(errc::empty_segment);
    }
    if (!is_uri_component(segment)) {
      return std::unexpected(errc::invalid_character);
    }
    if (segment_end == std::string_view::npos) {
      break;
    }
    segment_start = segment_end + 1;
  }

  return uri_syntax{ *parsed_kind, org_text, path_text };
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
