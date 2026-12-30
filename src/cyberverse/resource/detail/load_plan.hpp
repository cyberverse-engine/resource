/**
 * @file load_plan.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable executable snapshot for one recipe loading operation
 * @version 0.2
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Immutable executable snapshot for one recipe loading operation.
 *
 * A plan owns a complete dependency-closed `recipe_graph` snapshot and the
 * values already materialized for its read-only inputs. It is built for an
 * update or acquire operation (a forced reload will follow the same shape),
 * then consumed without consulting the live graph or the manager: the subgraph carries definitions for every node in
 * the closure (commit applies the whole subgraph), and the input map keeps the
 * exact `shared_owner` instances alive through `shared_ptr`. Each definition
 * records its output `kind` and its named dependencies; the node adjacency and
 * the definition must agree on both the names and the dependency URIs.
 *
 * Node sets:
 * - `dirty_nodes()` are the roots the operation was requested to evaluate: a
 *   changed recipe plus its transitive dependents for an update, or the
 *   missing acquire targets only for an acquire (never reverse dependents).
 * - `load_nodes()` are all nodes that must be produced by this plan: the dirty
 *   nodes plus read-only closure nodes whose output is not materialized yet.
 *   It is always a superset of the dirty set.
 * - `materialized_inputs()` pins the values of dependencies that are not
 *   produced by this plan, keyed by the dependency URI. Extra read-only entries
 *   are allowed; they simply stay pinned until the plan is destroyed.
 * - `load_order()` is a dependency-first topological order of exactly the load
 *   nodes. Read-only inputs are already materialized and do not appear there.
 *
 * Failure semantics: this stage models the whole plan as **one atomic failure
 * domain**. If any load node fails, the loading operation fails and no result
 * may be published. Splitting a plan into multiple independently failing load
 * closures is deliberately deferred; overlapping produced intermediate nodes
 * would couple their failure and commit semantics, so that refinement needs its
 * own design.
 *
 * The plan is immutable after construction and move-only. Execution consumes
 * `load_order()` and the pinned inputs; commit is still a separate coordinator
 * transaction. It is not synchronized, but concurrent reads of a fully
 * constructed plan are safe.
 *
 * The owned subgraph is a detached snapshot: its nodes start at the new graph's
 * `initial_revision`, and their revisions are not compared with the committed
 * graph. The commit target stamps the nodes it writes with its own revision.
 */
class load_plan {
public:
  /** @brief Set of recipe-node URIs used by the plan. */
  using uri_set = std::unordered_set<uri>;

  /** @brief Materialized dependency values keyed by dependency URI. */
  using input_map = std::unordered_map<uri, std::shared_ptr<const shared_owner>>;

  /**
   * @brief Build and validate a load plan.
   *
   * The constructor takes ownership of @p sub_graph and validates that:
   * - every dirty node is a load node, and every load node exists in the
   *   subgraph;
   * - @p load_order contains every load node exactly once;
   * - every subgraph node has a definition whose URI, output kind, non-null
   *   producer implementation, producer descriptor, and named dependencies
   *   agree with the node and its adjacency;
   * - every named dependency is either an earlier load node or a non-null
   *   entry in @p materialized_inputs;
   * - each materialized input key is a non-load node of the subgraph.
   *
   * @param sub_graph Dependency-closed snapshot owned by the plan; every node
   *        must carry a complete definition
   * @param dirty_nodes Nodes that must be evaluated by this operation
   * @param load_nodes Nodes produced by this operation; superset of dirty nodes
   * @param materialized_inputs Already available dependency values
   * @param load_order Dependency-first order of exactly @p load_nodes
   *
   * @throw std::invalid_argument When the plan is incomplete or inconsistent
   * @throw std::bad_alloc When allocating the plan's containers fails
   */
  load_plan(std::unique_ptr<const recipe_graph> sub_graph,
            uri_set dirty_nodes,
            uri_set load_nodes,
            input_map materialized_inputs,
            std::vector<uri> load_order);

  load_plan(const load_plan&) = delete;
  load_plan(load_plan&&) noexcept = default;
  load_plan& operator=(const load_plan&) = delete;
  load_plan& operator=(load_plan&&) noexcept = default;
  ~load_plan() = default;

  /**
   * @brief Dependency-closed subgraph snapshot owned by this plan.
   *
   * @return Immutable subgraph reference; valid for the plan's lifetime
   */
  [[nodiscard]] const recipe_graph& sub_graph() const noexcept { return *sub_graph_; }

  /**
   * @brief Nodes that must be evaluated by this operation.
   *
   * @return Dirty node URIs
   */
  [[nodiscard]] const uri_set& dirty_nodes() const noexcept { return dirty_nodes_; }

  /**
   * @brief Nodes produced by this plan.
   *
   * @return Load node URIs; superset of the dirty nodes
   */
  [[nodiscard]] const uri_set& load_nodes() const noexcept { return load_nodes_; }

  /**
   * @brief Pinned values of dependencies that this plan does not produce.
   *
   * @return Dependency URI to shared-owner map
   */
  [[nodiscard]] const input_map& materialized_inputs() const noexcept { return materialized_inputs_; }

  /**
   * @brief Dependency-first topological order of the load nodes.
   *
   * @return Load node URIs in evaluation order
   */
  [[nodiscard]] std::span<const uri> load_order() const noexcept { return load_order_; }

private:
  /** @brief Owned dependency-closed snapshot. */
  std::unique_ptr<const recipe_graph> sub_graph_;

  /** @brief Nodes that need evaluation. */
  uri_set dirty_nodes_;

  /** @brief Nodes produced by this plan. */
  uri_set load_nodes_;

  /** @brief Pinned values for read-only dependencies. */
  input_map materialized_inputs_;

  /** @brief Dependency-first order of the load nodes. */
  std::vector<uri> load_order_;
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
