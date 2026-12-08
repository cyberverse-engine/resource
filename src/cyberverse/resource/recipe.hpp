/**
 * @file recipe.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Recipe graph with dependency edges and revision-numbered recipe nodes
 * @version 0.2
 * @date 2026-12-07
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cassert>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"

namespace cyberverse {
namespace resource {

/**
 * @brief One URI-keyed recipe node owned by a `recipe_graph`.
 *
 * A node identifies the recipe for one asset URI, carries its current revision,
 * and tracks its unlabeled dependency edges:
 * - `dependencies()` are the nodes this recipe needs as inputs;
 * - `dependents()` are the nodes that use this recipe as an input.
 *
 * An edge connects two nodes of the same graph and has no label/port metadata;
 * the future recipe payload interprets what each dependency means. Nodes are
 * graph-owned and never moved or destroyed before the graph, so the pointers in
 * both sets stay valid for the graph's lifetime.
 *
 * The graph owns nodes and assigns revisions and is the only writer of the
 * dependency sets, so a node cannot be copied, moved, or created directly: its
 * address is stable for the graph's lifetime. The read-only views returned by
 * `dependencies()` and `dependents()` iterate in unspecified order and are
 * invalidated by the next edge insertion/removal or by graph destruction.
 *
 * Thread safety: a node is not synchronized. All access, especially
 * `recipe_graph::update()`, edge mutation, and reads concurrent with them, must
 * be serialized externally.
 */
class recipe_node {
public:
  /** @brief Set of recipe nodes connected by dependency edges. */
  using node_set = std::unordered_set<recipe_node*>;

  recipe_node(const recipe_node&) = delete;
  recipe_node(recipe_node&&) = delete;
  recipe_node& operator=(const recipe_node&) = delete;
  recipe_node& operator=(recipe_node&&) = delete;
  ~recipe_node() = default;

  /**
   * @brief URI whose asset this recipe builds.
   *
   * @return Registered URI identity
   */
  [[nodiscard]] resource::uri uri() const noexcept { return uri_; }

  /**
   * @brief Current revision of this recipe.
   *
   * The value is assigned by the owning graph. It starts at the graph's first
   * revision and increases whenever the graph changes this node or marks it
   * stale through a dependency change.
   *
   * @return Revision value; never `no_revision` for a node owned by a graph
   */
  [[nodiscard]] revision_type revision() const noexcept { return revision_; }

  /**
   * @brief Nodes this recipe depends on.
   *
   * Read-only view; iteration order is unspecified. The view references the
   * node's own storage and is invalidated by the next edge insertion/removal or
   * by graph destruction.
   *
   * @return Dependencies of this node
   */
  [[nodiscard]] const node_set& dependencies() const noexcept { return dependencies_; }

  /**
   * @brief Nodes that depend on this recipe.
   *
   * Read-only view; iteration order is unspecified. The view references the
   * node's own storage and is invalidated by the next edge insertion/removal or
   * by graph destruction.
   *
   * @return Dependents of this node
   */
  [[nodiscard]] const node_set& dependents() const noexcept { return dependents_; }

private:
  friend class recipe_graph;

  /**
   * @brief Create a node with the revision the graph just assigned.
   *
   * @param target URI whose asset this recipe builds
   * @param initial Revision assigned by the graph
   */
  recipe_node(resource::uri target, revision_type initial) noexcept : uri_(target), revision_(initial) {}

  /** @brief URI whose asset this recipe builds. */
  resource::uri uri_;

  /** @brief Current graph-assigned revision. */
  revision_type revision_ = no_revision;

  /** @brief Nodes this recipe depends on; mutated only by `recipe_graph`. */
  node_set dependencies_;

  /** @brief Nodes depending on this recipe; mutated only by `recipe_graph`. */
  node_set dependents_;
};

