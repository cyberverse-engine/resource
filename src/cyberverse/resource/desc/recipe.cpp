/**
 * @file recipe.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of recipe description source staging
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/desc/recipe.hpp"

#include <memory>
#include <string>
#include <utility>

namespace cyberverse {
namespace resource {
namespace desc {

producer_params producer_params::from_source(recipe_format format, std::string text) {
  if (text.empty()) {
    return {};
  }

  producer_params params;
  params.format_ = format;
  params.text_ = std::make_shared<const std::string>(std::move(text));
  params.state_ = value_state::source;
  return params;
}

} // namespace desc
} // namespace resource
} // namespace cyberverse
