/**
 * @file slot_table.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal slot registry and version table owned by one manager.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>

#include "cyberverse/resource/anchor_handle.hpp"
#include "cyberverse/resource/anchor_statistics.hpp"
#include "cyberverse/resource/detail/slot.hpp"
#include "cyberverse/resource/detail/snapshot_data.hpp"
#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/types.hpp"

namespace cyberverse::resource::detail {

/**
 * @brief Manager-owned storage of slots, versions, and pending releases.
 *
 * The table is an internal component of `resource::manager`; it does not own
 * or load URI content itself. `uri` slots are created/updated by the
 * manager's recipe/load path, while `bindless` slots are created and published
 * through the bindless entry points below. All mutations of a slot's current
 * version and release queue are serialized by `mutex_`.
 *
 * The table owns every slot through `slots_`. Anchor handles separately count
 * logical owners; a table map entry is a registry reference, not demand.
 * Last-owner release only enqueues a slot. `reap_pending()` performs the
 * deferred release at a maintenance point, which may be called by the manager
 * or by a runtime frame boundary.
 */
class slot_table final : public std::enable_shared_from_this<slot_table> {
public:
  slot_table() = default;
  ~slot_table() = default;
  slot_table(const slot_table&) = delete;
  slot_table(slot_table&&) = delete;
  slot_table& operator=(const slot_table&) = delete;
  slot_table& operator=(slot_table&&) = delete;

  /**
   * @brief Create an unbound bindless slot and return its first owning handle.
   *
   * The slot has no URI and no current version. The returned handle contributes
   * the first logical owner/demand reference.
   *
   * @return Owning handle to the new bindless slot
   * @throw std::bad_alloc When allocating the slot record fails
   */
  [[nodiscard]] anchor_handle make_anchor();

  /**
   * @brief Return an owning anchor for a URI-bound slot.
   *
   * A URI slot has one stable identity for the table lifetime. The first
   * request creates an unbound URI slot; later requests return anchors to the
   * same slot. The URI may not have a committed recipe yet or may currently be
   * intermediate; the table stores identity/demand, while the manager decides
   * when the URI may be loaded or published.
   *
   * @param resource_uri Valid URI managed by this table
   * @return Owning anchor to the URI slot
   * @throw std::invalid_argument When @p resource_uri is invalid
   */
  [[nodiscard]] anchor_handle make_anchor(uri resource_uri);

  /**
   * @brief Ensure that a URI-bound slot exists for @p resource_uri.
   *
   * Does not create an owner and does not change the slot's current version.
   *
   * @param resource_uri Valid URI managed by this table
   * @throw std::invalid_argument When @p resource_uri is invalid
   */
  void ensure_uri_slot(uri resource_uri);

  /**
   * @brief Whether a URI slot exists and has at least one owning anchor.
   *
   * @param resource_uri URI to inspect
   * @return True when the table has a URI slot with a live anchor owner
   */
  [[nodiscard]] bool uri_slot_has_owners(uri resource_uri) const {
    const std::lock_guard lock(mutex_);
    const auto entry = uri_slots_.find(resource_uri);
    return entry != uri_slots_.end() && entry->second->owner_count() != 0;
  }

  /**
   * @brief Number of owning anchors for the URI slot.
   *
   * @param resource_uri URI to inspect
   * @return Owner count, or 0 when the URI has no slot
   */
  [[nodiscard]] std::size_t uri_owner_count(uri resource_uri) const {
    const std::lock_guard lock(mutex_);
    const auto entry = uri_slots_.find(resource_uri);
    return entry == uri_slots_.end() ? 0 : entry->second->owner_count();
  }

  /**
   * @brief Current published owner of a URI slot without creating demand.
   *
   * The returned record keeps the concrete version alive independently of the
   * slot. This is a read-only lookup: it never creates a slot, adds an owner,
   * or changes the current version.
   *
   * @param resource_uri URI to inspect
   * @return Current concrete owner, or null when absent/unloaded
   */
  [[nodiscard]] std::shared_ptr<const shared_owner> published_owner(uri resource_uri) const {
    const std::lock_guard lock(mutex_);
    const auto entry = uri_slots_.find(resource_uri);
    return entry == uri_slots_.end() ? nullptr : entry->second->current_version_;
  }

  /**
   * @brief Retire an unowned URI slot after its recipe loses terminal role.
   *
   * Removes the URI mapping and slot record, releases the current version, and
   * removes the slot from the pending-release queue when it was queued. A slot
   * with live anchor owners is left intact
   * and reported as not retired so the caller can reject the role change.
   *
   * @param resource_uri URI whose terminal slot should be removed
   * @return True when the slot is absent or was removed; false when live
   *         anchor owners prevent retirement
   */
  [[nodiscard]] bool retire_uri_slot(uri resource_uri);

  /**
   * @brief Publish a concrete version produced for a URI-bound slot.
   *
   * Only the manager/load commit path calls this entry point. Missing URI
   * slots are created; the slot stays bound to the same stable identity.
   *
   * @param resource_uri URI whose produced version should be published
   * @param owner Concrete shared version; must be non-null
   * @throw std::invalid_argument When inputs are invalid
   */
  void publish(uri resource_uri, std::shared_ptr<const shared_owner> owner);

  /**
   * @brief Whether @p anchor currently resolves to a concrete version.
   *
   * @param anchor Anchor to inspect
   * @return True when this table's slot has a current shared_owner
   */
  [[nodiscard]] bool has_current_version(const anchor_handle& anchor) const {
    if (!anchor.slot_) {
      return false;
    }

    const std::lock_guard lock(mutex_);
    if (!owns(*anchor.slot_)) {
      return false;
    }
    return anchor.slot_->current_version_ != nullptr;
  }

