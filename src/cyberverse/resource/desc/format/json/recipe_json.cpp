/**
 * @file recipe_json.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief JSON recipe configuration importer
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/desc/format/json/recipe_json.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include <boost/json.hpp>

#include "cyberverse/resource/desc/format.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

namespace {

constexpr std::size_t kMaxConfigBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxRecipes = 4096;
constexpr std::size_t kMaxDependenciesPerRecipe = 256;
constexpr std::size_t kMaxJsonDepth = 64;

using diagnostics = std::vector<recipe_diagnostic>;

[[nodiscard]] std::string_view view_of(const boost::json::string& text) noexcept {
  return std::string_view{ text.data(), text.size() };
}

[[nodiscard]] std::string_view view_of(boost::json::string_view text) noexcept {
  return std::string_view{ text.data(), text.size() };
}

void add_diagnostic(
    diagnostics& out, recipe_errc code, std::string_view source, std::string path, std::string message) {
  out.push_back(recipe_diagnostic{ make_error_code(code), std::string{ source }, std::move(path), std::move(message) });
}

[[nodiscard]] std::string child_path(std::string_view base, std::string_view key) {
  std::string result{ base };
  result.push_back('/');
  result.append(key.data(), key.size());
  return result;
}

[[nodiscard]] std::string index_path(std::string_view base, std::size_t index) {
  std::string result{ base };
  result.push_back('/');
  result.append(std::to_string(index));
  return result;
}

[[nodiscard]] bool is_allowed(std::string_view key, std::initializer_list<std::string_view> allowed) {
  return std::find(allowed.begin(), allowed.end(), key) != allowed.end();
}

void report_unknown_keys(const boost::json::object& object,
                         std::initializer_list<std::string_view> allowed,
                         std::string_view source,
                         std::string_view path,
                         diagnostics& out) {
  for (const auto& entry : object) {
    const std::string_view key = view_of(entry.key());
    if (!is_allowed(key, allowed)) {
      add_diagnostic(out, recipe_errc::unknown_field, source, child_path(path, key), "unknown field");
    }
  }
}

void add_missing(diagnostics& out, std::string_view source, std::string_view path, std::string_view field) {
  add_diagnostic(out,
                 recipe_errc::missing_field,
                 source,
                 std::string{ path },
                 "missing required field '" + std::string{ field } + "'");
}

void add_type_error(diagnostics& out, std::string_view source, std::string_view path, std::string_view expected) {
  add_diagnostic(
      out, recipe_errc::schema_mismatch, source, std::string{ path }, "field must be " + std::string{ expected });
}

[[nodiscard]] std::optional<std::string> required_string(const boost::json::object& object,
                                                         std::string_view key,
                                                         std::string_view source,
                                                         std::string_view path,
                                                         diagnostics& out) {
  const auto* value = object.if_contains(key);
  if (value == nullptr) {
    add_missing(out, source, child_path(path, key), key);
    return std::nullopt;
  }
  if (!value->is_string()) {
    add_type_error(out, source, child_path(path, key), "a string");
    return std::nullopt;
  }
  return std::string{ view_of(value->as_string()) };
}

[[nodiscard]] std::optional<resource::uri>
parse_uri_field(std::string_view text, std::string_view source, std::string_view path, diagnostics& out) {
  auto parsed = make_uri(text);
  if (!parsed) {
    add_diagnostic(out,
                   recipe_errc::invalid_uri,
                   source,
                   std::string{ path },
                   "invalid URI '" + std::string{ text } + "': " + parsed.error().message());
    return std::nullopt;
  }
  return *parsed;
}

[[nodiscard]] std::uint32_t
parse_version(const boost::json::value& value, std::string_view source, std::string_view path, diagnostics& out) {
  std::uint64_t number = 0;
  if (value.is_uint64()) {
    number = value.as_uint64();
  } else if (value.is_int64() && value.as_int64() >= 0) {
    number = static_cast<std::uint64_t>(value.as_int64());
  } else {
    add_type_error(out, source, path, "a positive integer");
    return 1;
  }
  if (number == 0 || number > std::numeric_limits<std::uint32_t>::max()) {
    add_diagnostic(
        out, recipe_errc::schema_mismatch, source, std::string{ path }, "producer version must be in [1, 2^32-1]");
    return 1;
  }
  return static_cast<std::uint32_t>(number);
}

[[nodiscard]] bool validate_depth(const boost::json::value& value,
                                  std::size_t depth,
                                  std::string_view source,
                                  std::string_view path,
                                  diagnostics& out) {
  if (depth > kMaxJsonDepth) {
    add_diagnostic(out, recipe_errc::too_large, source, std::string{ path }, "JSON nesting depth exceeds the limit");
    return false;
  }
  if (value.is_object()) {
    for (const auto& entry : value.as_object()) {
      if (!validate_depth(entry.value(), depth + 1, source, child_path(path, view_of(entry.key())), out)) {
        return false;
      }
    }
  } else if (value.is_array()) {
    const auto& array = value.as_array();
    for (std::size_t index = 0; index < array.size(); ++index) {
      if (!validate_depth(array[index], depth + 1, source, index_path(path, index), out)) {
        return false;
      }
    }
  }
  return true;
}

void parse_role(
    const boost::json::object& object, std::string_view source, std::string_view path, recipe& desc, diagnostics& out) {
  const auto* value = object.if_contains("role");
  if (value == nullptr) {
    return;
  }
  if (!value->is_string()) {
    add_type_error(out, source, child_path(path, "role"), "a string");
    return;
  }
  const std::string_view role = view_of(value->as_string());
  if (role == "intermediate") {
    desc.role = recipe_role::intermediate;
  } else if (role == "terminal") {
    desc.role = recipe_role::terminal;
  } else {
    add_diagnostic(
        out, recipe_errc::invalid_role, source, child_path(path, "role"), "role must be 'intermediate' or 'terminal'");
  }
}

void parse_dependencies(const boost::json::object& object,
                        std::string_view source,
                        std::string_view path,
                        std::string_view recipe_uri,
                        recipe& desc,
                        diagnostics& out) {
  const auto* value = object.if_contains("dependencies");
  if (value == nullptr) {
    return;
  }
  if (!value->is_array()) {
    add_type_error(out, source, child_path(path, "dependencies"), "an array");
    return;
  }
  const auto& array = value->as_array();
  if (array.size() > kMaxDependenciesPerRecipe) {
    add_diagnostic(
        out, recipe_errc::too_large, source, child_path(path, "dependencies"), "dependency count exceeds the limit");
    return;
  }
  std::unordered_set<std::string> names;
  const std::string dependencies_path = child_path(path, "dependencies");
  for (std::size_t index = 0; index < array.size(); ++index) {
    const std::string dependency_path = index_path(dependencies_path, index);
    const auto& dependency_value = array[index];
    if (!dependency_value.is_object()) {
      add_type_error(out, source, dependency_path, "an object");
      continue;
    }
    const auto& dependency = dependency_value.as_object();
    report_unknown_keys(dependency, { "name", "uri" }, source, dependency_path, out);

    auto name = required_string(dependency, "name", source, dependency_path, out);
    auto uri_text = required_string(dependency, "uri", source, dependency_path, out);
    if (!name || !uri_text) {
      continue;
    }
    if (name->empty()) {
      add_diagnostic(out,
                     recipe_errc::schema_mismatch,
                     source,
                     child_path(dependency_path, "name"),
                     "dependency name must be non-empty");
      continue;
    }
    if (!names.insert(*name).second) {
      add_diagnostic(out,
                     recipe_errc::duplicate_dependency,
                     source,
                     child_path(dependency_path, "name"),
                     "dependency name is declared more than once");
      continue;
    }
    if (!recipe_uri.empty() && *uri_text == recipe_uri) {
      add_diagnostic(
          out, recipe_errc::invalid_uri, source, child_path(dependency_path, "uri"), "recipe cannot depend on itself");
      continue;
    }
    if (!parse_uri_field(*uri_text, source, child_path(dependency_path, "uri"), out)) {
      continue;
    }
    desc.dependencies.push_back(recipe_dependency{ std::move(*name), std::move(*uri_text) });
  }
}

void parse_producer(
    const boost::json::object& object, std::string_view source, std::string_view path, recipe& desc, diagnostics& out) {
  const auto* value = object.if_contains("producer");
  if (value == nullptr) {
    add_missing(out, source, child_path(path, "producer"), "producer");
    return;
  }
  if (!value->is_object()) {
    add_type_error(out, source, child_path(path, "producer"), "an object");
    return;
  }
  const auto& producer = value->as_object();
  const std::string producer_path = child_path(path, "producer");
  report_unknown_keys(producer, { "id", "version", "params" }, source, producer_path, out);

  if (auto id = required_string(producer, "id", source, producer_path, out)) {
    if (id->empty()) {
      add_diagnostic(
          out, recipe_errc::schema_mismatch, source, child_path(producer_path, "id"), "producer id must be non-empty");
    } else {
      desc.producer.id = std::move(*id);
    }
  }

  if (const auto* version = producer.if_contains("version")) {
    desc.producer.version = parse_version(*version, source, child_path(producer_path, "version"), out);
  }

  if (const auto* params = producer.if_contains("params")) {
    if (!params->is_object()) {
      add_diagnostic(out,
                     recipe_errc::invalid_params,
                     source,
                     child_path(producer_path, "params"),
                     "producer params must be an object");
    } else {
      desc.producer.params = producer_params::from_source(recipe_format::json, boost::json::serialize(*params));
    }
  }
}

void parse_recipe(const boost::json::value& value,
                  std::size_t index,
                  std::string_view source,
                  std::unordered_set<std::string>& recipe_uris,
                  diagnostics& out,
                  std::vector<recipe>& descriptions) {
  const std::string path = index_path("/recipes", index);
  if (!value.is_object()) {
    add_type_error(out, source, path, "an object");
    return;
  }
  const auto& object = value.as_object();
  report_unknown_keys(object, { "uri", "role", "dependencies", "producer" }, source, path, out);

  recipe desc;
  if (auto uri_text = required_string(object, "uri", source, path, out)) {
    if (auto parsed = parse_uri_field(*uri_text, source, child_path(path, "uri"), out)) {
      desc.kind = parsed->kind();
    }
    desc.uri_text = *uri_text;
    if (!recipe_uris.insert(*uri_text).second) {
      add_diagnostic(
          out, recipe_errc::duplicate_recipe, source, child_path(path, "uri"), "recipe URI is declared more than once");
    }
  }

  parse_role(object, source, path, desc, out);
  parse_dependencies(object, source, path, desc.uri_text, desc, out);
  parse_producer(object, source, path, desc, out);
  descriptions.push_back(std::move(desc));
}

[[nodiscard]] recipe_import_result parse_document(std::string_view text, std::string_view source_id) {
  diagnostics out;
  if (text.size() > kMaxConfigBytes) {
    add_diagnostic(out, recipe_errc::too_large, source_id, "", "recipe document exceeds the size limit");
    return std::unexpected(std::move(out));
  }

  // Boost.JSON collapses duplicate object keys to the last value, so a
  // duplicate-key rejection pass cannot run on the parsed DOM.
  // TODO(recipe-import): add a SAX/duplicate-key check if the recipe schema must
  // reject duplicate keys instead of accepting the last value.
  std::error_code parse_error;
  const auto document = boost::json::parse(text, parse_error);
  if (parse_error) {
    add_diagnostic(out, recipe_errc::syntax_error, source_id, "", parse_error.message());
    return std::unexpected(std::move(out));
  }

  if (!validate_depth(document, 0, source_id, "", out)) {
    return std::unexpected(std::move(out));
  }
  if (!document.is_object()) {
    add_diagnostic(out, recipe_errc::schema_mismatch, source_id, "", "root must be an object");
    return std::unexpected(std::move(out));
  }

  const auto& root = document.as_object();
  report_unknown_keys(root, { "schema", "recipes" }, source_id, "", out);

  const auto* schema = root.if_contains("schema");
  if (schema == nullptr) {
    add_missing(out, source_id, "/schema", "schema");
  } else if (!schema->is_int64() || schema->as_int64() != 1) {
    add_diagnostic(out, recipe_errc::schema_mismatch, source_id, "/schema", "schema must be 1");
  }

  const auto* recipes = root.if_contains("recipes");
  if (recipes == nullptr) {
    add_missing(out, source_id, "/recipes", "recipes");
    return std::unexpected(std::move(out));
  }
  if (!recipes->is_array()) {
    add_type_error(out, source_id, "/recipes", "an array");
    return std::unexpected(std::move(out));
  }

  const auto& array = recipes->as_array();
  if (array.size() > kMaxRecipes) {
    add_diagnostic(out, recipe_errc::too_large, source_id, "/recipes", "recipe count exceeds the limit");
    return std::unexpected(std::move(out));
  }

  std::vector<recipe> descriptions;
  descriptions.reserve(array.size());
  std::unordered_set<std::string> recipe_uris;
  for (std::size_t index = 0; index < array.size(); ++index) {
    parse_recipe(array[index], index, source_id, recipe_uris, out, descriptions);
  }

  if (!out.empty()) {
    return std::unexpected(std::move(out));
  }
  return descriptions;
}

} // namespace

recipe_import_result parse_recipe_json(std::string_view text, std::string source_id) {
  return parse_document(text, source_id);
}

recipe_import_result parse_recipe_json(std::istream& stream, std::string source_id) {
  if (!stream) {
    diagnostics out;
    add_diagnostic(out, recipe_errc::io_error, source_id, "", "stream is not readable");
    return std::unexpected(std::move(out));
  }

  std::string text;
  char buffer[4096];
  while (stream) {
    stream.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
    const std::streamsize count = stream.gcount();
    if (count <= 0) {
      break;
    }
    if (text.size() + static_cast<std::size_t>(count) > kMaxConfigBytes) {
      diagnostics out;
      add_diagnostic(out, recipe_errc::too_large, source_id, "", "recipe document exceeds the size limit");
      return std::unexpected(std::move(out));
    }
    text.append(buffer, static_cast<std::size_t>(count));
  }

  if (stream.bad()) {
    diagnostics out;
    add_diagnostic(out, recipe_errc::io_error, source_id, "", "stream read failed");
    return std::unexpected(std::move(out));
  }
  return parse_document(text, source_id);
}

recipe_import_result parse_recipe_json_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    diagnostics out;
    add_diagnostic(out, recipe_errc::io_error, path.string(), "", "could not open recipe file");
    return std::unexpected(std::move(out));
  }
  return parse_recipe_json(file, path.string());
}

} // namespace desc
} // namespace resource
} // namespace cyberverse
