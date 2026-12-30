/**
 * @file anchor_set.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Batched anchor membership and snapshot delegation.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/anchor_set.hpp"

#include <cstdint>
#include <memory>
#include <new>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource/manager.hpp"
#include "cyberverse/resource/snapshot.hpp"

namespace cyberverse::resource {

void anchor_set::replace(std::span<const anchor_handle> anchors) {
  std::vector<anchor_handle> next;
  next.reserve(anchors.size());
  std::unordered_set<std::uint64_t> seen;
  seen.reserve(anchors.size());

  // Build the complete next membership while the old anchors are still owned,
  // so demand never drops between the two generations.
  for (const anchor_handle& anchor : anchors) {
    if (!anchor) {
      continue;
    }
    if (seen.insert(anchor.slot_id()).second) {
      next.push_back(anchor);
    }
  }

  anchors_.swap(next);
  // `next` now owns the previous membership and releases it here, after the
  // new membership has taken effect.
}

} // namespace cyberverse::resource