  /**
   * @brief Count current resource availability across @p anchors.
   *
   * Empty, foreign, and duplicate slot records are ignored. Bindless and URI
   * anchors are counted alike because this is a resource statistic, not a
   * loading view.
   *
   * @param anchors Candidate anchors to count
   * @return Distinct supported anchor count, ready count, and missing count
   */
  [[nodiscard]] anchor_statistics statistics(std::span<const anchor_handle> anchors) const;

  /**
   * @brief Create a ready bindless slot around an initial version.
   *
   * @param owner Concrete shared version; must be non-null
   * @return Owning handle to the new bindless slot
   * @throw std::invalid_argument When @p owner is null
   * @throw std::bad_alloc When allocating the slot record fails
   */
  [[nodiscard]] anchor_handle adopt(std::shared_ptr<const shared_owner> owner);

  /**
   * @brief Replace the current version of a bindless slot.
   *
   * Only a non-empty handle belonging to this table and bound to a bindless
   * slot is accepted. URI-bound slots are published only by the manager/loader
   * path. The previous version is retained by existing snapshots/shared_handle
   * values; this table releases only its own reference.
   *
   * @param anchor Owning handle to the target bindless slot
   * @param owner New concrete version; must be non-null
   * @throw std::invalid_argument When the handle is empty/foreign/not bindless or
   *        @p owner is null
   */
  void publish(const anchor_handle& anchor, std::shared_ptr<const shared_owner> owner);

  /**
   * @brief Observe one anchor's current resource availability.
   *
   * @param anchor Anchor to query
   * @return `ready` with a current version, `unbound` without one, or
   *         `invalid` for an empty/foreign handle
   */
  [[nodiscard]] anchor_status query(const anchor_handle& anchor) const {
    if (!anchor.slot_) {
      return { anchor_state::invalid };
    }

    const std::shared_ptr<slot> target = anchor.slot_;
    const std::lock_guard lock(mutex_);
    if (!owns(*target)) {
      return { anchor_state::invalid };
    }
    return { target->current_version_ != nullptr ? anchor_state::ready : anchor_state::unbound };
  }

  /**
   * @brief Pin the current versions of @p anchors at one table cut.
   *
   * Empty and foreign handles are ignored. Every accepted anchor gets an entry
   * in the returned immutable map, using null when it has no current version.
   * Anchors are deduplicated by stable slot id. The pin does not add owners or
   * demand and does not keep the table alive.
   *
   * @param anchors Anchors to pin
   * @return Immutable snapshot data
   * @throw std::bad_alloc When allocating the snapshot map fails
   */
  [[nodiscard]] std::shared_ptr<const snapshot_data> pin(std::span<const anchor_handle> anchors) const;

  /**
   * @brief Enqueue a slot whose last owner was released.
   *
   * This function is noexcept because it is called from an anchor_handle
   * destructor. It uses the slot's intrusive release link, so queueing does not
   * allocate. Duplicate requests and slots with live owners are ignored.
   *
   * @param slot Slot whose owner count became zero; may be null
   */
  void request_release(const std::shared_ptr<slot>& slot) noexcept;

  /**
   * @brief Drain the pending-release list at a safe maintenance point.
   *
   * Under the table lock the function re-checks each slot's owner count.
   * Slots that gained an owner are skipped. A bindless slot with no remaining
   * owner is removed from the registry; a URI-bound slot keeps its stable
   * identity but loses its current version. Released shared_owner references
   * are destroyed after the table lock is released.
   *
   * @throw std::bad_alloc Before mutating state when temporary release
   *        bookkeeping cannot be allocated
   */
  void reap_pending();

  /** @brief Current published table generation. */
  [[nodiscard]] generation_type generation() const noexcept { return generation_.load(std::memory_order_acquire); }

private:
  /**
   * @brief Allocate one slot record with a process-unique id.
   *
   * @param binding Update source classification
   * @param resource_uri URI for uri slots, or invalid for bindless
   * @return New slot; not yet inserted into the table
   */
  [[nodiscard]] std::shared_ptr<slot> make_slot(slot_binding_kind binding, uri resource_uri);

  /**
   * @brief Find or create a URI slot while the table lock is held.
   *
   * @param resource_uri Valid URI managed by this table
   * @return Stable URI slot
   */
  [[nodiscard]] std::shared_ptr<slot> ensure_uri_slot_locked(uri resource_uri);

  /**
   * @brief Whether @p slot belongs to this table.
   *
   * @param slot Slot to test
   * @return True when the slot's weak table reference still points here
   */
  [[nodiscard]] bool owns(const slot& candidate) const noexcept {
    const std::shared_ptr<slot_table> owner = candidate.table().lock();
    return owner.get() == this;
  }

  /** @brief Serializes current versions, registry, and release bookkeeping. */
  mutable std::mutex mutex_;

  /** @brief Registry of all live slots, including those pending release. */
  std::unordered_map<std::uint64_t, std::shared_ptr<slot>> slots_;

  /** @brief URI to stable uri slot; guarded by the table mutex. */
  std::unordered_map<uri, std::shared_ptr<slot>> uri_slots_;

  /** @brief Head of the intrusive deferred-release list. */
  slot* pending_head_ = nullptr;

  /** @brief Monotonic table version; advanced by version changes. */
  std::atomic<generation_type> generation_{ initial_generation };
};

} // namespace cyberverse::resource::detail
