/**
 * @file recipe_graph.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal recipe graph with URI-keyed nodes and dependency edges
 * @version 0.3
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cassert>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/detail/recipe_node.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

class recipe_definition;

/**
 * @brief Internal recipe graph with URI-keyed nodes and dependency edges.
 *
 * This type owns a URI-keyed set of stable-address `recipe_node` objects and
 * maintains the symmetric named dependency/dependent adjacency between them.
 * Every dependency edge has a non-empty producer input name, unique within the
 * dependent node. The same type represents the committed graph owned by
 * `manager::state` and an owned candidate snapshot such as the subgraph of a
 * `load_plan`; a snapshot is simply a `const recipe_graph` reached through
 * `std::unique_ptr`, so the type has no subgraph-specific state today.
 *
 * A graph owns a monotonic, graph-local revision. The revision is stamped onto
 * every node written by `merge_sub_graph()` and is advanced by
 * `advance_revision()` after a successful update commit. It is not a content
 * identity and cannot be compared across graphs. Adding or removing an edge
 * outside a merge updates only the adjacency views and `edge_count()`.
 *
 * API stability: node erasure is still declared only. Dependency-closure
 * extraction (`build_sub_graph`) and candidate merging (`merge_sub_graph`) are
 * implemented as graph-level operations.
 *
 * Ownership: the graph owns every node through `std::unique_ptr`; node
 * addresses stay stable for the graph's lifetime because nodes are never moved.
 * Edges store raw `recipe_node*` pointers into that storage. A node can be
 * reached by URI through `find()`/`contains()`, and `dependencies()`/
 * `dependents()` expose the read-only adjacency views. The graph itself is
 * non-copyable and non-movable, so those addresses cannot be invalidated by a
 * graph move; an extracted candidate is returned as a new owned graph.
 *
 * Thread safety: no method is synchronized. A graph, its candidate snapshots,
 * and every node must be used from one thread or serialized externally.
 */
class recipe_graph {
public:
  /** @brief Create an empty graph. */
  recipe_graph() = default;

  recipe_graph(const recipe_graph&) = delete;
  recipe_graph(recipe_graph&&) = delete;
  recipe_graph& operator=(const recipe_graph&) = delete;
  recipe_graph& operator=(recipe_graph&&) = delete;
  ~recipe_graph() = default;

  /**
   * @brief Graph-local revision of the last committed merge.
   *
   * The value starts at `initial_revision`. `merge_sub_graph()` stamps the
   * nodes it writes with `revision() + 1`; `advance_revision()` then moves the
   * graph to that value after a successful update commit. A revision is
   * meaningful only inside this graph.
   *
   * @return Graph revision
   */
  [[nodiscard]] revision_type revision() const noexcept { return revision_; }

  /**
   * @brief Advance the graph revision by one.
   *
   * Called by the update commit after a successful `merge_sub_graph()`.
   * The graph owns no synchronization; the manager state lock serializes it.
   * Do not call this without a preceding successful merge: the next merge would
   * reuse the same stamped value instead of producing a new one.
   */
  void advance_revision() noexcept { ++revision_; }

  /**
   * @brief Find or create the node for @p target.
   *
   * Adding the same URI again returns the already-owned node without changing
   * the graph. A newly created node is stamped with the current graph
   * revision; the graph revision itself is not advanced. The returned address
   * stays stable for the graph's lifetime.
   *
   * @param target URI whose asset the recipe builds; must be valid
   * @return Stable reference to the node for @p target
   *
   * @throw std::bad_alloc When allocating the node or map entry fails
   */
  [[nodiscard]] recipe_node& add_node(uri target) {
    assert(target.is_valid());

    auto node = nodes_.find(target);
    if (node == nodes_.end()) {
      std::unique_ptr<recipe_node> created{ new recipe_node{ target } };
      created->revision_ = revision_;
      node = nodes_.try_emplace(target, std::move(created)).first;
    }
    return *node->second;
  }

