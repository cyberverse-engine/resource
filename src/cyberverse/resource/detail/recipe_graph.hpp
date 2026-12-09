/**
 * @file recipe_graph.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Recipe graph facade over the shared node-management base
 * @version 0.2
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include "cyberverse/resource/detail/recipe_graph_base.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Internal recipe graph with URI-keyed nodes and dependency edges.
 *
 * The complete API currently lives in `detail::recipe_graph_base`: node
 * insertion, URI lookup, edge insertion/removal with cycle rejection,
 * dependency-closure extraction, candidate subgraph merging, and the
 * size/edge-count observers. Node erasure is still declared only.
 *
 * `recipe_graph` and `recipe_sub_graph` are intentionally equivalent in this
 * stage; the two internal types exist so the main graph and candidate
 * subgraphs can diverge later without changing call sites.
 *
 * Revisions and content hashes are deliberately absent. The graph is not
 * synchronized and is not copyable or movable.
 */
class recipe_graph : public recipe_graph_base {
public:
  recipe_graph() = default;

  recipe_graph(const recipe_graph&) = delete;
  recipe_graph(recipe_graph&&) = delete;
  recipe_graph& operator=(const recipe_graph&) = delete;
  recipe_graph& operator=(recipe_graph&&) = delete;
  ~recipe_graph() = default;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
