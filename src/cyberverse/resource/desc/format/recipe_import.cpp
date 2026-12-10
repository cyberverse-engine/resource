/**
 * @file recipe_import.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Recipe import error category
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/desc/format/recipe_import.hpp"

#include <string>

namespace cyberverse {
namespace resource {
namespace desc {

namespace {

/**
 * @brief Category for `recipe_errc`.
 */
class recipe_error_category final : public std::error_category {
public:
  [[nodiscard]] const char* name() const noexcept override { return "cyberverse.resource.desc.recipe_import"; }

  [[nodiscard]] std::string message(int value) const override {
    switch (static_cast<recipe_errc>(value)) {
    case recipe_errc::io_error:
      return "recipe source could not be opened or read";
    case recipe_errc::syntax_error:
      return "recipe source is malformed";
    case recipe_errc::schema_mismatch:
      return "recipe schema version or root shape is unsupported";
    case recipe_errc::missing_field:
      return "recipe source is missing a required field";
    case recipe_errc::unknown_field:
      return "recipe source contains an unknown field";
    case recipe_errc::invalid_uri:
      return "recipe contains an invalid URI";
    case recipe_errc::invalid_role:
      return "recipe role is not recognized";
    case recipe_errc::duplicate_recipe:
      return "recipe URI is declared more than once";
    case recipe_errc::duplicate_dependency:
      return "recipe dependency name is declared more than once";
    case recipe_errc::invalid_params:
      return "producer params must be an object";
    case recipe_errc::too_large:
      return "recipe source exceeds a configured limit";
    }
    return "unknown recipe import error";
  }
};

} // namespace

const std::error_category& recipe_category() noexcept {
  static const recipe_error_category instance;
  return instance;
}

std::error_code make_error_code(recipe_errc value) noexcept { return { static_cast<int>(value), recipe_category() }; }

} // namespace desc
} // namespace resource
} // namespace cyberverse
