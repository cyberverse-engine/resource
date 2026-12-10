/**
 * @file recipe_import.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Format-neutral recipe import diagnostics and result types
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <expected>
#include <string>
#include <system_error>
#include <vector>

#include "cyberverse/resource/desc/recipe.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Error codes for whole-configuration recipe import.
 *
 * These codes describe wire-schema or file failures before a `recipe` is
 * produced. They are separate from `format_errc` (typed producer-parameter
 * decoding) and from `errc` (URI registration).
 *
 * Enumerator values are stable; append new values.
 */
enum class recipe_errc : int {
  /** @brief The source could not be opened or read */
  io_error = 1,
  /** @brief The wire document is malformed */
  syntax_error,
  /** @brief The schema version or root shape is unsupported */
  schema_mismatch,
  /** @brief A required field is absent */
  missing_field,
  /** @brief An object contains an unrecognized field */
  unknown_field,
  /** @brief A recipe or dependency URI is invalid */
  invalid_uri,
  /** @brief A recipe role is not recognized */
  invalid_role,
  /** @brief Two recipes use the same URI */
  duplicate_recipe,
  /** @brief One recipe declares the same dependency name twice */
  duplicate_dependency,
  /** @brief Producer params are not an object */
  invalid_params,
  /** @brief A configured size/depth/count limit was exceeded */
  too_large,
};

/**
 * @brief Error category for `recipe_errc`.
 *
 * @return Stable process-wide category
 */
[[nodiscard]] const std::error_category& recipe_category() noexcept;

/**
 * @brief Build an `std::error_code` for @p value.
 *
 * @param value Recipe import error
 * @return Error code using `recipe_category()`
 */
[[nodiscard]] std::error_code make_error_code(recipe_errc value) noexcept;

/**
 * @brief One human-readable import failure.
 *
 * Paths are JSON pointers for JSON sources (for example
 * `/recipes/2/producer/id`). The message is diagnostic detail; `code` is the
 * stable machine-readable value.
 */
struct recipe_diagnostic {
  /** @brief Stable error code */
  std::error_code code;

  /** @brief Caller-provided source id or file path */
  std::string source;

  /** @brief Source-format path of the failing element */
  std::string path;

  /** @brief Human-readable detail */
  std::string message;
};

/**
 * @brief Result of importing one recipe configuration document.
 *
 * The import is all-or-none: a successful result owns every description; a
 * failed result owns diagnostics and no descriptions.
 */
using recipe_import_result = std::expected<std::vector<recipe>, std::vector<recipe_diagnostic>>;

} // namespace desc
} // namespace resource
} // namespace cyberverse

namespace std {

template <>
struct is_error_code_enum<cyberverse::resource::desc::recipe_errc> : true_type {};

} // namespace std
