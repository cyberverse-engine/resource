/**
 * @file load_claims.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Read/write conflict detection for coordinator admission
 * @version 0.1
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_claims.hpp"

#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/recipe_node.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

load_claims derive_load_claims(const load_plan& plan) {
  load_claims claims;
  plan.sub_graph().for_each_node([&](const recipe_node& node) {
    claims.writes.insert(node.uri());
  });
  for (const auto& [input_uri, data] : plan.materialized_inputs()) {
    (void)data;
    claims.reads.insert(input_uri);
  }
  return claims;
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
