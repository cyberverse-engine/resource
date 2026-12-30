/**
 * @file anchor_set.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Owning hard-demand container over a batched set of resource anchors.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "cyberverse/resource/anchor_handle.hpp"
#include "cyberverse/resource/anchor_statistics.hpp"
#include "cyberverse/resource/manager.hpp"

namespace cyberverse::resource {

/**
 * @brief Owning container of active resource anchors.
 *
 * Every member is an owning anchor_handle, so the container contributes hard
 * demand for all of its resources. The container keeps no content map or
 * versions of its own; content is obtained through an independent
 * snapshot pinned from the manager's slot table.
 *
 * Membership changes are frame-boundary operations. `replace()` builds the
 * complete next membership first (retaining new anchors), then swaps it in and
 * releases the previous membership. Empty and duplicate handles are ignored;
 * order is preserved. A failed allocation leaves the old membership intact.
 *
 * The container is move-only and not internally synchronized. Use it from its
 * owning thread; hand a pinned snapshot to concurrent readers instead of
 * reading the mutable container. The manager must outlive the container and its
 * pin/query operations.
 */
class anchor_set final {
public:
  /**
   * @brief Create an empty anchor set bound to @p owner.
   *
   * @param owner Manager that owns the anchors and produces snapshots
   */
  explicit anchor_set(manager& owner) noexcept : owner_(&owner) {}

  anchor_set(const anchor_set&) = delete;
  anchor_set& operator=(const anchor_set&) = delete;
  anchor_set(anchor_set&&) noexcept = default;
  anchor_set& operator=(anchor_set&&) noexcept = default;
  ~anchor_set() = default;

  /**
   * @brief Replace all members in one frame-boundary batch.
   *
   * The new anchor copies are retained before the old membership is released,
   * preventing a demand gap. Empty handles are ignored and duplicate stable
   * slot identities collapse to the first occurrence.
   *
   * @param anchors Complete next membership; may be empty
   * @throw std::bad_alloc When building the next membership fails (old
   *        membership and ownership remain unchanged)
   */
  void replace(std::span<const anchor_handle> anchors);

  /**
   * @brief Construct an independent snapshot for the current membership.
   *
   * Delegates to manager::pin(); this container does not cache versions.
   *
   * @return Immutable version cut for the current anchors
   * @throw std::bad_alloc When allocating the snapshot fails
   */
  [[nodiscard]] std::shared_ptr<const snapshot> pin() const {
    return owner_->pin(std::span<const anchor_handle>{ anchors_.data(), anchors_.size() });
  }

  /** @brief Current member anchors; stable until the next replace/move. */
  [[nodiscard]] std::span<const anchor_handle> anchors() const noexcept {
    return std::span<const anchor_handle>{ anchors_.data(), anchors_.size() };
  }

  /** @brief Whether @p anchor's stable slot is part of the current membership. */
  [[nodiscard]] bool contains(const anchor_handle& anchor) const noexcept {
    if (!anchor) {
      return false;
    }
    const std::uint64_t id = anchor.slot_id();
    for (const anchor_handle& member : anchors_) {
      if (member && member.slot_id() == id) {
        return true;
      }
    }
    return false;
  }

  /** @brief Number of distinct current members. */
  [[nodiscard]] std::size_t size() const noexcept { return anchors_.size(); }

  /**
   * @brief Count current resource availability of the membership.
   *
   * The snapshot covers membership at call time, including bindless anchors.
   * It does not add demand, trigger work, or observe load requests. Call again
   * after publication or release to observe new counts.
   *
   * @return Statistics snapshot for the current members
   */
  [[nodiscard]] anchor_statistics stats() const {
    return owner_->stats(std::span<const anchor_handle>{ anchors_.data(), anchors_.size() });
  }

private:
  /** @brief Manager owning the slots and producing snapshots; non-null. */
  manager* owner_;

  /** @brief Current membership; owning handles in input order. */
  std::vector<anchor_handle> anchors_;
};

} // namespace cyberverse::resource