  /**
   * @brief Add or find the node for @p target and attach @p definition.
   *
   * When the node does not exist it is created with the definition. When it
   * already exists, only its definition payload is replaced; the node's
   * dependency and dependent edges are left untouched. The created or replaced
   * node is stamped with the current graph revision; the graph revision is not
   * advanced. This is a low-level payload attachment used while building a
   * candidate graph; the commit path is `merge_sub_graph()` plus
   * `advance_revision()`.
   *
   * @param target URI whose asset the definition builds
   * @param definition Immutable recipe content; must be non-null and target
   *        @p target
   * @return Stable reference to the node for @p target
   *
   * @pre @p definition is non-null and `definition->uri() == target`
   * @throw std::bad_alloc When allocating the node or map entry fails
   */
  [[nodiscard]] recipe_node& add_node(uri target, std::shared_ptr<const recipe_definition> definition);

  // TODO(recipe-graph): implement cascade erasure and edge cleanup.
  /**
   * @brief Erase @p target and every node that transitively depends on it.
   *
   * All direct and indirect dependents are removed as a cascade because their
   * input would no longer exist. Every edge touching a removed node is removed
   * from the surviving adjacency views. A missing @p target is a no-op.
   *
   * @param target URI whose node and transitive dependents are erased
   *
   * @note Declared for API stabilization only; this method is not defined in
   *       this stage and must not be called yet.
   */
  void erase_node(uri target);

  // TODO(recipe-graph): implement batch cascade erasure over the union.
  /**
   * @brief Erase every node in @p targets and their transitive dependents.
   *
   * The batch is the union of the per-URI cascades; duplicate URIs and missing
   * URIs are ignored. Surviving adjacency views contain no edge to a removed
   * node.
   *
   * @param targets URIs whose nodes and transitive dependents are erased
   *
   * @note Declared for API stabilization only; this method is not defined in
   *       this stage and must not be called yet.
   */
  void erase_node(std::span<const uri> targets);

  /**
   * @brief Whether a node exists for @p target.
   *
   * @param target URI to query
   * @return True when the node is owned by this graph
   */
  [[nodiscard]] bool contains(uri target) const noexcept { return nodes_.contains(target); }

  /**
   * @brief Look up the node for @p target.
   *
   * @param target URI to look up
   * @return Node pointer, or null when @p target is not in the graph
   */
  [[nodiscard]] recipe_node* find(uri target) noexcept {
    auto node = nodes_.find(target);
    return node == nodes_.end() ? nullptr : node->second.get();
  }

  /**
   * @brief Look up the node for @p target.
   *
   * @param target URI to look up
   * @return Node pointer, or null when @p target is not in the graph
   */
  [[nodiscard]] const recipe_node* find(uri target) const noexcept {
    auto node = nodes_.find(target);
    return node == nodes_.end() ? nullptr : node->second.get();
  }

  /**
   * @brief Add the directed dependency edge `dependent -[name]-> dependency`.
   *
   * Both nodes must already exist in this graph. The edge means "the recipe of
   * @p dependent consumes the recipe of @p dependency as input @p name".
   * Success updates both adjacency views and increments `edge_count()`. It does
   * not change node or graph revisions; only `merge_sub_graph()` plus
   * `advance_revision()` does.
   *
   * Returns false without changing the graph when either URI is missing, the
   * name is empty, the dependent already has an edge with that name, the
   * dependent already depends on that same dependency node under any name, both
   * URIs name the same node, or the edge would create a cycle. The graph is a
   * DAG by construction.
   *
   * @param dependent URI of the consuming node
   * @param name Non-empty producer input name; unique within @p dependent
   * @param dependency URI of the node used as an input
   * @return True when a new edge was added
   *
   * @throw std::bad_alloc When allocating an adjacency entry fails; the graph is
   *        unchanged in that case
   */
  [[nodiscard]] bool add_dependency(uri dependent, std::string name, uri dependency);

