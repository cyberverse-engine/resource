/**
 * @file uno.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Unique-number type for registered URIs
 * @version 0.1
 * @date 2026-12-04
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <limits>

namespace cyberverse {
namespace resource {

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

} // namespace resource
} // namespace cyberverse
