/**
 * @file uri_literal.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Compile-time validated resource URI literals
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <expected>
#include <string_view>

#include "cyberverse/resource/detail/uri_syntax.hpp"
#include "cyberverse/resource/kind.hpp"

namespace cyberverse {
namespace resource {

namespace detail {

/**
 * @brief Structural string-literal carrier used as a class template argument.
 *
 * The array holds the full literal including its null terminator; view()
 * exposes the text without it. All members are public and constexpr, which
 * makes the type usable as a non-type template parameter.
 */
template <std::size_t N>
struct fixed_string {
  char value[N]{};

  constexpr fixed_string(const char (&text)[N]) noexcept {
    for (std::size_t index = 0; index < N; ++index) {
      value[index] = text[index];
    }
  }

  [[nodiscard]] constexpr std::string_view view() const noexcept { return { value, N - 1 }; }
};

} // namespace detail

/**
 * @brief URI text that is parsed and validated during compilation.
 *
 * `uri_literal<"@texture/org/path">` and `"@texture/org/path"_uri` name the same
 * type. The class is stateless: the text lives in the template argument object
 * and is available through the static accessors for the lifetime of the
 * program.
 *
 * Invalid text (uppercase characters, legacy kind aliases, missing components,
 * empty segments, and so on) fails a static_assert while the type is
 * instantiated, so an invalid literal cannot even be named.
 *
 * @tparam Text Exact literal text, including the null terminator
 */
template <detail::fixed_string Text>
class uri_literal {
  static constexpr auto parsed_ = detail::parse_uri_syntax(Text.view());
  static constexpr bool valid_ = parsed_.has_value();
  static_assert(valid_, "invalid resource URI literal");

  static constexpr resource::kind kind_ = valid_ ? parsed_->kind : resource::kind::undefined;
  static constexpr std::string_view org_ = valid_ ? parsed_->org : std::string_view{};
  static constexpr std::string_view path_ = valid_ ? parsed_->path : std::string_view{};

public:
  constexpr uri_literal() noexcept = default;

  /** @brief Exact literal text; never normalized. */
  [[nodiscard]] static constexpr std::string_view text() noexcept { return Text.view(); }

  /** @brief Parsed resource kind. */
  [[nodiscard]] static constexpr resource::kind kind() noexcept { return kind_; }

  /** @brief Parsed organization component. */
  [[nodiscard]] static constexpr std::string_view org() noexcept { return org_; }

  /** @brief Parsed path component. */
  [[nodiscard]] static constexpr std::string_view path() noexcept { return path_; }

  /** @brief Implicit view of the exact literal text. */
  [[nodiscard]] constexpr operator std::string_view() const noexcept { return text(); }
};

namespace literals {

/**
 * @brief Build a compile-time validated URI literal.
 *
 * @tparam Text Exact literal text
 * @return Stateless literal descriptor
 */
template <detail::fixed_string Text>
[[nodiscard]] consteval uri_literal<Text> operator""_uri() noexcept {
  return {};
}

} // namespace literals

} // namespace resource
} // namespace cyberverse