  /**
   * @brief Remove the named dependency edge `dependent -[name]-> dependency`.
   *
   * Returns false without changing the graph when either URI is missing or the
   * named edge does not exist. Success updates both adjacency views and
   * decrements `edge_count()`.
   *
   * @param dependent URI of the dependent side
   * @param name Producer input name of the edge
   * @return True when an edge was removed
   */
  [[nodiscard]] bool remove_dependency(uri dependent, std::string_view name);

  /**
   * @brief Remove the unique dependency edge to @p dependency.
   *
   * This convenience overload finds the single named edge from @p dependent to
   * @p dependency. Because a dependent cannot depend on the same node under two
   * names in this stage, the edge is unambiguous.
   *
   * @param dependent URI of the dependent side
   * @param dependency URI of the dependency side
   * @return True when an edge was removed
   */
  [[nodiscard]] bool remove_dependency(uri dependent, uri dependency);

  /**
   * @brief Extract the dependency closure of @p roots into a new owned graph.
   *
   * The result contains every root that exists in this graph plus all of its
   * transitive dependencies, together with the internal dependency edges. A
   * root missing from this graph is ignored. The result is closed: every
   * dependency of a copied node is also copied.
   *
   * The returned graph is a separate object owned by the caller, so it never
   * aliases the node storage of the source graph. It starts at
   * `initial_revision`; revisions of the source graph and its nodes are **not**
   * copied. `load_plan` stores it as a `unique_ptr<const recipe_graph>`
   * snapshot, and a later merge assigns revisions from the target graph.
   *
   * @param roots URIs that must be present in the extracted graph
   * @return New owned graph containing the dependency closure; never null
   *
   * @throw std::bad_alloc When allocating the result or its nodes fails
   */
  [[nodiscard]] std::unique_ptr<recipe_graph> build_sub_graph(std::span<const uri> roots) const;

  /**
   * @brief Merge @p other into this graph, overwriting same-URI nodes.
   *
   * Nodes from @p other are inserted. For a URI that already exists, the old
   * node's outgoing dependencies are discarded and the old node's existing
   * dependents are preserved (they now point at the new node); the incoming
   * node's dependencies are installed. Dependencies missing from this graph are
   * created on demand. If the resulting graph would contain a cycle, the whole
   * merge is rejected with no change and false is returned. @p other is not
   * consumed. Merging a graph into itself is a no-op that returns true.
   *
   * Revision assignment: every source node and every node created by this merge
   * is stamped with `revision() + 1`; target-only nodes keep their old revision.
   * Source-graph revisions are ignored. The graph revision itself is not
   * advanced here; the update commit calls `advance_revision()` after a
   * successful merge. A revision therefore records the last graph write of a
   * node, not a semantic content diff.
   *
   * @param other Candidate graph to merge; normally a plan snapshot
   * @return True when the merge was applied; false when it was rejected
   *
   * @note The cycle check is performed before any mutation. Allocation failure
   *       during application currently provides only basic exception safety;
   *       see the commit transaction TODO in `load_coordinator::commit_plan`.
   */
  [[nodiscard]] bool merge_sub_graph(const recipe_graph& other);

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
   * @brief Visit every node in the graph.
   *
   * Iteration order is unspecified and visitors must not mutate the graph.
   * The visitor receives a const reference to each node; the graph's lock, if
   * any, must be held by the caller.
   *
   * @tparam Visitor Callable accepting `const recipe_node&`
   * @param visitor Visitor invoked once per node
   */
  template <typename Visitor>
  void for_each_node(Visitor&& visitor) const {
    for (const auto& entry : nodes_) {
      visitor(*entry.second);
    }
  }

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

  /** @brief Stable-address recipe nodes keyed by asset URI. */
  std::unordered_map<uri, std::unique_ptr<recipe_node>> nodes_;

  /** @brief Number of directed dependency edges. */
  std::size_t edge_count_ = 0;

  /** @brief Graph-local revision of the last committed merge. */
  revision_type revision_ = initial_revision;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
