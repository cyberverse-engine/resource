/**
 * @file anchor_handle.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Owning, type-erased handle to one stable logical resource slot.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <memory>
#include <utility>

namespace cyberverse::resource {

class manager;
class anchor_set;
class snapshot;

namespace detail {
class slot;
class slot_table;
} // namespace detail

/**
 * @brief Observable source state of one logical resource slot.
 *
 * `invalid` is returned for an empty handle or a handle from another manager.
 * `unbound` means the slot has no current content version. `ready` means a
 * current version exists. Loading progress and request failures belong to the
 * returned load handle, not to an anchor or slot.
 */
enum class anchor_state : std::uint8_t {
  invalid = 0,
  unbound,
  ready,
};

/**
 * @brief Non-owning snapshot of one anchor's resource availability.
 *
 * The status is an observation. Renderers should use a pinned snapshot for
 * content and re-read the state before treating it as current.
 */
struct anchor_status {
  /** @brief Current source/availability state. */
  anchor_state state = anchor_state::invalid;
};

/**
 * @brief Owning handle to one stable logical resource slot.
 *
 * An anchor_handle keeps the slot record alive and contributes one logical
 * owner/demand reference. Copies add an owner; moving transfers it; destroying
 * the last handle releases the demand and makes the slot eligible for
 * deferred reclamation.
 *
 * The handle is intentionally opaque: it has no get/operator-> and does not
 * expose a concrete resource version. Content is obtained only through a
 * snapshot created for this handle. It does not carry a URI or content kind
 * and may refer to a URI-bound terminal resource or a resource published
 * through the bindless path.
 * resource.
 *
 * A default-constructed handle is empty. All operations on an empty handle
 * yield empty/`invalid` results where possible.
 */
class anchor_handle final {
public:
  /** @brief Create an empty handle. */
  anchor_handle() noexcept = default;

  /**
   * @brief Copy @p other, adding one logical owner/demand reference.
   *
   * @param other Handle to copy; may be empty
   */
  anchor_handle(const anchor_handle& other) noexcept : slot_(other.slot_) { retain(); }

  /**
   * @brief Move @p other without changing the owner count.
   *
   * @param other Handle to move from; becomes empty
   */
  anchor_handle(anchor_handle&& other) noexcept = default;

  /**
   * @brief Replace this handle by a copy of @p other.
   *
   * Releases the current owner before retaining the copied slot.
   *
   * @param other Handle to copy; may be empty
   * @return `*this`
   */
  anchor_handle& operator=(const anchor_handle& other) noexcept {
    if (this != &other) {
      release();
      slot_ = other.slot_;
      retain();
    }
    return *this;
  }

  /**
   * @brief Replace this handle by moving @p other.
   *
   * Releases the current owner; @p other becomes empty without a second owner
   * change.
   *
   * @param other Handle to move from
   * @return `*this`
   */
  anchor_handle& operator=(anchor_handle&& other) noexcept {
    if (this != &other) {
      release();
      slot_ = std::move(other.slot_);
    }
    return *this;
  }

  /**
   * @brief Release this logical owner.
   *
   * Dropping the last owner only makes the slot eligible for reclamation; a
   * manager maintenance point performs the actual release. Versions retained
   * by snapshots or shared_handle values remain alive.
   */
  ~anchor_handle() { release(); }

  /** @brief Whether this handle refers to a slot. */
  [[nodiscard]] explicit operator bool() const noexcept { return slot_ != nullptr; }

private:
  friend class manager;
  friend class anchor_set;
  friend class snapshot;
  friend class detail::slot_table;

  /**
   * @brief Wrap an existing slot and register one logical owner.
   *
   * @param slot Stable slot to retain; must be non-null
   */
  explicit anchor_handle(std::shared_ptr<detail::slot> slot) noexcept : slot_(std::move(slot)) { retain(); }

  /** @brief Release the current owner and clear this handle. */
  void release() noexcept;

  /** @brief Register one owner on the current slot, when non-empty. */
  void retain() noexcept;

  /** @brief Stable slot identity used by snapshot lookup. */
  [[nodiscard]] std::uint64_t slot_id() const noexcept;

  /** @brief Stable slot shared by this handle; null for an empty handle. */
  std::shared_ptr<detail::slot> slot_;
};

} // namespace cyberverse::resource
