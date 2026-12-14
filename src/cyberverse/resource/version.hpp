/**
 * @file version.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Version counters for the resource data model
 * @version 0.4
 * @date 2026-12-14
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>

namespace cyberverse {
namespace resource {

/**
 * @brief Publication generation (epoch) of a `manager`'s published data table.
 *
 * The manager keeps one monotonically increasing counter. A successful
 * coordinator commit increments it under the manager's write lock when it
 * replaces the published `asset_data` of one or more assets. The value is not
 * stored on the data itself: callers compare `std::shared_ptr<asset_data>`
 * identity to detect a changed value, and record this epoch in snapshots and
 * update results to describe which publication table they observed.
 */
using generation_type = std::uint64_t;

/** @brief Generation of a manager before it publishes its first value. */
inline constexpr generation_type initial_generation = 0;

/**
 * @brief Revision counter of a committed recipe graph.
 *
 * A recipe graph owns one monotonically increasing revision. It is
 * **graph-local**: a node revision is only meaningful inside the graph that
 * assigned it, and comparing revisions of nodes from different graphs is
 * meaningless. A revision is not a content identity, is not persisted, and is
 * never part of a wire description.
 *
 * `recipe_graph::merge_sub_graph()` stamps every node it writes with
 * `revision() + 1`; after a successful update commit,
 * `recipe_graph::advance_revision()` moves the graph to that same value. A
 * node written by that merge therefore has `revision() == graph.revision()`,
 * while nodes that were not part of the merge keep an older revision. The
 * value describes the last graph write, not a semantic content diff.
 *
 * Revision is separate from `generation_type`: revision versions the recipe
 * graph, while generation versions the manager's published asset-data table.
 */
using revision_type = std::uint64_t;

/** @brief Revision of a recipe graph before its first merge is committed. */
inline constexpr revision_type initial_revision = 0;

} // namespace resource
} // namespace cyberverse
