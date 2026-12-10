/**
 * @file format_error.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Error category for description-format decoding failures
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/desc/format_error.hpp"

#include <string>

namespace cyberverse {
namespace resource {
namespace desc {

namespace {

/**
 * @brief Category for `format_errc`.
 *
 * The category is intentionally separate from the URI and recipe-import
 * categories so callers can distinguish a producer-parameter decode failure
 * from a wire-schema or URI failure.
 */
class format_error_category final : public std::error_category {
public:
  [[nodiscard]] const char* name() const noexcept override { return "cyberverse.resource.desc.format"; }

  [[nodiscard]] std::string message(int value) const override {
    switch (static_cast<format_errc>(value)) {
    case format_errc::unsupported_format:
      return "description source format is not supported by this build";
    case format_errc::invalid_state:
      return "params are not in the source state required for decoding";
    case format_errc::syntax_error:
      return "description source could not be parsed";
    case format_errc::type_mismatch:
      return "description value has a different type than the target field";
    case format_errc::unknown_field:
      return "description object contains an unknown field";
    case format_errc::out_of_range:
      return "description numeric value is out of range";
    case format_errc::element_count_mismatch:
      return "description array length does not match the target";
    }
    return "unknown description-format error";
  }
};

} // namespace

const std::error_category& format_category() noexcept {
  static const format_error_category instance;
  return instance;
}

std::error_code make_error_code(format_errc value) noexcept { return { static_cast<int>(value), format_category() }; }

} // namespace desc
} // namespace resource
} // namespace cyberverse
