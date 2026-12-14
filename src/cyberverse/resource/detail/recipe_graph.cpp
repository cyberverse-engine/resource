/**
 * @file recipe_graph.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the internal recipe graph
 * @version 0.1
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/recipe_graph.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <deque>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/detail/recipe_definition.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

recipe_node& recipe_graph::add_node(uri target, std::shared_ptr<const recipe_definition> definition) {
  assert(target.is_valid());
  assert(definition != nullptr);
  assert(definition->uri() == target);
  assert(definition->kind() == target.kind());

  auto node = nodes_.find(target);
  if (node == nodes_.end()) {
    std::unique_ptr<recipe_node> created{ new recipe_node{ target, std::move(definition) } };
    created->revision_ = revision_;
    node = nodes_.try_emplace(target, std::move(created)).first;
  } else {
    node->second->definition_ = std::move(definition);
    node->second->revision_ = revision_;
  }
  return *node->second;
}

bool recipe_graph::creates_cycle(const recipe_node& dependent, const recipe_node& dependency) const {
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

bool recipe_graph::add_dependency(uri dependent, std::string name, uri dependency) {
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

bool recipe_graph::remove_dependency(uri dependent, std::string_view name) {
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

bool recipe_graph::remove_dependency(uri dependent, uri dependency) {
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

std::unique_ptr<recipe_graph> recipe_graph::build_sub_graph(std::span<const uri> roots) const {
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

  auto result = std::make_unique<recipe_graph>();
  for (const recipe_node* node : closure) {
    if (node->definition()) {
      (void)result->add_node(node->uri(), node->definition());
    } else {
      (void)result->add_node(node->uri());
    }
  }
  for (const recipe_node* node : closure) {
    for (const auto& [name, dependency] : node->dependencies()) {
      if (!result->add_dependency(node->uri(), name, dependency->uri())) {
        throw std::logic_error("recipe_graph: dependency closure edge was rejected");
      }
    }
  }
  return result;
}

bool recipe_graph::merge_sub_graph(const recipe_graph& other) {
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

  // Nodes written by this merge are stamped with the target graph's next
  // revision. Source revisions are deliberately ignored: a revision is only
  // meaningful inside the graph that assigned it.
  const revision_type next_revision = revision_ + 1;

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
      recipe_node& created = add_node(target);
      created.revision_ = next_revision;
    }
  }
  for (const recipe_node* node : source_nodes) {
    for (const auto& [name, dependency] : node->dependencies()) {
      if (!add_dependency(node->uri(), name, dependency->uri())) {
        throw std::logic_error("recipe_graph: prevalidated merge edge was rejected");
      }
    }
  }

  // Stamp after the structural writes so the revision describes a completed
  // merge. A failure above still leaves only the basic exception guarantee; see
  // the commit transaction TODO.
  for (const recipe_node* node : source_nodes) {
    recipe_node* target_node = find(node->uri());
    assert(target_node != nullptr);
    target_node->revision_ = next_revision;
  }
  return true;
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
