/**
 * @file recipe_json_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Tests for the JSON recipe configuration importer
 * @version 0.5
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <boost/json.hpp>

#include "cyberverse/resource/desc/format/json/described_json.hpp"
#include "cyberverse/resource/desc/format/json/recipe_json.hpp"

namespace {

using cyberverse::resource::desc::make_error_code;
using cyberverse::resource::desc::parse_recipe_json;
using cyberverse::resource::desc::parse_recipe_json_file;
using cyberverse::resource::desc::producer_params;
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
      "dependencies": {
        "source": { "uri": "@script/cyberverse-engine/json_source" }
      },
      "producer": { "id": "binary.pack", "version": 1, "params": { "factor": 3 } }
    }
  ]
})";

[[nodiscard]] bool has_code(const std::vector<recipe_diagnostic>& diagnostics, recipe_errc code) {
  for (const recipe_diagnostic& diagnostic : diagnostics) {
    if (diagnostic.code == make_error_code(code)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] recipe_import_result require_failure(std::string_view text) {
  auto result = parse_recipe_json(text, "test");
  REQUIRE_FALSE(result.has_value());
  return result;
}

} // namespace

TEST_CASE("recipe_json decodes a valid configuration", "[resource][recipe_json]") {
  auto result = parse_recipe_json(valid_json, "valid.json");
  REQUIRE(result.has_value());
  const auto& descriptions = *result;
  REQUIRE(descriptions.size() == 2);

  const recipe& source = descriptions[0];
  REQUIRE(source.uri == "@script/cyberverse-engine/json_source");
  REQUIRE(source.role == recipe_role::intermediate);
  REQUIRE_FALSE(source.dependencies.has_value());
  REQUIRE(source.producer.id == "script.source");
  REQUIRE(source.producer.version == 2);
  REQUIRE(source.producer.params.has_value());
  REQUIRE(source.producer.params->state() == producer_params::value_state::source);

  const recipe& pack = descriptions[1];
  REQUIRE(pack.uri == "@binary/cyberverse-engine/json_pack");
  REQUIRE(pack.role == recipe_role::terminal);
  REQUIRE(pack.dependencies.has_value());
  REQUIRE(pack.dependencies->size() == 1);
  REQUIRE(pack.dependencies->at("source").uri == "@script/cyberverse-engine/json_source");
  REQUIRE(pack.producer.id == "binary.pack");
  REQUIRE(pack.producer.version == 1);
  REQUIRE(pack.producer.params.has_value());
  REQUIRE(pack.producer.params->state() == producer_params::value_state::source);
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

TEST_CASE("recipe_json reports syntax and root schema errors", "[resource][recipe_json]") {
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
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(R"({"schema":1})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(R"({"schema":1,"recipes":{}})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
}

TEST_CASE("recipe_json reports required-field and type errors", "[resource][recipe_json]") {
  {
    auto result = require_failure(R"({"schema":1,"recipes":[{"uri":1}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    // uri is required.
    auto result =
        require_failure(R"({"schema":1,"recipes":[{"role":"intermediate","producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    // role is required by the built-in described-class decoder.
    auto result =
        require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    // producer is required.
    auto result = require_failure(R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"intermediate"}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    // producer.version is required.
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"intermediate","producer":{"id":"x"}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"root","producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"intermediate","dependencies":[],"producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"intermediate","dependencies":{"a":"@image/x/z"},"producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
  {
    // dependency.uri is required.
    auto result = require_failure(
        R"({"schema":1,"recipes":[{"uri":"@script/x/y","role":"intermediate","dependencies":{"a":{}},"producer":{"id":"x","version":1}}]})");
    REQUIRE(has_code(result.error(), recipe_errc::schema_mismatch));
  }
}

TEST_CASE("recipe_json is a structural decoder only", "[resource][recipe_json]") {
  const auto result = parse_recipe_json(
      R"({"schema":1,"recipes":[{"uri":"not-a-uri","unknown":true,"role":"intermediate","dependencies":{"":{"uri":""},"self":{"uri":"not-a-uri"}},"producer":{"id":"","version":1,"params":[]}}]})",
      "structural.json");
  REQUIRE(result.has_value());
  REQUIRE(result->size() == 1);
  const recipe& description = result->front();
  REQUIRE(description.uri == "not-a-uri");
  REQUIRE(description.role == recipe_role::intermediate);
  REQUIRE(description.dependencies.has_value());
  REQUIRE(description.dependencies->size() == 2);
  REQUIRE(description.dependencies->at("").uri.empty());
  REQUIRE(description.dependencies->at("self").uri == "not-a-uri");
  REQUIRE(description.producer.id.empty());
  REQUIRE(description.producer.version == 1);
  REQUIRE(description.producer.params.has_value());
  REQUIRE(description.producer.params->state() == producer_params::value_state::source);
}

TEST_CASE("recipe_json keeps optional fields at their defaults", "[resource][recipe_json]") {
  auto result = parse_recipe_json(
      R"({"schema":1,"recipes":[{"uri":"@script/cyberverse-engine/defaults","role":"intermediate","producer":{"id":"script.source","version":1}}]})",
      "defaults.json");
  REQUIRE(result.has_value());
  REQUIRE(result->size() == 1);
  const recipe& description = result->front();
  REQUIRE(description.uri == "@script/cyberverse-engine/defaults");
  REQUIRE(description.role == recipe_role::intermediate);
  REQUIRE_FALSE(description.dependencies.has_value());
  REQUIRE(description.producer.id == "script.source");
  REQUIRE(description.producer.version == 1);
  REQUIRE_FALSE(description.producer.params.has_value());
}

TEST_CASE("recipe_json encode and decode round-trip", "[resource][recipe_json]") {
  auto result = parse_recipe_json(valid_json, "roundtrip.json");
  REQUIRE(result.has_value());
  const recipe& original = result->at(1);

  const boost::json::value encoded = boost::json::value_from(original);
  REQUIRE(encoded.is_object());
  const auto& object = encoded.as_object();
  REQUIRE(object.at("uri").as_string() == "@binary/cyberverse-engine/json_pack");
  REQUIRE(object.find("kind") == object.end());
  REQUIRE(object.at("role").as_string() == "terminal");
  REQUIRE(object.at("dependencies").as_object().at("source").as_object().at("uri").as_string() ==
          "@script/cyberverse-engine/json_source");
  REQUIRE(object.at("producer").as_object().at("id").as_string() == "binary.pack");
  REQUIRE(object.at("producer").as_object().at("params").as_object().at("factor").as_int64() == 3);

  const recipe decoded = boost::json::value_to<recipe>(encoded);
  REQUIRE(decoded.uri == original.uri);
  REQUIRE(decoded.role == original.role);
  REQUIRE(decoded.dependencies.has_value());
  REQUIRE(decoded.dependencies->size() == original.dependencies->size());
  REQUIRE(decoded.dependencies->at("source").uri == original.dependencies->at("source").uri);
  REQUIRE(decoded.producer.id == original.producer.id);
  REQUIRE(decoded.producer.version == original.producer.version);
  REQUIRE(decoded.producer.params.has_value());
  REQUIRE(decoded.producer.params->state() == producer_params::value_state::source);
}

TEST_CASE("recipe_json encodes optional producer params as null", "[resource][recipe_json]") {
  const recipe description{
    .uri = "@script/cyberverse-engine/no_params",
    .role = recipe_role::intermediate,
    .dependencies = std::nullopt,
    .producer = cyberverse::resource::desc::producer{ .id = "script.source", .version = 1, .params = std::nullopt },
  };

  const boost::json::value encoded = boost::json::value_from(description);
  REQUIRE(encoded.as_object().at("dependencies").is_null());
  REQUIRE(encoded.as_object().at("producer").as_object().at("params").is_null());

  recipe with_decoded_params = description;
  with_decoded_params.producer.params = producer_params{ 42 };
  CHECK_THROWS_AS(boost::json::value_from(with_decoded_params), std::invalid_argument);
}

TEST_CASE("recipe_json reports file errors", "[resource][recipe_json]") {
  auto result = parse_recipe_json_file("/tmp/cyberverse_recipe_json_missing_file.json");
  REQUIRE_FALSE(result.has_value());
  REQUIRE(has_code(result.error(), recipe_errc::io_error));
}
