/**
 * @file kind_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource kind tests
 * @version 0.1
 * @date 2026-12-04
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <iterator>
#include <set>
#include <sstream>
#include <string_view>

#include "cyberverse/resource/kind.hpp"

using namespace cyberverse::resource;

TEST_CASE("kind catalog round-trips through canonical names", "[resource][kind]") {
  REQUIRE(kind_count == std::size(all_kinds));

  std::set<std::string_view> names;
  for (kind value : all_kinds) {
    const std::string_view name = to_string(value);
    REQUIRE_FALSE(name.empty());
    REQUIRE(names.insert(name).second);

    const auto parsed = kind_from_string(name);
    REQUIRE(parsed.has_value());
    REQUIRE(*parsed == value);
  }
}

TEST_CASE("kind catalog distinguishes pipeline and binding layout kinds", "[resource][kind]") {
  REQUIRE(kind_from_string("graphics_pipeline") == kind::graphics_pipeline);
  REQUIRE(kind_from_string("compute_pipeline") == kind::compute_pipeline);
  REQUIRE(kind_from_string("shader_binding_layout") == kind::shader_binding_layout);
  REQUIRE(kind::graphics_pipeline != kind::compute_pipeline);
  REQUIRE(static_cast<int>(kind::shader_binding_layout) == 1);
  REQUIRE(static_cast<int>(kind::texture) == 2);
  REQUIRE(is_valid(kind::graphics_pipeline));
  REQUIRE(is_valid(kind::compute_pipeline));
  REQUIRE_FALSE(kind_from_string("pso").has_value());
  REQUIRE_FALSE(kind_from_string("srb").has_value());
}

TEST_CASE("kind catalog reserves no numeric gaps", "[resource][kind]") {
  for (std::size_t index = 0; index < kind_count; ++index) {
    REQUIRE(static_cast<std::size_t>(all_kinds[index]) == index);
  }
  REQUIRE(static_cast<int>(kind::shader_binding_layout) == 1);
}

TEST_CASE("kind validity excludes undefined", "[resource][kind]") {
  REQUIRE_FALSE(is_valid(kind::undefined));
  for (kind value : all_kinds) {
    REQUIRE(is_valid(value) == (value != kind::undefined));
  }
}

TEST_CASE("kind_from_string matches exact lower-case names only", "[resource][kind]") {
  REQUIRE_FALSE(kind_from_string("TEXTURE").has_value());
  REQUIRE_FALSE(kind_from_string("Mesh").has_value());
  REQUIRE_FALSE(kind_from_string("Gpu_Buffer").has_value());
  REQUIRE_FALSE(kind_from_string("CoNfIg").has_value());
  REQUIRE_FALSE(kind_from_string("binding").has_value());
  REQUIRE_FALSE(kind_from_string("buffer").has_value());
  REQUIRE_FALSE(kind_from_string("BINDING").has_value());
}

TEST_CASE("kind_from_string resolves undefined but it is not a resource kind", "[resource][kind]") {
  const auto parsed = kind_from_string("undefined");
  REQUIRE(parsed.has_value());
  REQUIRE(*parsed == kind::undefined);
  REQUIRE_FALSE(is_valid(*parsed));
}

TEST_CASE("kind_from_string rejects unknown names", "[resource][kind]") {
  REQUIRE_FALSE(kind_from_string("").has_value());
  REQUIRE_FALSE(kind_from_string("unknown").has_value());
  REQUIRE_FALSE(kind_from_string("texture ").has_value());
  REQUIRE_FALSE(kind_from_string("cpu-buffer").has_value());
  REQUIRE_FALSE(kind_from_string("pso2").has_value());
}

TEST_CASE("kind writes its canonical name to an ostream", "[resource][kind]") {
  std::ostringstream stream;
  stream << kind::texture << ' ' << kind::gpu_buffer << ' ' << kind::undefined;

  REQUIRE(stream.str() == "texture gpu_buffer undefined");
}
