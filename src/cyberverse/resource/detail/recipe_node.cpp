/**
 * @file recipe_node.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of recipe definitions, graph maintenance, and load plans
 * @version 0.5
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/recipe_graph_base.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/detail/load_plan.hpp"
#include "cyberverse/resource/detail/recipe_definition.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

recipe_definition::recipe_definition(resource::uri target,
                                     resource::kind kind,
                                     recipe_role role,
                                     std::vector<dependency_type> dependencies,
                                     producer_base* producer,
                                     recipe_desc::producer_type producer_desc)
    : target_(target)
    , kind_(kind)
    , role_(role)
    , dependencies_(std::move(dependencies))
    , producer_(producer)
    , producer_desc_(std::move(producer_desc)) {
  assert(target_.is_valid());
  if (producer_ == nullptr) {
    throw std::invalid_argument("recipe_definition: producer is null");
  }
  if (!is_valid(kind_) || kind_ != target_.kind()) {
    throw std::invalid_argument("recipe_definition: kind does not match the target URI");
  }

  std::unordered_set<std::string> names;
  std::unordered_set<resource::uri> uris;
  names.reserve(dependencies_.size());
  uris.reserve(dependencies_.size());
  for (const dependency_type& dependency : dependencies_) {
    assert(dependency.uri.is_valid());
    assert(dependency.uri != target_);
    if (dependency.name.empty()) {
      throw std::invalid_argument("recipe_definition: dependency name is empty");
    }
    if (!names.insert(dependency.name).second) {
      throw std::invalid_argument("recipe_definition: duplicate dependency name");
    }
    if (!uris.insert(dependency.uri).second) {
      throw std::invalid_argument("recipe_definition: duplicate dependency URI");
    }
  }

  std::sort(dependencies_.begin(), dependencies_.end(), [](const dependency_type& lhs, const dependency_type& rhs) {
    return lhs.uri.text() < rhs.uri.text();
  });
}

load_plan::load_plan(std::unique_ptr<const recipe_sub_graph> sub_graph,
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

recipe_node& recipe_graph_base::add_node(uri target, std::shared_ptr<const recipe_definition> definition) {
  assert(target.is_valid());
  assert(definition != nullptr);
  assert(definition->uri() == target);
  assert(definition->kind() == target.kind());

  auto node = nodes_.find(target);
  if (node == nodes_.end()) {
    std::unique_ptr<recipe_node> created{ new recipe_node{ target, std::move(definition) } };
    node = nodes_.try_emplace(target, std::move(created)).first;
  } else {
    node->second->definition_ = std::move(definition);
  }
  return *node->second;
}

bool recipe_graph_base::creates_cycle(const recipe_node& dependent, const recipe_node& dependency) const {
  std::unordered_set<const recipe_node*> visited;
  std::vector<const recipe_node*> pending;

  visited.insert(&dependency);
  pending.push_back(&dependency);
  while (!pending.empty()) {
    const recipe_node* current = pending.back();
    pending.pop_back();
    for (const auto& [name, next] : current->dependencies_) {
      (void)name;
      if (next == &dependent) {
        return true;
      }
      if (visited.insert(next).second) {
        pending.push_back(next);
      }
    }
  }
  return false;
}

bool recipe_graph_base::add_dependency(uri dependent, std::string name, uri dependency) {
  assert(dependent.is_valid());
  assert(dependency.is_valid());

  if (name.empty()) {
    return false;
  }

  recipe_node* dependent_node = find(dependent);
  recipe_node* dependency_node = find(dependency);
  if (dependent_node == nullptr || dependency_node == nullptr) {
    return false;
  }

  if (dependent_node == dependency_node) {
    return false;
  }
  if (dependent_node->dependencies_.contains(name)) {
    return false;
  }
  const bool already_depends = std::any_of(
      dependent_node->dependencies_.begin(), dependent_node->dependencies_.end(), [dependency_node](const auto& entry) {
        return entry.second == dependency_node;
      });
  if (already_depends) {
    return false;
  }
  if (creates_cycle(*dependent_node, *dependency_node)) {
    return false;
  }

  const auto [dependency_entry, inserted] = dependent_node->dependencies_.try_emplace(std::move(name), dependency_node);
  assert(inserted);
  if (!inserted) {
    return false;
  }

  try {
    const auto [reverse_entry, reverse_inserted] = dependency_node->dependents_.insert(dependent_node);
    (void)reverse_entry;
    assert(reverse_inserted);
    if (!reverse_inserted) {
      dependent_node->dependencies_.erase(dependency_entry);
      return false;
    }
  } catch (...) {
    // Keep the two adjacency views symmetric if the second insertion fails.
    dependent_node->dependencies_.erase(dependency_entry);
    throw;
  }

  ++edge_count_;
  return true;
}

bool recipe_graph_base::remove_dependency(uri dependent, std::string_view name) {
  assert(dependent.is_valid());

  recipe_node* dependent_node = find(dependent);
  if (dependent_node == nullptr) {
    return false;
  }

  auto edge = dependent_node->dependencies_.find(name);
  if (edge == dependent_node->dependencies_.end()) {
    return false;
  }

  recipe_node* dependency_node = edge->second;
  dependent_node->dependencies_.erase(edge);
  const std::size_t erased = dependency_node->dependents_.erase(dependent_node);
  (void)erased;
  assert(erased == 1);

  --edge_count_;
  return true;
}

bool recipe_graph_base::remove_dependency(uri dependent, uri dependency) {
  assert(dependent.is_valid());
  assert(dependency.is_valid());

  recipe_node* dependent_node = find(dependent);
  recipe_node* dependency_node = find(dependency);
  if (dependent_node == nullptr || dependency_node == nullptr) {
    return false;
  }

  auto edge = std::find_if(
      dependent_node->dependencies_.begin(), dependent_node->dependencies_.end(), [dependency_node](const auto& entry) {
        return entry.second == dependency_node;
      });
  if (edge == dependent_node->dependencies_.end()) {
    return false;
  }

  dependent_node->dependencies_.erase(edge);
  const std::size_t erased = dependency_node->dependents_.erase(dependent_node);
  (void)erased;
  assert(erased == 1);

  --edge_count_;
  return true;
}

recipe_sub_graph recipe_graph_base::build_sub_graph(std::span<const uri> roots) const {
  std::unordered_set<const recipe_node*> visited;
  std::vector<const recipe_node*> pending;
  std::vector<const recipe_node*> closure;

  for (uri root : roots) {
    const recipe_node* node = find(root);
    if (node != nullptr && visited.insert(node).second) {
      pending.push_back(node);
    }
  }

  // DFS over dependency edges. Dependents are deliberately not followed: the
  // result is the closure required to produce the roots, not the impacted set.
  while (!pending.empty()) {
    const recipe_node* node = pending.back();
    pending.pop_back();
    closure.push_back(node);
    for (const auto& [name, dependency] : node->dependencies()) {
      (void)name;
      if (visited.insert(dependency).second) {
        pending.push_back(dependency);
      }
    }
  }

  recipe_sub_graph result;
  for (const recipe_node* node : closure) {
    if (node->definition()) {
      (void)result.add_node(node->uri(), node->definition());
    } else {
      (void)result.add_node(node->uri());
    }
  }
  for (const recipe_node* node : closure) {
    for (const auto& [name, dependency] : node->dependencies()) {
      if (!result.add_dependency(node->uri(), name, dependency->uri())) {
        throw std::logic_error("recipe_graph_base: dependency closure edge was rejected");
      }
    }
  }
  return result;
}

bool recipe_graph_base::merge_sub_graph(const recipe_sub_graph& other) {
  if (this == &other) {
    return true;
  }

  std::vector<const recipe_node*> source_nodes;
  bool valid_source = true;
  other.for_each_node([&](const recipe_node& node) {
    source_nodes.push_back(&node);
    const std::shared_ptr<const recipe_definition> definition = node.definition();
    if (definition && (definition->uri() != node.uri() || definition->kind() != node.uri().kind())) {
      valid_source = false;
    }
  });
  if (!valid_source) {
    return false;
  }

  // Build the complete post-merge adjacency before mutating anything. Source
  // nodes replace their outgoing edges; target-only nodes keep theirs. Missing
  // dependency nodes are modeled as empty topology-only nodes.
  std::unordered_set<uri> final_nodes;
  std::unordered_map<uri, std::vector<uri>> final_edges;
  final_nodes.reserve(nodes_.size() + source_nodes.size());
  final_edges.reserve(nodes_.size() + source_nodes.size());

  for (const auto& [target, node] : nodes_) {
    final_nodes.insert(target);
    const recipe_node* replacement = other.find(target);
    // A source node with a definition is a candidate replacement. A
    // topology-only source node has no replacement content, so an existing
    // target node keeps its outgoing edges.
    const recipe_node& effective = replacement != nullptr && replacement->definition() ? *replacement : *node;
    std::vector<uri> dependencies;
    dependencies.reserve(effective.dependencies().size());
    for (const auto& [name, dependency] : effective.dependencies()) {
      (void)name;
      dependencies.push_back(dependency->uri());
    }
    final_edges.emplace(target, std::move(dependencies));
  }
  for (const recipe_node* node : source_nodes) {
    if (final_nodes.insert(node->uri()).second) {
      std::vector<uri> dependencies;
      dependencies.reserve(node->dependencies().size());
      for (const auto& [name, dependency] : node->dependencies()) {
        (void)name;
        dependencies.push_back(dependency->uri());
      }
      final_edges.emplace(node->uri(), std::move(dependencies));
    }
  }

  for (const auto& [target, dependencies] : final_edges) {
    (void)target;
    for (uri dependency : dependencies) {
      if (final_nodes.insert(dependency).second) {
        final_edges.emplace(dependency, std::vector<uri>{});
      }
    }
  }

  // Kahn cycle check over the complete final graph. All expected dependencies
  // now have a node entry, so missing nodes cannot hide a cycle.
  std::unordered_map<uri, std::size_t> indegree;
  std::unordered_map<uri, std::vector<uri>> dependents;
  indegree.reserve(final_nodes.size());
  for (uri target : final_nodes) {
    const auto edges = final_edges.find(target);
    indegree.emplace(target, edges == final_edges.end() ? 0 : edges->second.size());
  }
  for (const auto& [target, dependencies] : final_edges) {
    for (uri dependency : dependencies) {
      dependents[dependency].push_back(target);
    }
  }

  std::deque<uri> ready;
  for (const auto& [target, degree] : indegree) {
    if (degree == 0) {
      ready.push_back(target);
    }
  }
  std::size_t processed = 0;
  while (!ready.empty()) {
    const uri target = ready.front();
    ready.pop_front();
    ++processed;
    for (uri dependent : dependents[target]) {
      auto degree = indegree.find(dependent);
      if (degree != indegree.end() && --degree->second == 0) {
        ready.push_back(dependent);
      }
    }
  }
  if (processed != final_nodes.size()) {
    return false;
  }

  // Prevalidation passed. Remove old outgoing edges only for source nodes that
  // carry a definition (actual replacements), then install source definitions
  // and edges. Topology-only source nodes preserve existing target adjacency.
  // Target-only dependents are never touched, so external incoming edges are
  // preserved.
  for (const recipe_node* node : source_nodes) {
    recipe_node* existing = find(node->uri());
    if (existing == nullptr || !node->definition()) {
      continue;
    }
    std::vector<std::string> names;
    names.reserve(existing->dependencies().size());
    for (const auto& [name, dependency] : existing->dependencies()) {
      (void)dependency;
      names.push_back(name);
    }
    for (const std::string& name : names) {
      (void)remove_dependency(node->uri(), name);
    }
  }

  for (const recipe_node* node : source_nodes) {
    if (node->definition()) {
      (void)add_node(node->uri(), node->definition());
    } else if (find(node->uri()) == nullptr) {
      (void)add_node(node->uri());
    }
  }
  for (uri target : final_nodes) {
    if (find(target) == nullptr) {
      (void)add_node(target);
    }
  }
  for (const recipe_node* node : source_nodes) {
    for (const auto& [name, dependency] : node->dependencies()) {
      if (!add_dependency(node->uri(), name, dependency->uri())) {
        throw std::logic_error("recipe_graph_base: prevalidated merge edge was rejected");
      }
    }
  }
  return true;
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
