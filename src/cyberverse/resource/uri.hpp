/**
 * @file uri.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Process-wide resource URI handle
 * @version 0.1
 * @date 2026-12-05
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>

#include "cyberverse/resource/detail/uri_parts.hpp"
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/types.hpp"
#include "cyberverse/resource/uri_literal.hpp"

namespace cyberverse {
namespace resource {

class uri;

namespace detail {
/**
 * @brief Internal registration fast path used by make_uri(uri_literal).
 *
 * The literal already validated and split its text at compile time. This
 * function stores those parts in the hidden URI registry and returns a handle.
 * It is declared here only because the literal overload is a template; it
 * exposes no internal type.
 *
 * @throw std::system_error When the registry exhausted the uno range
 * @throw std::bad_alloc When storing the URI cannot allocate
 */
[[nodiscard]] uri
make_uri_from_parts(resource::kind kind, std::string_view text, std::string_view org, std::string_view path);
} // namespace detail

/**
 * @brief Lightweight handle to one URI registered in the process-wide registry.
 *
 * The registry is internal and lives for the whole process. A uri stores a
 * pointer to immutable internal parts plus its uno; it is trivially copyable,
 * cheap to compare, and valid for the lifetime of the process.
 *
 * URI text is matched exactly. The kind segment must be an exact lower-case
 * canonical kind name, and org/path use only `[a-z0-9_-]`. There is no case
 * folding, aliasing, or other canonicalization.
 *
 * The hash is the uno, which makes uno the preferred key for resource tables.
 * A default-constructed uri is invalid and reports no_uno().
 *
 * The handle is 16 bytes and trivially copyable, so prefer passing it by value
 * in function parameters and returning it by value; a `const uri&` parameter
 * buys no meaningful copy saving and only adds indirection. The implicitly
 * defined copy constructor/assignment necessarily take `const uri&`, and views
 * or iterators that expose URI elements may yield `const uri&` references.
 */
class uri {
public:
  uri() noexcept = default;

  uri(const uri&) = default;
  uri(uri&&) noexcept = default;
  uri& operator=(const uri&) = default;
  uri& operator=(uri&&) noexcept = default;
  ~uri() = default;

  /**
   * @brief Unique number assigned by the hidden registry.
   *
   * @return uno, or no_uno for an invalid handle
   */
  [[nodiscard]] uno uno() const noexcept { return uno_; }

  /** @brief Whether this handle refers to a registered URI. */
  [[nodiscard]] bool is_valid() const noexcept { return parts_ != nullptr; }

  /** @brief Explicit bool conversion; true when the handle is valid. */
  [[nodiscard]] explicit operator bool() const noexcept { return is_valid(); }

  /**
   * @brief Resource kind.
   *
   * @return Kind, or kind::undefined for an invalid handle
   */
  [[nodiscard]] resource::kind kind() const noexcept {
    return parts_ != nullptr ? parts_->kind : resource::kind::undefined;
  }

  /** @brief Organization component exactly as registered; empty when invalid. */
  [[nodiscard]] std::string_view org() const noexcept {
    return parts_ != nullptr ? std::string_view{ parts_->org } : std::string_view{};
  }

  /** @brief Path component exactly as registered; empty when invalid. */
  [[nodiscard]] std::string_view path() const noexcept {
    return parts_ != nullptr ? std::string_view{ parts_->path } : std::string_view{};
  }

  /** @brief Exact registered URI text; empty when invalid. */
  [[nodiscard]] std::string_view text() const noexcept {
    return parts_ != nullptr ? std::string_view{ parts_->text } : std::string_view{};
  }

  /** @brief Exact registered URI text as an owning string. */
  [[nodiscard]] std::string to_string() const { return std::string{ text() }; }

  /**
   * @brief Hash used by URI-keyed containers.
   *
   * @return uno as size_t, or no_uno for an invalid handle
   */
  [[nodiscard]] std::size_t hash() const noexcept { return static_cast<std::size_t>(uno_); }

  /**
   * @brief Compare handles by their registered URI.
   *
   * Handles compare equal exactly when they refer to the same registration;
   * all invalid handles compare equal.
   */
  friend bool operator==(uri lhs, uri rhs) noexcept { return lhs.parts_ == rhs.parts_; }

private:
  friend std::expected<uri, std::error_code> make_uri(std::string_view text);
  friend uri
  detail::make_uri_from_parts(resource::kind kind, std::string_view text, std::string_view org, std::string_view path);

  uri(const detail::uri_parts* parts, resource::uno id) noexcept : parts_{ parts }, uno_{ id } {}

  const detail::uri_parts* parts_ = nullptr;
  resource::uno uno_ = no_uno;
};

/**
 * @brief Parse and register a URI.
 *
 * Registration is process-wide and thread-safe. Registering the same exact
 * text again returns the same uri. Invalid text reports the first parse error;
 * allocation failures propagate.
 *
 * @param text URI text, for example `@texture/org/path`
 * @return Registered handle or an error
 * @throw std::bad_alloc When storing the URI cannot allocate
 */
[[nodiscard]] std::expected<uri, std::error_code> make_uri(std::string_view text);

/**
 * @brief Parse and register a URI, throwing on failure.
 *
 * @param text URI text
 * @return Registered handle
 * @throw std::system_error When the text is invalid or the registry is full
 * @throw std::bad_alloc When storing the URI cannot allocate
 */
[[nodiscard]] uri must_make_uri(std::string_view text);

/**
 * @brief Register a compile-time validated URI literal.
 *
 * The literal is parsed and split during compilation; this overload only
 * stores the precomputed components. An invalid literal fails to compile.
 *
 * @param literal Validated literal descriptor
 * @return Registered handle
 * @throw std::system_error When the registry exhausted the uno range
 * @throw std::bad_alloc When storing the URI cannot allocate
 */
template <detail::fixed_string Text>
[[nodiscard]] uri make_uri(uri_literal<Text>) {
  return detail::make_uri_from_parts(
      uri_literal<Text>::kind(), uri_literal<Text>::text(), uri_literal<Text>::org(), uri_literal<Text>::path());
}

/**
 * @brief Number of URIs currently interned in the process-wide registry.
 *
 * The count never decreases because registered URIs cannot be removed. The
 * registry is sharded internally, so the count is collected shard by shard and
 * a concurrent registration may be observed partially; it is not the largest
 * assigned uno plus one.
 *
 * @return Number of registered URI entries
 */
[[nodiscard]] std::size_t uri_registry_size() noexcept;

/**
 * @brief Write the exact URI text to an output stream.
 *
 * An invalid uri writes nothing.
 *
 * @param stream Destination stream
 * @param value URI to write
 * @return @p stream
 */
inline std::ostream& operator<<(std::ostream& stream, uri value) { return stream << value.text(); }

} // namespace resource
} // namespace cyberverse

namespace std {

template <>
struct hash<cyberverse::resource::uri> {
  [[nodiscard]] std::size_t operator()(cyberverse::resource::uri value) const noexcept { return value.uno(); }
};

} // namespace std
