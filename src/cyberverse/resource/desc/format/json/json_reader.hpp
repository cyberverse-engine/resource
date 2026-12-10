/**
 * @file json_reader.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Read-only reader over a parsed JSON description fragment
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include <boost/json.hpp>

#include "cyberverse/resource/desc/format_error.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Format-neutral reader interface over one JSON source fragment.
 *
 * `params_decoder<T>` consumes values through this interface, so the producer
 * code never names Boost.JSON types. A reader is a lightweight view into an
 * immutable parsed document: copies share the root `boost::json::value`, and
 * child readers returned by `member()`/`for_each_*()` remain valid while any
 * copy of the root is alive.
 *
 * The parse happens in the root constructor. `valid()`/`error()` report a
 * syntax failure; all other methods return `format_errc` on a shape or
 * type mismatch. Methods do not throw for malformed input.
 */
class json_reader {
public:
  /**
   * @brief Parse @p text as one self-contained JSON value.
   *
   * @param text Parameter source fragment; copied into the parsed document
   *
   * @note A parse failure leaves `valid()` false and `error()` set to
   *       `format_errc::syntax_error`.
   */
  explicit json_reader(std::string_view text) {
    std::error_code error;
    auto parsed = boost::json::parse(text, error);
    if (error) {
      error_ = make_error_code(format_errc::syntax_error);
      return;
    }
    root_ = std::make_shared<const boost::json::value>(std::move(parsed));
    node_ = root_.get();
  }

  json_reader(const json_reader&) = default;
  json_reader(json_reader&&) noexcept = default;
  json_reader& operator=(const json_reader&) = default;
  json_reader& operator=(json_reader&&) noexcept = default;
  ~json_reader() = default;

  /**
   * @brief Whether the root document parsed successfully.
   *
   * @return True when this reader refers to a value
   */
  [[nodiscard]] bool valid() const noexcept { return node_ != nullptr; }

  /**
   * @brief Parse or shape error observed by this reader.
   *
   * @return Error code; default-constructed when valid
   */
  [[nodiscard]] std::error_code error() const noexcept { return error_; }

  /**
   * @brief Whether the current value is JSON null.
   *
   * @return True for a valid null value
   */
  [[nodiscard]] bool is_null() const noexcept { return node_ != nullptr && node_->is_null(); }

  /**
   * @brief Look up one object member by exact key.
   *
   * @param key Object key
   * @return Child reader, or nullopt when this value is not an object or the
   *         key is absent
   */
  [[nodiscard]] std::optional<json_reader> member(std::string_view key) const {
    if (node_ == nullptr || !node_->is_object()) {
      return std::nullopt;
    }
    const boost::json::value* child = node_->as_object().if_contains(key);
    if (child == nullptr) {
      return std::nullopt;
    }
    return json_reader(root_, child);
  }

  /**
   * @brief Visit every member of the current object.
   *
   * @tparam F Callable with `(std::string_view, const json_reader&)` returning
   *         `std::expected<void, std::error_code>`
   * @param f Visitor; the first error stops iteration
   * @return Type mismatch when the current value is not an object, otherwise
   *         the visitor's error
   */
  template <class F>
  [[nodiscard]] std::expected<void, std::error_code> for_each_member(F&& f) const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (!node_->is_object()) {
      return std::unexpected(make_error_code(format_errc::type_mismatch));
    }
    for (const auto& entry : node_->as_object()) {
      const json_reader child(root_, &entry.value());
      auto result = f(std::string_view{ entry.key() }, child);
      if (!result) {
        return result;
      }
    }
    return {};
  }

  /**
   * @brief Visit every element of the current array.
   *
   * @tparam F Callable with `(const json_reader&)` returning
   *         `std::expected<void, std::error_code>`
   * @param f Visitor; the first error stops iteration
   * @return Type mismatch when the current value is not an array, otherwise
   *         the visitor's error
   */
  template <class F>
  [[nodiscard]] std::expected<void, std::error_code> for_each_element(F&& f) const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (!node_->is_array()) {
      return std::unexpected(make_error_code(format_errc::type_mismatch));
    }
    for (const auto& element : node_->as_array()) {
      const json_reader child(root_, &element);
      auto result = f(child);
      if (!result) {
        return result;
      }
    }
    return {};
  }

  /**
   * @brief Read the current value as a boolean.
   *
   * @return Boolean, or a type mismatch error
   */
  [[nodiscard]] std::expected<bool, std::error_code> as_bool() const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (!node_->is_bool()) {
      return std::unexpected(make_error_code(format_errc::type_mismatch));
    }
    return node_->as_bool();
  }

  /**
   * @brief Read the current value as a signed 64-bit integer.
   *
   * @return Integer, or a type/range error
   */
  [[nodiscard]] std::expected<std::int64_t, std::error_code> as_int64() const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (node_->is_int64()) {
      return node_->as_int64();
    }
    if (node_->is_uint64()) {
      const auto value = node_->as_uint64();
      if (value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return static_cast<std::int64_t>(value);
      }
      return std::unexpected(make_error_code(format_errc::out_of_range));
    }
    return std::unexpected(make_error_code(format_errc::type_mismatch));
  }

  /**
   * @brief Read the current value as an unsigned 64-bit integer.
   *
   * @return Integer, or a type/range error
   */
  [[nodiscard]] std::expected<std::uint64_t, std::error_code> as_uint64() const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (node_->is_uint64()) {
      return node_->as_uint64();
    }
    if (node_->is_int64()) {
      const auto value = node_->as_int64();
      if (value >= 0) {
        return static_cast<std::uint64_t>(value);
      }
      return std::unexpected(make_error_code(format_errc::out_of_range));
    }
    return std::unexpected(make_error_code(format_errc::type_mismatch));
  }

  /**
   * @brief Read the current value as a double.
   *
   * Integers are accepted and converted. Non-finite values are rejected by the
   * decoder, not here.
   *
   * @return Number, or a type error
   */
  [[nodiscard]] std::expected<double, std::error_code> as_double() const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (node_->is_double()) {
      return node_->as_double();
    }
    if (node_->is_int64()) {
      return static_cast<double>(node_->as_int64());
    }
    if (node_->is_uint64()) {
      return static_cast<double>(node_->as_uint64());
    }
    return std::unexpected(make_error_code(format_errc::type_mismatch));
  }

  /**
   * @brief Read the current value as a string view.
   *
   * @return Borrowed string valid while the root document is alive
   */
  [[nodiscard]] std::expected<std::string_view, std::error_code> as_string() const {
    if (node_ == nullptr) {
      return std::unexpected(make_error_code(format_errc::syntax_error));
    }
    if (!node_->is_string()) {
      return std::unexpected(make_error_code(format_errc::type_mismatch));
    }
    const auto& text = node_->as_string();
    return std::string_view{ text.data(), text.size() };
  }

private:
  json_reader(std::shared_ptr<const boost::json::value> root, const boost::json::value* node)
      : root_(std::move(root)), node_(node) {}

  /** @brief Shared parsed root; child readers keep it alive. */
  std::shared_ptr<const boost::json::value> root_;

  /** @brief Current node inside @c root_; null when parsing failed. */
  const boost::json::value* node_ = nullptr;

  /** @brief Parse error, when @c node_ is null. */
  std::error_code error_;
};

} // namespace desc
} // namespace resource
} // namespace cyberverse