/**
 * @brief Directed acyclic graph of recipes with graph-wide revisions.
 *
 * The graph owns every `recipe_node` and is the only writer of their revisions
 * and dependency edges. Dependency edges point from a dependent to the node it
 * needs: `add_dependency(a, b)` creates `a -> b` and is invalid if it would make
 * the graph cyclic. Edges carry no label or port metadata; the future recipe
 * payload interprets the dependency by node URI.
 *
 * Revisions: one counter is shared by the whole graph. Allocating a node
 * consumes one value. A successful `update(node)` or edge insertion/removal
 * consumes one value for the directly changed node and one value for every
 * transitive dependent, reached through `dependents()`. This transitive bump is
 * what lets a future update pass invalidate every `asset_data` whose input
 * recipe closure changed. A duplicate edge, a self-edge, a cycle, or removal of
 * a missing edge consumes no revision.
 *
 * Invariants: the edge relation is a DAG; every edge is stored symmetrically in
 * `dependencies_`/`dependents_`; nodes are never removed, so edge endpoints are
 * always valid. `edge_count()` counts directed edges.
 *
 * Exception safety: cycle detection and affected-node collection run before any
 * mutation, and the second adjacency insertion is rolled back if it throws, so a
 * failed `add_dependency`, `remove_dependency`, or `update()` leaves the graph
 * topology, revisions, and revision counter unchanged.
 *
 * Thread safety: the graph is not synchronized. Mutations must be serialized
 * externally with concurrent readers/update passes. The manager owns its graph
 * privately and exposes no recipe registration or query API in this stage.
 */
class recipe_graph {
public:
  /** @brief Create an empty graph whose first allocation receives revision 1. */
  recipe_graph() = default;

  recipe_graph(const recipe_graph&) = delete;
  recipe_graph(recipe_graph&&) = delete;
  recipe_graph& operator=(const recipe_graph&) = delete;
  recipe_graph& operator=(recipe_graph&&) = delete;
  ~recipe_graph() = default;

  /**
   * @brief Find or create the recipe node for @p target.
   *
   * A new node receives the graph's next revision and starts with no dependency
   * edges. Adding the same URI again returns the existing node without consuming
   * a revision; callers that replace the recipe content must call `update()`
   * explicitly.
   *
   * @param target URI whose asset the recipe builds; must be valid
   * @return Stable reference to the node for @p target
   *
   * @throw std::bad_alloc When allocating the node or map entry fails
   */
  [[nodiscard]] recipe_node& add_node(resource::uri target) {
    assert(target.is_valid());

    auto node = nodes_.find(target);
    if (node == nodes_.end()) {
      std::unique_ptr<recipe_node> created{ new recipe_node{ target, next_revision_++ } };
      node = nodes_.try_emplace(target, std::move(created)).first;
    }
    return *node->second;
  }

  /**
   * @brief Look up the recipe node for @p target.
   *
   * @param target URI to look up
   * @return Node pointer, or null when no recipe exists for @p target
   */
  [[nodiscard]] recipe_node* find(resource::uri target) noexcept {
    auto node = nodes_.find(target);
    return node == nodes_.end() ? nullptr : node->second.get();
  }

  /**
   * @brief Look up the recipe node for @p target.
   *
   * @param target URI to look up
   * @return Node pointer, or null when no recipe exists for @p target
   */
  [[nodiscard]] const recipe_node* find(resource::uri target) const noexcept {
    auto node = nodes_.find(target);
    return node == nodes_.end() ? nullptr : node->second.get();
  }

  /**
   * @brief Add the directed dependency edge `dependent -> dependency`.
   *
   * The edge means "the recipe of @p dependent consumes the recipe of
   * @p dependency". Success updates both adjacency views, increments
   * `edge_count()`, and bumps @p dependent plus all transitive dependents.
   *
   * Returns false without changing the graph when the edge already exists, both
   * parameters name the same node, or the edge would create a cycle. The graph
   * is a DAG by construction.
   *
   * @param dependent Node that consumes @p dependency
   * @param dependency Node used as an input by @p dependent
   * @return True when a new edge was added
   *
   * @pre Both nodes belong to this graph (asserted in debug builds)
   *
   * @throw std::bad_alloc When allocation fails; the graph is unchanged
   */
  [[nodiscard]] bool add_dependency(recipe_node& dependent, recipe_node& dependency);

