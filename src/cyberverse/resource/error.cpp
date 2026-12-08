/**
 * @file error.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource URI error category
 * @version 0.1
 * @date 2026-12-04
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/error.hpp"

#include <string>
#include <system_error>

namespace cyberverse {
namespace resource {

namespace {

class error_category_impl final : public std::error_category {
public:
  [[nodiscard]] const char* name() const noexcept override { return "cyberverse resource"; }

  [[nodiscard]] std::string message(int condition) const override {
    switch (static_cast<errc>(condition)) {
    case errc::empty:
      return "resource URI is empty";
    case errc::missing_prefix:
      return "resource URI must start with '@'";
    case errc::missing_type:
      return "resource URI is missing its type";
    case errc::missing_org:
      return "resource URI is missing its organization";
    case errc::missing_path:
      return "resource URI is missing its path";
    case errc::unknown_type:
      return "resource URI has an unknown type";
    case errc::invalid_character:
      return "resource URI contains a disallowed character";
    case errc::empty_segment:
      return "resource URI path contains an empty segment";
    case errc::out_of_memory:
      return "resource URI could not allocate memory";
    case errc::too_many_uris:
      return "URI registry exhausted the uno range";
    }
    return "unknown resource error";
  }
};

} // namespace

const std::error_category& error_category() noexcept {
  static const error_category_impl category;
  return category;
}

std::error_code make_error_code(errc error) noexcept {
  return std::error_code{ static_cast<int>(error), error_category() };
}

} // namespace resource
} // namespace cyberverse
