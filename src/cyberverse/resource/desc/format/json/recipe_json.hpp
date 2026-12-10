/**
 * @file recipe_json.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief JSON recipe configuration importer
 * @version 0.4
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <filesystem>
#include <istream>
#include <string>
#include <string_view>

#include "cyberverse/resource/desc/format/recipe_import.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

/**
 * @brief Parse one JSON recipe configuration document.
 *
 * The document shape is:
 * @code
 * {
 *   "schema": 1,
 *   "recipes": [
 *     {
 *       "uri": "@script/org/name",
 *       "role": "intermediate",
 *       "dependencies": {
 *         "input": { "uri": "@image/org/name" }
 *       },
 *       "producer": { "id": "script.source", "version": 1, "params": { } }
 *     }
 *   ]
 * }
 * @endcode
 *
 * The adapter reuses Boost.JSON's described-class decoding. `schema`,
 * `recipes`, each recipe's `uri`/`role`/`producer`, each producer's
 * `id`/`version`, and each dependency's `uri` are required. Recipe
 * `dependencies` and producer `params` are optional and decode to `nullopt`
 * when absent; a producer `params` value is stored as a source fragment by the
 * custom `producer_params` conversion. Recipe output kind is not part of the
 * wire description; it is derived from `uri` during definition conversion.
 *
 * URI validity, non-empty dependency names, duplicate dependency URIs,
 * self-dependencies, duplicate recipe URIs, producer lookup, and parameter
 * decoding are deliberately **not** checked here. They are reported by
 * `manager::make_recipe_definition()` / `spawn_upsert_recipe()` through the
 * returned load handle. Missing required members fail during structural
 * decoding with `schema_mismatch`.
 *
 * @param text JSON document; copied into the parsed tree
 * @param source_id Caller label copied into diagnostics
 * @return Descriptions, or one or more diagnostics
 *
 * @note Unknown fields are ignored and duplicate JSON keys are collapsed to the
 *       last value; both are wire-format limits of the current DOM-based
 *       decoder. Document limits are enforced before descriptions are produced.
 */
[[nodiscard]] recipe_import_result parse_recipe_json(std::string_view text, std::string source_id = {});

/**
 * @brief Read and parse a JSON recipe configuration from @p stream.
 *
 * Reads at most the configured document limit. Stream failure is `io_error`.
 *
 * @param stream Text stream positioned at the start of the document
 * @param source_id Caller label copied into diagnostics
 * @return Descriptions, or one or more diagnostics
 */
[[nodiscard]] recipe_import_result parse_recipe_json(std::istream& stream, std::string source_id = {});

/**
 * @brief Read and parse a JSON recipe configuration file.
 *
 * @param path File path; `path.string()` becomes the diagnostic source id
 * @return Descriptions, or one or more diagnostics
 */
[[nodiscard]] recipe_import_result parse_recipe_json_file(const std::filesystem::path& path);

} // namespace desc
} // namespace resource
} // namespace cyberverse