  /**
   * @brief Remove the directed dependency edge `dependent -> dependency`.
   *
   * Success updates both adjacency views, decrements `edge_count()`, and bumps
   * @p dependent plus all transitive dependents. Removing a missing edge returns
   * false without changing the graph or consuming a revision.
   *
   * @param dependent Dependent side of the edge
   * @param dependency Dependency side of the edge
   * @return True when an edge was removed
   *
   * @pre Both nodes belong to this graph (asserted in debug builds)
   *
   * @throw std::bad_alloc When allocating the affected-node set fails; the
   *        graph is unchanged
   */
  [[nodiscard]] bool remove_dependency(recipe_node& dependent, recipe_node& dependency);

  /**
   * @brief Mark @p node as changed and propagate the revision to dependents.
   *
   * The node receives the graph's next revision; every transitive dependent then
   * receives its own new revision. The revision is consumed from the graph-wide
   * counter, not incremented from the node's previous value, so it is never
   * reused by another node. Nodes reachable through several paths are bumped
   * only once.
   *
   * @param node Node to update; it must belong to this graph
   *
   * @pre `find(node.uri()) == &node` (asserted in debug builds)
   *
   * @throw std::bad_alloc When allocating the affected-node set fails; no
   *        revision is assigned in that case
   */
  void update(recipe_node& node);

  /**
   * @brief Number of recipe nodes in the graph.
   *
   * @return Node count
   */
  [[nodiscard]] std::size_t size() const noexcept { return nodes_.size(); }

  /**
   * @brief Number of directed dependency edges in the graph.
   *
   * @return Edge count
   */
  [[nodiscard]] std::size_t edge_count() const noexcept { return edge_count_; }

  /**
   * @brief Revision that the next affected node will receive.
   *
   * A single update or edge mutation may consume several revisions: one for the
   * directly changed node and one per transitive dependent.
   *
   * @return Next graph revision
   */
  [[nodiscard]] revision_type next_revision() const noexcept { return next_revision_; }

private:
  /**
   * @brief Whether adding `dependent -> dependency` would create a cycle.
   *
   * Walks `dependencies()` from @p dependency looking for @p dependent.
   *
   * @param dependent Proposed dependent side
   * @param dependency Proposed dependency side
   * @return True when @p dependency can reach @p dependent through dependencies
   *
   * @throw std::bad_alloc When the traversal set cannot be allocated
   */
  [[nodiscard]] bool creates_cycle(const recipe_node& dependent, const recipe_node& dependency) const;

  /**
   * @brief Collect all transitive dependents of @p node, excluding @p node.
   *
   * Walks `dependents()` breadth/depth first and deduplicates nodes reachable
   * through several paths.
   *
   * @param node Node whose dependents should be collected
   * @return Transitive dependents in unspecified order
   *
   * @throw std::bad_alloc When the traversal structures cannot be allocated
   */
  [[nodiscard]] std::vector<recipe_node*> transitive_dependents(recipe_node& node) const;

  /**
   * @brief Assign fresh revisions to @p changed and then to @p dependents.
   *
   * @param changed Directly changed node; receives the next revision
   * @param dependents Transitive dependents; each receives one unique revision
   */
  void bump_revisions(recipe_node& changed, const std::vector<recipe_node*>& dependents) noexcept;

  /** @brief Stable-address recipe nodes keyed by asset URI. */
  std::unordered_map<resource::uri, std::unique_ptr<recipe_node>> nodes_;

  /** @brief Number of directed dependency edges. */
  std::size_t edge_count_ = 0;

  /** @brief Graph-wide revision counter; the first node receives 1. */
  revision_type next_revision_ = 1;
};

} // namespace resource
} // namespace cyberverse
