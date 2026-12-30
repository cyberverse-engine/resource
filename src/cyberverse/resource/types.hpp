/**
 * @file types.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Public scalar identifiers, version counters, and load completion handles.
 * @version 0.1
 * @date 2026-12-30
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <expected>
#include <limits>
#include <system_error>

#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse::resource {

/**
 * @brief Unique number assigned to a registered URI
 *
 * A URI's uno is a stable, process-wide unique number assigned by the hidden
 * URI registry; an already-registered text always receives the same uno. The
 * registry assigns values from a process-wide counter, so they are compact
 * (32 bits) but are not guaranteed to be contiguous (a failed registration can
 * leave a gap) or ordered by registration time under concurrency. Treat the
 * uno as an opaque key, not as an array index, and use it as the preferred key
 * for indexing resource data.
 */
using uno = std::uint32_t;

/** @brief Value returned by an invalid uri; never assigned to a URI. */
inline constexpr uno no_uno = std::numeric_limits<uno>::max();

/**
 * @brief Publication generation (epoch) of a manager's slot table.
 *
 * The manager's slot table keeps one monotonically increasing counter and
 * advances it when a current version is published, retired, or released during
 * reaping. Snapshots record the epoch they observed. The value is not stored on
 * the concrete owner; compare `shared_owner` identity for a specific version.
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
 * graph, while generation versions the slot table.
 */
using revision_type = std::uint64_t;

/** @brief Revision of a recipe graph before its first merge is committed. */
inline constexpr revision_type initial_revision = 0;

/**
 * @brief Runtime handle for one submitted load request.
 *
 * The value is the terminal load outcome: success means the request committed
 * (or had no work), while an error is reported through the expected value.
 * Cancellation through `cancel()` is forwarded to the load executor.
 */
using load_handle_type = runtime::execution::handle<std::expected<void, std::error_code>>;

} // namespace cyberverse::resource
