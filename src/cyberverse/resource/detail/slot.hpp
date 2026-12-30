/**
 * @file slot.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal logical resource slot record.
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
#include <utility>

#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse::resource::detail {

class slot_table;

/**
 * @brief How a slot obtains its identity and new content versions.
 *
 * `uri` slots are bound to a managed URI and are updated only through the
 * recipe/load path. `bindless` slots have no URI binding and are created and
 * published directly by their owner. In this resource model, "bindless" means
 * "not bound to a URI"; it is unrelated to GPU bindless descriptors.
 */
enum class slot_binding_kind : std::uint8_t {
  uri = 0,
  bindless,
};

/**
 * @brief Internal record for one stable logical resource.
 *
 * A slot is shared by the manager-owned table and every owning
 * anchor_handle. Anchor copies update `owner_count_` atomically; the table
 * serializes the current version and release bookkeeping with its own mutex.
 * The slot does not expose its current version to consumers; only a pinned
 * snapshot can hand out a fixed shared_handle.
 *
 * `current_version_` is type-erased as shared_owner. A null value means the
 * slot has no content version. Replacing it never mutates an older version;
 * old versions remain alive through snapshots and shared_handle copies.
 *
 * The release list link and queued flag are guarded by the owning table. The
 * slot stores no loading state. Load requests and their progress, completion,
 * cancellation, and errors belong to the load coordinator and the handle it
 * returns, never to this resource record. The slot object is kept alive by
 * table registry references and anchor handles.
 */
class slot final {
public:
  /**
   * @brief Create one slot record.
   *
   * @param table Owning table; weak so anchor handles remain memory-safe after
   *              the manager/table is destroyed
   * @param id Process-unique slot identity
   * @param binding Update source classification
   * @param resource_uri URI for a uri slot, or an invalid uri for bindless
   */
  slot(std::weak_ptr<slot_table> table, std::uint64_t id, slot_binding_kind binding, uri resource_uri = {}) noexcept
      : table_(std::move(table)), id_(id), binding_(binding), resource_uri_(resource_uri) {}

  slot(const slot&) = delete;
  slot(slot&&) = delete;
  slot& operator=(const slot&) = delete;
  slot& operator=(slot&&) = delete;
  ~slot() = default;

  /** @brief Stable slot identity. */
  [[nodiscard]] std::uint64_t id() const noexcept { return id_; }

  /** @brief Update source classification. */
  [[nodiscard]] slot_binding_kind binding() const noexcept { return binding_; }

  /** @brief URI identity for uri slots; invalid for bindless slots. */
  [[nodiscard]] uri resource_uri() const noexcept { return resource_uri_; }

  /** @brief Owning table, or an empty weak reference after table destruction. */
  [[nodiscard]] std::weak_ptr<slot_table> table() const noexcept { return table_; }

  /** @brief Number of owning anchor_handle instances. */
  [[nodiscard]] std::size_t owner_count() const noexcept { return owner_count_.load(std::memory_order_acquire); }

  /** @brief Register one logical owner; called only by anchor_handle. */
  void add_owner() noexcept { owner_count_.fetch_add(1, std::memory_order_relaxed); }

  /**
   * @brief Release one logical owner.
   *
   * @return True when this release changed the count from one to zero
   */
  [[nodiscard]] bool remove_owner() noexcept { return owner_count_.fetch_sub(1, std::memory_order_acq_rel) == 1; }

private:
  friend class slot_table;

  /** @brief Owning table, used only to locate the release queue. */
  std::weak_ptr<slot_table> table_;

  /** @brief Process-unique, never-reused identity. */
  std::uint64_t id_ = 0;

  /** @brief Binding source classification; immutable for the slot lifetime. */
  slot_binding_kind binding_ = slot_binding_kind::bindless;

  /** @brief URI identity; invalid for a bindless slot. */
  uri resource_uri_;

  /** @brief Logical owner count; atomic because anchor copies may race. */
  std::atomic<std::size_t> owner_count_{ 0 };

  /** @brief Current content version; guarded by the table mutex. */
  std::shared_ptr<const shared_owner> current_version_;

  /** @brief Whether this slot is currently in the table's release list. */
  bool release_queued_ = false;

  /** @brief Intrusive release-list link; guarded by the table mutex. */
  slot* next_pending_ = nullptr;
};

} // namespace cyberverse::resource::detail
