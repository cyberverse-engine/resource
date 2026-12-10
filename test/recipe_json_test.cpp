/**
 * @file recipe_json_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Tests for the JSON recipe configuration importer
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cyberverse/resource/desc/format/json/recipe_json.hpp"
#include "cyberverse/resource/kind.hpp"

namespace {

using cyberverse::resource::kind;
using cyberverse::resource::desc::make_error_code;
using cyberverse::resource::desc::parse_recipe_json;
using cyberverse::resource::desc::parse_recipe_json_file;
using cyberverse::resource::desc::recipe;
using cyberverse::resource::desc::recipe_diagnostic;
using cyberverse::resource::desc::recipe_errc;
using cyberverse::resource::desc::recipe_import_result;
using cyberverse::resource::desc::recipe_role;

constexpr std::string_view valid_json = R"({
  "schema": 1,
  "recipes": [
    {
      "uri": "@script/cyberverse-engine/json_source",
      "role": "intermediate",
      "producer": { "id": "script.source", "version": 2, "params": { "length": 4 } }
    },
    {
      "uri": "@binary/cyberverse-engine/json_pack",
      "role": "terminal",
      "dependencies": [
        { "name": "source", "uri": "@script/cyberverse-engine/json_source" }
      ],
      "producer": { "id": "binary.pack", "params": { "factor": 3 } }
    }
  ]
})";

[[nodiscard]] bool has_code(const std::vector<recipe_diagnostic>& diagnostics, recipe_errc code) {
  return std::any_of(diagnostics.begin(), diagnostics.end(), [code](const recipe_diagnostic& diagnostic) {
    return diagnostic.code == make_error_code(code);
  });
}

[[nodiscard]] recipe_import_result require_failure(std::string_view text) {
  auto result = parse_recipe_json(text, "test");
  REQUIRE_FALSE(result.has_value());
  return result;
}

} // namespace

TEST_CASE("recipe_json parses a valid configuration", "[resource][recipe_json]") {
  auto result = parse_recipe_json(valid_json, "valid.json");
  REQUIRE(result.has_value());
  const auto& descriptions = *result;
  REQUIRE(descriptions.size() == 2);

  const recipe& source = descriptions[0];
  REQUIRE(source.uri_text == "@script/cyberverse-engine/json_source");
  REQUIRE(source.kind == kind::script);
  REQUIRE(source.role == recipe_role::intermediate);
  REQUIRE(source.dependencies.empty());
  REQUIRE(source.producer.id == "script.source");
  REQUIRE(source.producer.version == 2);
  REQUIRE(source.producer.params.state() == cyberverse::resource::desc::producer_params::value_state::source);

  const recipe& pack = descriptions[1];
  REQUIRE(pack.uri_text == "@binary/cyberverse-engine/json_pack");
  REQUIRE(pack.kind == kind::binary);
  REQUIRE(pack.role == recipe_role::terminal);
  REQUIRE(pack.dependencies.size() == 1);
  REQUIRE(pack.dependencies[0].name == "source");
  REQUIRE(pack.dependencies[0].uri == "@script/cyberverse-engine/json_source");
  REQUIRE(pack.producer.id == "binary.pack");
  REQUIRE(pack.producer.version == 1);
  REQUIRE(pack.producer.params.state() == cyberverse::resource::desc::producer_params::value_state::source);
}

TEST_CASE("recipe_json parses from a stream", "[resource][recipe_json]") {
  std::istringstream stream{ std::string{ valid_json } };
  auto result = parse_recipe_json(stream, "stream.json");
  REQUIRE(result.has_value());
  REQUIRE(result->size() == 2);
}

TEST_CASE("recipe_json parses from a file", "[resource][recipe_json]") {
  const auto name = std::string{ "cyberverse_recipe_json_test_" } +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json";
  const auto path = std::filesystem::temp_directory_path() / name;
  {
    std::ofstream file(path, std::ios::binary);
    REQUIRE(file);
    file << valid_json;
  }

  auto result = parse_recipe_json_file(path);
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  REQUIRE(result.has_value());
  REQUIRE(result->size() == 2);
}

TEST_CASE("recipe_json reports syntax and schema errors", "[resource][recipe_json]") {
  {
    auto result = require_failure("{");
    REQUIRE(has_code(result.error(), recipe_errc::syntax_error));
  }
  {
    auto result = require_failure(R"({"schema":2,"recipes":[]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(R"({"recipes":[]})");
    REQUIRE(has_code(result.error(), recipe_errc::missing_field));
  }
  {
    auto result = require_failure(R"({"schema":1,"recipes":{}})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
}

TEST_CASE("recipe_json reports recipe field errors", "[resource][recipe_json]") {
  {
    auto result = require_failure(R"({"schema":1,"recipes":[{"producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::missing_field));
  }
  {
    auto result = require_failure(R"({"schema":1,"recipes":[{"uri":"not-a-uri","producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::invalid_uri));
  }
  {
    auto result =
        require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"root","producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::invalid_role));
  }
  {
    auto result =
        require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","unknown":true,"producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::unknown_field));
  }
  {
    auto result = require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","producer":{"id":""}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result =
        require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","producer":{"id":"x","params":[]}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::invalid_params));
  }
}

TEST_CASE("recipe_json reports duplicate and self-dependency errors", "[resource][recipe_json]") {
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","producer":{"id":"x"}},{"uri":"@script/x/y","producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::duplicate_recipe));
  }
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","dependencies":[{"name":"a","uri":"@image/x/z"},{"name":"a","uri":"@image/x/w"}],"producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::duplicate_dependency));
  }
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","dependencies":[{"name":"a","uri":"@script/x/y"}],"producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::invalid_uri));
  }
}

TEST_CASE("recipe_json reports file errors", "[resource][recipe_json]") {
  auto result = parse_recipe_json_file("/tmp/cyberverse_recipe_json_missing_file.json");
  REQUIRE_FALSE(result.has_value());
  REQUIRE(has_code(result.error(), recipe_errc::io_error));
}
