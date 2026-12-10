/**
 * @file recipe_json.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief JSON recipe configuration importer
 * @version 0.2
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
 *       "dependencies": [ { "name": "input", "uri": "@image/org/name" } ],
 *       "producer": { "id": "script.source", "version": 1, "params": { } }
 *     }
 *   ]
 * }
 * @endcode
 *
 * `uri` and `producer.id` are required; `role` defaults to `intermediate`,
 * `producer.version` defaults to 1, and `params` must be an object when
 * present. `kind` is derived from `uri`. Unknown fields, invalid URIs, duplicate
 * recipe URIs, and duplicate dependency names are diagnostics. The import is
 * all-or-none.
 *
 * @param text JSON document; copied into the parsed tree
 * @param source_id Caller label copied into diagnostics
 * @return Descriptions, or one or more diagnostics
 *
 * @note Boost.JSON stores only the last value for duplicate object keys; this
 *       importer does not detect duplicate JSON keys. Document limits are
 *       enforced before descriptions are produced.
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
