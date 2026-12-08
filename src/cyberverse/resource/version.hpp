/**
 * @file version.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Revision and generation counters for the resource data model
 * @version 0.2
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>

namespace cyberverse {
namespace resource {

/**
 * @brief Version of one recipe node.
 *
 * A revision is assigned by the owning `recipe_graph`: the first node receives
 * `1` and every later node allocation and every node update consumes the next
 * value. The value is therefore unique and monotonically increasing inside one
 * graph. `no_revision` is the unassigned sentinel; a real node never keeps it
 * after the graph allocates the node.
 */
using revision_type = std::uint64_t;

/**
 * @brief Unassigned recipe revision.
 *
 * A `recipe_node` starts at `no_revision` and receives a real graph-assigned
 * revision when it is allocated; no real node revision is zero.
 */
inline constexpr revision_type no_revision = 0;

/**
 * @brief Publication generation (epoch) of a `manager`'s published data table.
 *
 * The manager keeps one monotonically increasing counter. A future publication
 * pass increments it under the manager's write lock when it replaces the
 * published `asset_data` of one or more assets. The value is not stored on the
 * data itself: callers compare `std::shared_ptr<asset_data>` identity to detect
 * a changed value, and record this epoch in snapshots and update results to
 * describe which publication table they observed.
 */
using generation_type = std::uint64_t;

/** @brief Generation of a manager before it publishes its first value. */
inline constexpr generation_type initial_generation = 0;

} // namespace resource
} // namespace cyberverse
