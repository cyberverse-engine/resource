/**
 * @file recipe.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of recipe dependency edges and revision propagation
 * @version 0.1
 * @date 2026-12-07
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/recipe.hpp"

#include <cassert>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cyberverse {
namespace resource {

bool recipe_graph::creates_cycle(const recipe_node& dependent, const recipe_node& dependency) const {
  std::unordered_set<const recipe_node*> visited;
  std::vector<const recipe_node*> pending;

  visited.insert(&dependency);
  pending.push_back(&dependency);
  while (!pending.empty()) {
    const recipe_node* current = pending.back();
    pending.pop_back();
    for (recipe_node* next : current->dependencies_) {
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

std::vector<recipe_node*> recipe_graph::transitive_dependents(recipe_node& node) const {
  std::vector<recipe_node*> dependents;
  std::unordered_set<recipe_node*> visited;
  std::vector<recipe_node*> pending;

  // Seed the visited set with the root so a (forbidden) cycle cannot make the
  // traversal push the root into its own dependent list.
  visited.insert(&node);
  pending.push_back(&node);
  while (!pending.empty()) {
    recipe_node* current = pending.back();
    pending.pop_back();
    for (recipe_node* dependent : current->dependents_) {
      if (visited.insert(dependent).second) {
        dependents.push_back(dependent);
        pending.push_back(dependent);
      }
    }
  }
  return dependents;
}

void recipe_graph::bump_revisions(recipe_node& changed, const std::vector<recipe_node*>& dependents) noexcept {
  changed.revision_ = next_revision_++;
  for (recipe_node* dependent : dependents) {
    dependent->revision_ = next_revision_++;
  }
}

bool recipe_graph::add_dependency(recipe_node& dependent, recipe_node& dependency) {
  assert(find(dependent.uri()) == &dependent);
  assert(find(dependency.uri()) == &dependency);

  if (&dependent == &dependency || dependent.dependencies_.contains(&dependency)) {
    return false;
  }
  if (creates_cycle(dependent, dependency)) {
    return false;
  }

  // Collect the affected dependents before mutating the graph. Adding an
  // outgoing dependency does not change who depends on the dependent, so the
  // precomputed set remains correct. If allocation throws, no edge or revision
  // has been touched.
  const std::vector<recipe_node*> affected = transitive_dependents(dependent);

  const auto [dependency_entry, inserted] = dependent.dependencies_.insert(&dependency);
  assert(inserted);
  if (!inserted) {
    return false;
  }

  try {
    const auto [reverse_entry, reverse_inserted] = dependency.dependents_.insert(&dependent);
    (void)reverse_entry;
    assert(reverse_inserted);
    if (!reverse_inserted) {
      dependent.dependencies_.erase(dependency_entry);
      return false;
    }
  } catch (...) {
    // Keep the two adjacency views symmetric if the second insertion fails.
    dependent.dependencies_.erase(dependency_entry);
    throw;
  }

  ++edge_count_;
  bump_revisions(dependent, affected);
  return true;
}

bool recipe_graph::remove_dependency(recipe_node& dependent, recipe_node& dependency) {
  assert(find(dependent.uri()) == &dependent);
  assert(find(dependency.uri()) == &dependency);

  if (!dependent.dependencies_.contains(&dependency)) {
    return false;
  }

  // As in add_dependency(), the affected set is independent of the outgoing
  // edge being removed, and collecting it first keeps the operation strong.
  const std::vector<recipe_node*> affected = transitive_dependents(dependent);

  dependent.dependencies_.erase(&dependency);
  const std::size_t erased = dependency.dependents_.erase(&dependent);
  (void)erased;
  assert(erased == 1);

  --edge_count_;
  bump_revisions(dependent, affected);
  return true;
}

void recipe_graph::update(recipe_node& node) {
  assert(find(node.uri()) == &node);

  // Allocate the affected set before assigning any revision so a failure leaves
  // every revision unchanged.
  const std::vector<recipe_node*> affected = transitive_dependents(node);
  bump_revisions(node, affected);
}

} // namespace resource
} // namespace cyberverse
