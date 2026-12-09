/**
 * @file load_plan_build.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Derive a validated load plan from an update request
 * @version 0.1
 * @date 2026-12-09
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/load_plan_build.hpp"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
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

// Map structural reasons to stable std::error_code values. The detailed
// reason/URI fields remain available to the coordinator for deferral decisions.
[[nodiscard]] std::error_code reason_code(load_plan_error_reason reason) noexcept {
  switch (reason) {
  case load_plan_error_reason::unsupported_request:
    return std::make_error_code(std::errc::operation_not_supported);
  case load_plan_error_reason::duplicate_target:
    return std::make_error_code(std::errc::file_exists);
  case load_plan_error_reason::missing_dependency:
    return std::make_error_code(std::errc::no_such_file_or_directory);
  case load_plan_error_reason::missing_definition:
  case load_plan_error_reason::cycle:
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

// An update with no definitions is a valid no-op plan. Keeping it explicit
// avoids special-casing empty requests in the coordinator's admission path.
[[nodiscard]] std::expected<std::shared_ptr<const load_plan>, load_plan_error> make_empty_plan() {
  auto sub_graph = std::make_unique<recipe_sub_graph>();
  try {
    return std::make_shared<const load_plan>(
        std::move(sub_graph), load_plan::uri_set{}, load_plan::uri_set{}, load_plan::input_map{}, std::vector<uri>{});
  } catch (const std::invalid_argument&) {
    return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
  }
}

} // namespace

// Planning pipeline:
// 1. overlay the request onto a local copy of the committed graph;
// 2. validate dependency existence and acyclicity;
// 3. expand dirty nodes through reverse edges;
// 4. classify each dependency as produced by this plan or already materialized;
// 5. build the dependency-closed subgraph and dependency-first load order;
// 6. let load_plan perform the final invariant checks.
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

  // A node can be materialized only when it has published data and its entire
  // dependency subtree can also be materialized. If any transitive dependency
  // must be reloaded, this node's published value may be stale, so it must also
  // be produced here. The recursive result is memoized because a shared
  // dependency subtree can be reached from many dirty roots.
  std::unordered_map<uri, std::shared_ptr<asset_data>> published_cache;
  std::unordered_map<uri, bool> materializable_cache;
  auto published_data_of = [&](uri target) -> std::shared_ptr<asset_data> {
    const auto entry = published_cache.find(target);
    if (entry != published_cache.end()) {
      return entry->second;
    }
    // Query the lookup once per URI and pin the resulting shared_ptr. Repeated
    // lookups must not observe different values while the plan is assembled.
    std::shared_ptr<asset_data> data;
    if (published_data) {
      data = published_data(target);
    }
    published_cache.emplace(target, data);
    return data;
  };

  std::function<bool(uri)> can_materialize = [&](uri target) -> bool {
    if (dirty_nodes.contains(target)) {
      return false;
    }
    const auto cached = materializable_cache.find(target);
    if (cached != materializable_cache.end()) {
      return cached->second;
    }

    const auto node = candidate.find(target);
    if (node == candidate.end() || !published_data_of(target)) {
      materializable_cache.emplace(target, false);
      return false;
    }

    bool result = true;
    for (const auto& [name, dependency] : node->second.dependencies) {
      (void)name;
      if (!can_materialize(dependency)) {
        result = false;
        break;
      }
    }
    materializable_cache.emplace(target, result);
    return result;
  };

  // Walk the complete dependency closure of every dirty root. Nodes that
  // cannot be materialized are added to load_nodes and recurse through their
  // dependencies; materializable nodes are pinned as read-only inputs and are
  // still traversed so the subgraph remains dependency-closed. load_plan later
  // requires every closure node to have a definition.
  std::unordered_set<uri> closure;
  std::unordered_set<uri> load_nodes;
  load_plan::input_map materialized_inputs;
  std::function<void(uri)> visit = [&](uri target) {
    if (!closure.insert(target).second) {
      return;
    }
    const auto node = candidate.find(target);
    if (node == candidate.end()) {
      return;
    }

    if (!can_materialize(target)) {
      load_nodes.insert(target);
      for (const auto& [name, dependency] : node->second.dependencies) {
        (void)name;
        visit(dependency);
      }
      return;
    }

    materialized_inputs.emplace(target, published_data_of(target));
    for (const auto& [name, dependency] : node->second.dependencies) {
      (void)name;
      visit(dependency);
    }
  };

  for (uri target : dirty_nodes) {
    visit(target);
  }

  // Every node in the closure must carry the complete definition required by
  // load_plan. Topology-only existing nodes are valid graph nodes but cannot be
  // committed as part of a plan snapshot.
  for (uri target : closure) {
    const auto node = candidate.find(target);
    if (node == candidate.end() || !node->second.definition) {
      return std::unexpected(make_plan_error(load_plan_error_reason::missing_definition, target));
    }
  }

  // Build the dependency-closed candidate subgraph. Adding all nodes before
  // any edge means insertion never depends on unordered_set iteration order;
  // add_dependency can then resolve every endpoint directly.
  auto sub_graph = std::make_unique<recipe_sub_graph>();
  for (uri target : closure) {
    (void)sub_graph->add_node(target, candidate.at(target).definition);
  }
  for (uri target : closure) {
    for (const auto& [name, dependency] : candidate.at(target).dependencies) {
      if (!sub_graph->add_dependency(target, name, dependency)) {
        return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan, target, dependency));
      }
    }
  }

  // Dependency-first order over load nodes only. Materialized inputs are
  // already present and deliberately do not appear in the order. Edges to
  // materialized nodes are ignored here because they do not constrain producer
  // execution. Since the candidate graph is acyclic, a shorter result means an
  // internal inconsistency rather than a new user-visible cycle.
  std::unordered_map<uri, std::size_t> load_indegree;
  load_indegree.reserve(load_nodes.size());
  for (uri target : load_nodes) {
    std::size_t count = 0;
    for (const auto& [name, dependency] : candidate.at(target).dependencies) {
      (void)name;
      if (load_nodes.contains(dependency)) {
        ++count;
      }
    }
    load_indegree.emplace(target, count);
  }

  std::unordered_map<uri, std::vector<uri>> load_dependents;
  load_dependents.reserve(load_nodes.size());
  for (uri target : load_nodes) {
    for (const auto& [name, dependency] : candidate.at(target).dependencies) {
      (void)name;
      if (load_nodes.contains(dependency)) {
        load_dependents[dependency].push_back(target);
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
    auto plan = std::make_shared<const load_plan>(std::move(sub_graph),
                                                  std::move(dirty_nodes),
                                                  std::move(load_nodes),
                                                  std::move(materialized_inputs),
                                                  std::move(load_order));
    return plan;
  } catch (const std::invalid_argument&) {
    return std::unexpected(make_plan_error(load_plan_error_reason::invalid_plan));
  }
}

} // namespace detail
} // namespace resource
} // namespace cyberverse
