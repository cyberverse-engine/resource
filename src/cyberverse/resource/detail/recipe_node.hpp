/**
 * @file recipe_node.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief One URI-keyed recipe node with named dependency edges
 * @version 0.5
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

class recipe_definition;
class recipe_graph;

/**
 * @brief One URI-keyed recipe node owned by a recipe graph.
 *
 * A node identifies the recipe for one asset URI and tracks its named
 * dependency edges:
 * - `dependencies()` maps each producer input name to the node it consumes;
 * - `dependents()` are the nodes that use this recipe as an input.
 *
 * A dependency name is exact, case-sensitive, non-empty, and unique within one
 * node. The graph treats the pair `(dependent, name)` as the edge identity; a
 * dependent may not have two edges to the same dependency node in this stage.
 * The name is producer-facing only: dependency URIs remain the graph identity.
 *
 * Nodes are graph-owned and never moved or destroyed before the graph, so the
 * pointers in both adjacency views stay valid for the graph's lifetime.
 *
 * The graph owns nodes and is the only writer of the adjacency views, so a
 * node cannot be copied, moved, or created directly: its address is stable for
 * the graph's lifetime. The read-only views returned by `dependencies()` and
 * `dependents()` iterate in unspecified order and are invalidated by the next
 * edge insertion/removal or by graph destruction.
 *
 * A node may carry an immutable `recipe_definition` describing how its value is
 * built. The definition is a shared, read-only payload: the node owns a
 * `shared_ptr<const recipe_definition>` and the graph may replace it without
 * changing the node's address or adjacency. A node created without a definition
 * has none; nodes that a load plan must evaluate always have one.
 *
 * Each node carries a graph-local `revision()`: the graph stamps it when the
 * node is created or written by `recipe_graph::merge_sub_graph()`. The revision
 * is meaningful only inside the owning graph; comparing revisions of nodes from
 * different graphs is meaningless. It measures the last graph write of the
 * node, not a content identity or a semantic diff.
 *
 * Thread safety: a node is not synchronized. All access, especially edge
 * mutation, must be serialized externally. The revision field follows the same
 * rule: the owning manager graph updates it under its state lock.
 */
class recipe_node {
public:
  /** @brief Transparent hash for dependency-name lookup. */
  struct name_hash {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
      return std::hash<std::string_view>{}(value);
    }
  };

  /** @brief Transparent equality for dependency-name lookup. */
  struct name_equal {
    using is_transparent = void;

    [[nodiscard]] bool operator()(std::string_view lhs, std::string_view rhs) const noexcept { return lhs == rhs; }
  };

  /** @brief Named dependency edges: name -> dependency node. */
  using dependency_map = std::unordered_map<std::string, recipe_node*, name_hash, name_equal>;

  /** @brief Reverse dependency edges. */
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
   * @brief Graph-local revision at which this node was last written.
   *
   * The owning graph assigns the value when it creates the node or when
   * `recipe_graph::merge_sub_graph()` writes it. A revision is meaningful only
   * inside that graph; comparing it with a node in another graph is
   * meaningless. It is not a content identity.
   *
   * @return Node revision
   */
  [[nodiscard]] revision_type revision() const noexcept { return revision_; }

  /**
   * @brief Named nodes this recipe depends on.
   *
   * Read-only view; iteration order is unspecified. The view references the
   * node's own storage and is invalidated by the next edge insertion/removal or
   * by graph destruction.
   *
   * @return Named dependencies of this node
   */
  [[nodiscard]] const dependency_map& dependencies() const noexcept { return dependencies_; }

  /**
   * @brief Look up one named dependency.
   *
   * @param name Producer input name
   * @return Dependency node, or null when no edge uses @p name
   */
  [[nodiscard]] recipe_node* dependency(std::string_view name) const noexcept {
    auto entry = dependencies_.find(name);
    return entry == dependencies_.end() ? nullptr : entry->second;
  }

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

  /**
   * @brief Immutable content of this recipe.
   *
   * May be null for a topology-only node. The returned shared pointer keeps the
   * definition alive and is never writable.
   *
   * @return Shared definition, or null when the node has no definition
   */
  [[nodiscard]] std::shared_ptr<const recipe_definition> definition() const noexcept { return definition_; }

private:
  friend class recipe_graph;

  /**
   * @brief Create a node for @p target.
   *
   * @param target URI whose asset this recipe builds
   */
  explicit recipe_node(resource::uri target) noexcept : uri_(target) {}

  /**
   * @brief Create a node for @p target with @p definition.
   *
   * @param target URI whose asset this recipe builds
   * @param definition Immutable recipe content for @p target
   */
  recipe_node(resource::uri target, std::shared_ptr<const recipe_definition> definition) noexcept
      : uri_(target), definition_(std::move(definition)) {}

  /** @brief URI whose asset this recipe builds. */
  resource::uri uri_;

  /** @brief Immutable recipe content; may be null for topology-only nodes. */
  std::shared_ptr<const recipe_definition> definition_;

  /** @brief Graph-local revision assigned by the owning graph. */
  revision_type revision_ = initial_revision;

  /** @brief Named dependencies; mutated only by the owning graph. */
  dependency_map dependencies_;

  /** @brief Nodes depending on this recipe; mutated only by the owning graph. */
  node_set dependents_;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
