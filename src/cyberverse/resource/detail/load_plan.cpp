/**
 * @file load_plan.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the immutable load-plan validation
 * @version 0.1
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_plan.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

load_plan::load_plan(std::unique_ptr<const recipe_graph> sub_graph,
                     uri_set dirty_nodes,
                     uri_set load_nodes,
                     input_map materialized_inputs,
                     std::vector<uri> load_order)
    : sub_graph_(std::move(sub_graph))
    , dirty_nodes_(std::move(dirty_nodes))
    , load_nodes_(std::move(load_nodes))
    , materialized_inputs_(std::move(materialized_inputs))
    , load_order_(std::move(load_order)) {
  if (!sub_graph_) {
    throw std::invalid_argument("load_plan requires a subgraph");
  }

  for (uri target : dirty_nodes_) {
    if (!load_nodes_.contains(target)) {
      throw std::invalid_argument("load_plan: dirty node is not a load node");
    }
  }
  for (uri target : load_nodes_) {
    if (sub_graph_->find(target) == nullptr) {
      throw std::invalid_argument("load_plan: load node is missing from the subgraph");
    }
  }

  if (load_order_.size() != load_nodes_.size()) {
    throw std::invalid_argument("load_plan: load order size does not match load nodes");
  }
  std::unordered_map<uri, std::size_t> positions;
  positions.reserve(load_order_.size());
  for (std::size_t index = 0; index < load_order_.size(); ++index) {
    const uri target = load_order_[index];
    if (!load_nodes_.contains(target) || !positions.emplace(target, index).second) {
      throw std::invalid_argument("load_plan: load order does not match load nodes");
    }
  }

  for (const auto& [target, value] : materialized_inputs_) {
    if (!value) {
      throw std::invalid_argument("load_plan: materialized input is null");
    }
    if (sub_graph_->find(target) == nullptr || load_nodes_.contains(target)) {
      throw std::invalid_argument("load_plan: materialized input is not a read-only subgraph node");
    }
  }

  // Commit applies the whole subgraph, so every node must carry complete
  // content. A read-only closure node cannot have a null definition.
  sub_graph_->for_each_node([&](const recipe_node& node) {
    const std::shared_ptr<const recipe_definition> definition = node.definition();
    if (!definition) {
      throw std::invalid_argument("load_plan: subgraph node has no definition");
    }
    if (definition->uri() != node.uri() || definition->kind() != node.uri().kind() ||
        definition->producer() == nullptr || definition->producer_desc().id.empty()) {
      throw std::invalid_argument("load_plan: subgraph node has an invalid definition");
    }
    if (definition->dependencies().size() != node.dependencies().size()) {
      throw std::invalid_argument("load_plan: definition dependencies do not match node adjacency");
    }

    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      const auto adjacency = node.dependencies().find(dependency.name);
      if (adjacency == node.dependencies().end() || adjacency->second == nullptr ||
          adjacency->second->uri() != dependency.uri) {
        throw std::invalid_argument("load_plan: definition dependencies do not match node adjacency");
      }
    }

    for (const auto& [name, dependency_node] : node.dependencies()) {
      if (dependency_node == nullptr || sub_graph_->find(dependency_node->uri()) != dependency_node) {
        throw std::invalid_argument("load_plan: dependency is not part of the subgraph");
      }
      const bool found = std::any_of(definition->dependencies().begin(),
                                     definition->dependencies().end(),
                                     [&](const recipe_definition::dependency_type& dependency) {
                                       return dependency.name == name && dependency.uri == dependency_node->uri();
                                     });
      if (!found) {
        throw std::invalid_argument("load_plan: definition dependencies do not match node adjacency");
      }
    }
  });

  for (uri target : load_order_) {
    const recipe_node* node = sub_graph_->find(target);
    assert(node != nullptr);
    const std::size_t position = positions.at(target);
    for (const auto& [name, dependency_node] : node->dependencies()) {
      (void)name;
      if (load_nodes_.contains(dependency_node->uri())) {
        const auto dependency_position = positions.find(dependency_node->uri());
        if (dependency_position == positions.end() || dependency_position->second >= position) {
          throw std::invalid_argument("load_plan: load order is not dependency-first");
        }
      } else {
        const auto input = materialized_inputs_.find(dependency_node->uri());
        if (input == materialized_inputs_.end() || !input->second) {
          throw std::invalid_argument("load_plan: missing materialized input");
        }
      }
    }
  }
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
