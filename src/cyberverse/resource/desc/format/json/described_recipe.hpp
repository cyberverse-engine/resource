/**
 * @file described_recipe.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Boost.Describe metadata for recipe JSON conversion
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <vector>

#include <boost/describe.hpp>

#include "cyberverse/resource/desc/recipe.hpp"

namespace cyberverse {
namespace resource {
namespace desc {

BOOST_DESCRIBE_STRUCT(recipe_dependency, (), (uri))
BOOST_DESCRIBE_STRUCT(producer, (), (id, version, params))
BOOST_DESCRIBE_STRUCT(recipe, (), (uri, role, dependencies, producer))
BOOST_DESCRIBE_ENUM(recipe_role, intermediate, terminal)

/**
 * @brief Root object of a JSON recipe document.
 *
 * This type exists only to let the JSON adapter decode the root object through
 * Boost.JSON's described-class conversion, like `recipe`. It is not part of the
 * resource public model and is not included by `recipe_json.hpp`.
 */
struct json_recipe_document {
  /** @brief Wire schema version */
  std::uint32_t schema = 0;

  /** @brief Recipes carried by the document; order is preserved */
  std::vector<recipe> recipes;
};

BOOST_DESCRIBE_STRUCT(json_recipe_document, (), (schema, recipes))

} // namespace desc
} // namespace resource
} // namespace cyberverse
