/**
 * @file recipe_json.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief JSON recipe configuration importer
 * @version 0.4
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/desc/format/json/recipe_json.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <istream>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/json.hpp>

#include "cyberverse/resource/desc/format/json/described_json.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

namespace {

constexpr std::size_t kMaxConfigBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxRecipes = 4096;
constexpr std::size_t kMaxJsonDepth = 64;

using diagnostics = std::vector<recipe_diagnostic>;

[[nodiscard]] diagnostics make_error(recipe_errc code, std::string source, std::string message) {
  diagnostics out;
  out.push_back(recipe_diagnostic{ make_error_code(code), std::move(source), {}, std::move(message) });
  return out;
}

[[nodiscard]] recipe_import_result parse_document(std::string_view text, std::string source_id) {
  boost::json::parse_options options;
  options.max_depth = kMaxJsonDepth;
  std::error_code parse_error;
  auto json = boost::json::parse(text, parse_error, boost::json::storage_ptr{}, options);
  if (parse_error) {
    return std::unexpected(make_error(recipe_errc::syntax_error, std::move(source_id), parse_error.message()));
  }

  json_recipe_document document;
  try {
    document = boost::json::value_to<json_recipe_document>(json);
  } catch (const std::bad_alloc&) {
    throw;
  } catch (const std::exception& error) {
    return std::unexpected(make_error(recipe_errc::schema_mismatch, std::move(source_id), error.what()));
  }

  if (document.schema != 1) {
    return std::unexpected(make_error(recipe_errc::schema_mismatch,
                                      std::move(source_id),
                                      "unsupported recipe schema version " + std::to_string(document.schema)));
  }
  if (document.recipes.size() > kMaxRecipes) {
    return std::unexpected(make_error(recipe_errc::too_large, std::move(source_id), "recipe count exceeds the limit"));
  }

  return std::move(document.recipes);
}

} // namespace

recipe_import_result parse_recipe_json(std::string_view text, std::string source_id) {
  if (text.size() > kMaxConfigBytes) {
    return std::unexpected(
        make_error(recipe_errc::too_large, std::move(source_id), "recipe document exceeds the size limit"));
  }
  return parse_document(text, std::move(source_id));
}

recipe_import_result parse_recipe_json(std::istream& stream, std::string source_id) {
  std::string text;
  char buffer[4096];
  while (stream) {
    stream.read(buffer, sizeof(buffer));
    const auto count = stream.gcount();
    if (count <= 0) {
      break;
    }
    if (text.size() + static_cast<std::size_t>(count) > kMaxConfigBytes) {
      return std::unexpected(
          make_error(recipe_errc::too_large, std::move(source_id), "recipe document exceeds the size limit"));
    }
    text.append(buffer, static_cast<std::size_t>(count));
  }
  if (stream.bad()) {
    return std::unexpected(make_error(recipe_errc::io_error, std::move(source_id), "stream read failed"));
  }
  return parse_document(text, std::move(source_id));
}

recipe_import_result parse_recipe_json_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return std::unexpected(make_error(recipe_errc::io_error, path.string(), "could not open recipe file"));
  }
  return parse_recipe_json(file, path.string());
}

} // namespace desc
} // namespace resource
} // namespace cyberverse
