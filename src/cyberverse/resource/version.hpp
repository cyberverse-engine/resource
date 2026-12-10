/**
 * @file version.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Generation counters for the resource data model
 * @version 0.3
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
 * @brief Publication generation (epoch) of a `manager`'s published data table.
 *
 * The manager keeps one monotonically increasing counter. A successful
 * coordinator commit increments it under the manager's write lock when it
 * replaces the published `asset_data` of one or more assets. The value is not
 * stored on the data itself: callers compare `std::shared_ptr<asset_data>`
 * identity to detect a changed value, and record this epoch in snapshots and
 * update results to describe which publication table they observed.
 *
 * Recipe identity is deliberately excluded from this header: whether recipes
 * use a content hash or a revision counter is still undecided.
 */
using generation_type = std::uint64_t;

/** @brief Generation of a manager before it publishes its first value. */
inline constexpr generation_type initial_generation = 0;

} // namespace resource
} // namespace cyberverse
