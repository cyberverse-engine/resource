/**
 * @file snapshot.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Immutable, independently owned resource version snapshot.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

#include "cyberverse/resource/anchor_handle.hpp"
#include "cyberverse/resource/detail/snapshot_data.hpp"
#include "cyberverse/resource/shared_handle.hpp"
#include "cyberverse/resource/types.hpp"

namespace cyberverse::resource {

class manager;

/**
 * @brief Immutable cut of content versions for one set of anchors.
 *
 * A snapshot is produced by `manager::pin()` under the slot table
 * synchronization and is independent of the manager and table afterwards.
 * It stores fixed `shared_owner` references, not the slots or anchor owners:
 * dropping an anchor or publishing a newer version does not change a
 * snapshot, and retaining a snapshot does not create demand or extend a
 * slot's owner count.
 *
 * The same snapshot can be copied and read concurrently. `resolve<T>()`
 * returns an empty handle when the anchor was not pinned, had no content at
 * the cut, or resolves to a different concrete type. Mixing versions from
 * different snapshots in one frame is caller error.
 */
class snapshot final {
public:
  /** @brief Create an empty snapshot. */
  snapshot() noexcept = default;
  snapshot(const snapshot&) noexcept = default;
  snapshot(snapshot&&) noexcept = default;
  snapshot& operator=(const snapshot&) noexcept = default;
  snapshot& operator=(snapshot&&) noexcept = default;
  ~snapshot() = default;

  /** @brief Slot-table generation observed when this snapshot was pinned. */
  [[nodiscard]] generation_type generation() const noexcept { return data_ ? data_->generation : initial_generation; }

  /**
   * @brief Whether @p anchor was part of this snapshot's pin set.
   *
   * An anchor with no content at the cut is still contained, but resolves to
   * an empty handle.
   *
   * @param anchor Anchor to look up
   * @return True when the anchor's slot was pinned into this snapshot
   */
  [[nodiscard]] bool contains(const anchor_handle& anchor) const noexcept {
    return data_ && data_->versions.contains(anchor.slot_id());
  }

  /** @brief Number of distinct anchors pinned into this snapshot. */
  [[nodiscard]] std::size_t size() const noexcept { return data_ ? data_->versions.size() : 0; }

  /**
   * @brief Return the fixed content version of @p anchor as a typed handle.
   *
   * The handle retains the concrete version for as long as it is held. The
   * lookup does not consult the manager or a newer version.
   *
   * @tparam T Concrete payload type to request, without const
   * @param anchor Anchor belonging to this snapshot
   * @return Fixed typed handle, or an empty handle
   */
  template <typename T>
    requires(detail::is_shared_owner_value_v<T> && !std::is_const_v<T>)
  [[nodiscard]] shared_handle<const T> resolve(const anchor_handle& anchor) const noexcept {
    const std::shared_ptr<const shared_owner> owner = version_for(anchor);
    return owner ? shared_handle<const T>{ owner } : shared_handle<const T>{};
  }

private:
  friend class manager;

  /**
   * @brief Wrap table-pinned immutable data.
   *
   * @param data Immutable pinned map; may be null only for an empty snapshot
   */
  explicit snapshot(std::shared_ptr<const detail::snapshot_data> data) noexcept : data_(std::move(data)) {}

  /**
   * @brief Shared owner fixed for @p anchor, or null when unavailable.
   *
   * @param anchor Anchor to look up
   * @return Fixed shared owner, or null
   */
  [[nodiscard]] std::shared_ptr<const shared_owner> version_for(const anchor_handle& anchor) const noexcept {
    if (!data_) {
      return nullptr;
    }
    const auto entry = data_->versions.find(anchor.slot_id());
    return entry == data_->versions.end() ? nullptr : entry->second;
  }

  /** @brief Immutable pinned data; null for an empty snapshot. */
  std::shared_ptr<const detail::snapshot_data> data_;
};

} // namespace cyberverse::resource
