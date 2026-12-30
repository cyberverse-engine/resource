/**
 * @file load_plan_build.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Derive an immutable load plan from a recipe update or acquire request
 * @version 0.2
 * @date 2026-12-10
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_plan_build.hpp"

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/detail/recipe_definition.hpp"
#include "cyberverse/resource/detail/recipe_node.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

namespace {

// Local copy of one node from the committed graph or from the request. Only
// the fields needed for structural planning are copied; live recipe_node
// pointers, dependents, and manager state are deliberately not retained.
struct candidate_node {
  std::shared_ptr<const recipe_definition> definition;
  std::unordered_map<std::string, uri> dependencies;
  bool changed = false;
};

using candidate_map = std::unordered_map<uri, candidate_node>;

// Definition lookup used by the shared finalization pipeline. The update
// builder reads its overlaid candidate map; the acquire builder reads the live
// graph.
using definition_lookup = std::function<std::shared_ptr<const recipe_definition>(uri)>;

// Map structural reasons to stable std::error_code values. The detailed
// reason/URI fields remain available to the coordinator for deferral decisions.
[[nodiscard]] std::error_code reason_code(load_plan_error_reason reason) noexcept {
  switch (reason) {
  case load_plan_error_reason::unsupported_request:
    return std::make_error_code(std::errc::operation_not_supported);
  case load_plan_error_reason::duplicate_target:
    return std::make_error_code(std::errc::file_exists);
  case load_plan_error_reason::missing_dependency:
  case load_plan_error_reason::unknown_target:
    return std::make_error_code(std::errc::no_such_file_or_directory);
  case load_plan_error_reason::missing_definition:
  case load_plan_error_reason::cycle:
  case load_plan_error_reason::non_terminal_target:
  case load_plan_error_reason::invalid_plan:
    return std::make_error_code(std::errc::invalid_argument);
  }
  return std::make_error_code(std::errc::invalid_argument);
}

[[nodiscard]] load_plan_error make_plan_error(load_plan_error_reason reason, uri target = {}, uri dependency = {}) {
  return load_plan_error{
    .code = reason_code(reason),
    .reason = reason,
    .target = target,
    .dependency = dependency,
  };
}

// A request with no work is a valid empty plan. Keeping it explicit avoids
// special-casing empty requests in the coordinator's admission path.
[[nodiscard]] std::expected<std::shared_ptr<const load_plan>, load_plan_error> make_empty_plan() {
  auto sub_graph = std::make_unique<recipe_graph>();
  try {
    return std::make_shared<const load_plan>(
        std::move(sub_graph), load_plan::uri_set{}, load_plan::uri_set{}, load_plan::input_map{}, std::vector<uri>{});
  } catch (const std::invalid_argument&) {
    return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
  }
}

// Shared finalization pipeline used by update and acquire derivation:
// 1. expand the dependency closure of the dirty roots;
// 2. classify each closure node as produced here or already materialized,
//    conservatively requiring a whole materialized subtree;
// 3. build the dependency-closed subgraph and dependency-first load order;
// 4. let load_plan perform the final invariant checks.
//
// No live graph or slot is modified. The caller holds the manager state shared
// lock for the whole call (directly or through the update builder), so every
// lookup describes one consistent snapshot.
std::expected<std::shared_ptr<const load_plan>, load_plan_error> finalize_plan(
    const definition_lookup& lookup, std::unordered_set<uri> dirty_nodes, const published_data_lookup& published_data) {
  if (dirty_nodes.empty()) {
    return make_empty_plan();
  }

  // Pin each published lookup once: repeated queries must not observe
  // different values while the plan is assembled, and materialized inputs keep
  // the returned shared_ptr alive for the plan's lifetime.
  std::unordered_map<uri, std::shared_ptr<const shared_owner>> published_cache;
  auto published_data_of = [&](uri target) -> std::shared_ptr<const shared_owner> {
    const auto entry = published_cache.find(target);
    if (entry != published_cache.end()) {
      return entry->second;
    }
    std::shared_ptr<const shared_owner> data;
    if (published_data) {
      data = published_data(target);
    }
    published_cache.emplace(target, data);
    return data;
  };

  // A node can be materialized only when it is not dirty, has published data,
  // and its entire dependency subtree is also materialized. A shared
  // dependency subtree is memoized because it can be reached from many roots.
  std::unordered_map<uri, bool> materializable_cache;
  std::function<bool(uri)> can_materialize = [&](uri target) -> bool {
    if (dirty_nodes.contains(target)) {
      return false;
    }
    const auto cached = materializable_cache.find(target);
    if (cached != materializable_cache.end()) {
      return cached->second;
    }

    const std::shared_ptr<const recipe_definition> definition = lookup(target);
    if (!definition || !published_data_of(target)) {
      materializable_cache.emplace(target, false);
      return false;
    }

    bool result = true;
    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      if (!can_materialize(dependency.uri)) {
        result = false;
        break;
      }
    }
    materializable_cache.emplace(target, result);
    return result;
  };

  std::unordered_set<uri> closure;
  std::unordered_set<uri> load_nodes;
  load_plan::input_map materialized_inputs;
  std::optional<load_plan_error> failure;

  // Walk the complete dependency closure of every dirty root. Nodes that
  // cannot be materialized are added to load_nodes; materializable nodes are
  // pinned as read-only inputs and are still traversed so the subgraph remains
  // dependency-closed.
  std::function<void(uri)> visit = [&](uri target) {
    if (failure || !closure.insert(target).second) {
      return;
    }

    const std::shared_ptr<const recipe_definition> definition = lookup(target);
    if (!definition) {
      failure = make_plan_error(load_plan_error_reason::missing_definition, target);
      return;
    }

    if (can_materialize(target)) {
      materialized_inputs.emplace(target, published_data_of(target));
    } else {
      load_nodes.insert(target);
    }

    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      if (failure) {
        return;
      }
      if (!lookup(dependency.uri)) {
        failure = make_plan_error(load_plan_error_reason::missing_dependency, target, dependency.uri);
        return;
      }
      visit(dependency.uri);
    }
  };

  for (uri target : dirty_nodes) {
    visit(target);
  }
  if (failure) {
    return std::unexpected(std::move(*failure));
  }

  // Build the dependency-closed candidate subgraph. Adding all nodes before any
  // edge means insertion never depends on unordered_set iteration order;
  // add_dependency can then resolve every endpoint directly.
  auto sub_graph = std::make_unique<recipe_graph>();
  for (uri target : closure) {
    (void)sub_graph->add_node(target, lookup(target));
  }
  for (uri target : closure) {
    const std::shared_ptr<const recipe_definition> definition = lookup(target);
    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      if (!sub_graph->add_dependency(target, dependency.name, dependency.uri)) {
        return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan, target, dependency.uri));
      }
    }
  }

  // Dependency-first order over load nodes only. Materialized inputs are
  // already present and deliberately do not appear in the order. Edges to
  // materialized nodes are ignored here because they do not constrain producer
  // execution. Since the closure is acyclic, a shorter result means an internal
  // inconsistency rather than a new user-visible cycle.
  std::unordered_map<uri, std::size_t> load_indegree;
  load_indegree.reserve(load_nodes.size());
  for (uri target : load_nodes) {
    const std::shared_ptr<const recipe_definition> definition = lookup(target);
    std::size_t count = 0;
    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      if (load_nodes.contains(dependency.uri)) {
        ++count;
      }
    }
    load_indegree.emplace(target, count);
  }

  std::unordered_map<uri, std::vector<uri>> load_dependents;
  load_dependents.reserve(load_nodes.size());
  for (uri target : load_nodes) {
    const std::shared_ptr<const recipe_definition> definition = lookup(target);
    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      if (load_nodes.contains(dependency.uri)) {
        load_dependents[dependency.uri].push_back(target);
      }
    }
  }

  std::deque<uri> ready;
  for (const auto& [target, degree] : load_indegree) {
    if (degree == 0) {
      ready.push_back(target);
    }
  }

  std::vector<uri> load_order;
  load_order.reserve(load_nodes.size());
  while (!ready.empty()) {
    const uri target = ready.front();
    ready.pop_front();
    load_order.push_back(target);
    for (uri dependent : load_dependents[target]) {
      auto degree = load_indegree.find(dependent);
      if (degree != load_indegree.end() && --degree->second == 0) {
        ready.push_back(dependent);
      }
    }
  }
  if (load_order.size() != load_nodes.size()) {
    return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
  }

  try {
    return std::make_shared<const load_plan>(std::move(sub_graph),
                                             std::move(dirty_nodes),
                                             std::move(load_nodes),
                                             std::move(materialized_inputs),
                                             std::move(load_order));
  } catch (const std::invalid_argument&) {
    return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
  }
}

} // namespace

// Update planning pipeline:
// 1. overlay the request onto a local copy of the committed graph;
// 2. validate dependency existence and acyclicity;
// 3. expand dirty nodes through reverse edges;
// 4. let finalize_plan build the closure, subgraph, and load order.
//
// No live graph or slot is modified. The caller holds the manager state shared
// lock for the whole call so the graph and published-data lookups describe one
// consistent snapshot.
std::expected<std::shared_ptr<const load_plan>, load_plan_error>
build_load_plan(const recipe_graph& graph, const load_request& request, published_data_lookup published_data) {
  if (request.kind != load_request_kind::update) {
    return std::unexpected(make_plan_error(load_plan_error_reason::unsupported_request));
  }
  if (request.definitions.empty()) {
    return make_empty_plan();
  }

  // Copy the committed graph into a local candidate representation. The graph
  // is only read; all replacement and cycle work stays local until the plan is
  // fully validated and returned.
  // Topology-only nodes are copied too: they still participate in edge
  // validation and cycle detection, even though a later definition check can
  // reject them if they enter this plan's closure.
  candidate_map candidate;
  graph.for_each_node([&](const recipe_node& node) {
    candidate_node copied;
    copied.definition = node.definition();
    copied.dependencies.reserve(node.dependencies().size());
    for (const auto& [name, dependency] : node.dependencies()) {
      if (dependency != nullptr) {
        copied.dependencies.emplace(name, dependency->uri());
      }
    }
    candidate.emplace(node.uri(), std::move(copied));
  });

  // Overlay request definitions by URI. Existing dependents remain represented
  // by other nodes' dependency maps, which lets dirty propagation discover
  // them after the overlay.
  std::unordered_set<uri> changed_targets;
  changed_targets.reserve(request.definitions.size());
  for (const auto& definition : request.definitions) {
    if (!definition) {
      return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
    }
    if (!changed_targets.insert(definition->uri()).second) {
      return std::unexpected(make_plan_error(load_plan_error_reason::duplicate_target, definition->uri()));
    }

    candidate_node replacement;
    replacement.definition = definition;
    replacement.changed = true;
    replacement.dependencies.reserve(definition->dependencies().size());
    for (const recipe_definition::dependency_type& dependency : definition->dependencies()) {
      replacement.dependencies.emplace(dependency.name, dependency.uri);
    }
    candidate.insert_or_assign(definition->uri(), std::move(replacement));
  }

  // Validate dependency existence and collect reverse adjacency. The same
  // reverse map serves dirty propagation and Kahn's cycle check below.
  std::unordered_map<uri, std::vector<uri>> dependents;
  dependents.reserve(candidate.size());
  for (const auto& [target, node] : candidate) {
    for (const auto& [name, dependency] : node.dependencies) {
      (void)name;
      if (!candidate.contains(dependency)) {
        return std::unexpected(make_plan_error(load_plan_error_reason::missing_dependency, target, dependency));
      }
      dependents[dependency].push_back(target);
    }
  }

  // Full-candidate cycle check. Starting from all zero-indegree nodes visits
  // every acyclic node exactly once; a smaller processed count means at least
  // one cycle remains. This catches cycles formed through existing dependents,
  // not only cycles wholly contained in the request.
  {
    std::unordered_map<uri, std::size_t> indegree;
    indegree.reserve(candidate.size());
    for (const auto& [target, node] : candidate) {
      indegree.emplace(target, node.dependencies.size());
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
    if (processed != candidate.size()) {
      return std::unexpected(make_plan_error(load_plan_error_reason::cycle));
    }
  }

  // The changed recipes and every existing node that depends on them form the
  // dirty set. Because the candidate graph is acyclic, this reverse BFS is
  // finite and each URI is enqueued at most once. Dirty nodes are always load
  // nodes: their published data predates the requested definition change.
  std::unordered_set<uri> dirty_nodes;
  dirty_nodes.reserve(candidate.size());
  std::deque<uri> dirty_pending;
  for (uri target : changed_targets) {
    dirty_nodes.insert(target);
    dirty_pending.push_back(target);
  }
  while (!dirty_pending.empty()) {
    const uri target = dirty_pending.front();
    dirty_pending.pop_front();
    const auto entries = dependents.find(target);
    if (entries == dependents.end()) {
      continue;
    }
    for (uri dependent : entries->second) {
      if (dirty_nodes.insert(dependent).second) {
        dirty_pending.push_back(dependent);
      }
    }
  }

  return finalize_plan(
      [&candidate](uri target) -> std::shared_ptr<const recipe_definition> {
        const auto node = candidate.find(target);
        return node == candidate.end() ? nullptr : node->second.definition;
      },
      std::move(dirty_nodes),
      published_data);
}

// Acquire planning pipeline:
// 1. keep only targets that have no published data yet;
// 2. do not expand reverse dependents: an acquire produces the requested
//    targets, not every value that might be affected by a future update;
// 3. let finalize_plan build the forward closure, subgraph, and load order.
std::expected<std::shared_ptr<const load_plan>, load_plan_error>
build_acquire_plan(const recipe_graph& graph, std::span<const uri> targets, published_data_lookup published_data) {
  if (targets.empty()) {
    return make_empty_plan();
  }

  std::unordered_set<uri> dirty_nodes;
  dirty_nodes.reserve(targets.size());
  for (uri target : targets) {
    if (dirty_nodes.contains(target)) {
      continue;
    }
    const recipe_node* node = graph.find(target);
    if (node == nullptr || !node->definition()) {
      return std::unexpected(make_plan_error(load_plan_error_reason::unknown_target, target));
    }
    if (node->definition()->role() != desc::recipe_role::terminal) {
      return std::unexpected(make_plan_error(load_plan_error_reason::non_terminal_target, target));
    }
    // Already published: acquire is an ensure-loaded operation, not a forced
    // reload. A concurrent provider commit between the manager's check and
    // this derivation is therefore a no-op instead of a duplicate execution.
    if (published_data && published_data(target)) {
      continue;
    }
    dirty_nodes.insert(target);
  }

  if (dirty_nodes.empty()) {
    return make_empty_plan();
  }

  return finalize_plan(
      [&graph](uri target) -> std::shared_ptr<const recipe_definition> {
        const recipe_node* node = graph.find(target);
        return node == nullptr ? nullptr : node->definition();
      },
      std::move(dirty_nodes),
      published_data);
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
