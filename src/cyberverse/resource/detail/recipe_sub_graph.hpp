/**
 * @file recipe_sub_graph.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Candidate recipe subgraph facade over the shared node-management base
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
 * @brief Internal candidate recipe subgraph with the same node-management API.
 *
 * The complete API currently lives in `detail::recipe_graph_base`: node
 * insertion, URI lookup, edge insertion/removal with cycle rejection, and the
 * size/edge-count observers. Node erasure, subgraph extraction, and subgraph
 * merging are declared on the base for API stabilization but are not
 * implemented in this stage.
 *
 * `recipe_sub_graph` is intentionally equivalent to `recipe_graph` in this
 * stage: candidate subgraphs are built with the same API, including possibly
 * incomplete state; a future stage will add candidate-specific validation.
 * It is movable only so by-value subgraph extraction can return a result, and is
 * never copied. It is not synchronized.
 */
class recipe_sub_graph : public recipe_graph_base {
public:
  recipe_sub_graph() = default;

  recipe_sub_graph(const recipe_sub_graph&) = delete;
  recipe_sub_graph(recipe_sub_graph&&) = default;
  recipe_sub_graph& operator=(const recipe_sub_graph&) = delete;
  recipe_sub_graph& operator=(recipe_sub_graph&&) = delete;
  ~recipe_sub_graph() = default;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
