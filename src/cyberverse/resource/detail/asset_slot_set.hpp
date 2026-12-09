/**
 * @file asset_slot_set.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal URI-keyed asset-slot storage used by the manager state
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <unordered_map>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/detail/asset_slot.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"

namespace cyberverse {
namespace resource {
namespace detail {

/**
 * @brief Internal URI-keyed storage of asset slots.
 *
 * The set owns one `asset_slot` per tracked asset URI and the manager's
 * published-data generation. It deliberately contains no mutex: the owning
 * `manager::state::mutex` serializes access. All methods except `generation()`
 * require that lock:
 * - `find`, `contains`, `size`, `use_count`, and `data_of` require a shared or
 *   unique lock;
 * - `find_or_create`, `publish`, and `advance_generation` require a unique
 *   lock.
 *
 * `generation()` is an atomic load and is safe without the state lock. The
 * future publication pass replaces a slot's data and advances the generation
 * while holding the state unique lock, so readers that copy values under the
 * shared lock observe one consistent table version.
 *
 * The set is non-copyable/non-movable because slots are shared with leases and
 * because the generation is atomic. It does not outlive its owning manager.
 */
class asset_slot_set {
public:
  /** @brief URI to stable shared slot map. */
  using slot_map = std::unordered_map<uri, std::shared_ptr<asset_slot>>;

  asset_slot_set() = default;
  ~asset_slot_set() = default;
  asset_slot_set(const asset_slot_set&) = delete;
  asset_slot_set(asset_slot_set&&) = delete;
  asset_slot_set& operator=(const asset_slot_set&) = delete;
  asset_slot_set& operator=(asset_slot_set&&) = delete;

  /**
   * @brief Look up the slot for @p target.
   *
   * @param target URI to look up
   * @return Shared slot, or null when no slot exists
   *
   * @pre The owning manager state lock is held
   */
  [[nodiscard]] std::shared_ptr<asset_slot> find(uri target) const noexcept {
    const auto slot_entry = slots_.find(target);
    return slot_entry == slots_.end() ? nullptr : slot_entry->second;
  }

  /**
   * @brief Find or create the slot for @p target.
   *
   * Allocation happens before insertion, so a failed allocation leaves no null
   * map entry. The caller must hold the state unique lock to serialize
   * insertion.
   *
   * @param target URI whose slot should be created or found
   * @return Shared slot owned by this set and shared with leases
   *
   * @pre The owning manager state unique lock is held
   * @throw std::bad_alloc When allocating the slot or inserting it fails
   */
  [[nodiscard]] std::shared_ptr<asset_slot> find_or_create(uri target);

  /**
   * @brief Whether a slot exists for @p target.
   *
   * @param target URI to query
   * @return True when the slot set contains @p target
   *
   * @pre The owning manager state lock is held
   */
  [[nodiscard]] bool contains(uri target) const noexcept { return slots_.contains(target); }

  /**
   * @brief Number of tracked slots.
   *
   * @return Slot count, including unloaded slots
   *
   * @pre The owning manager state lock is held
   */
  [[nodiscard]] std::size_t size() const noexcept { return slots_.size(); }

  /**
   * @brief Current demand count of @p target's slot.
   *
   * @param target URI to query
   * @return Live lease demand count, or 0 when no slot exists
   *
   * @pre The owning manager state lock is held
   */
  [[nodiscard]] std::size_t use_count(uri target) const noexcept {
    const auto slot_entry = slots_.find(target);
    return slot_entry == slots_.end() ? 0 : slot_entry->second->use_count();
  }

  /**
   * @brief Published data of @p target_slot, which may be null.
   *
   * @param target_slot Slot to inspect; may be null
   * @return Published data, or null when @p target_slot is null/unloaded
   *
   * @pre The owning manager state lock is held
   */
  [[nodiscard]] static std::shared_ptr<asset_data> data_of(const std::shared_ptr<asset_slot>& target_slot) noexcept {
    return target_slot == nullptr ? nullptr : target_slot->data_;
  }

  /**
   * @brief Generation of the published asset-data table.
   *
   * @return Table generation; `initial_generation` before any publication
   */
  [[nodiscard]] generation_type generation() const noexcept { return generation_.load(std::memory_order_acquire); }

  /**
   * @brief Replace the published data of @p target and create its slot if
   * needed.
   *
   * Publication creates the slot when needed. The data assignment itself is
   * noexcept, but slot allocation may throw.
   *
   * @param target URI whose data is published
   * @param data New immutable published value; may be null to unload
   *
   * @pre The owning manager state unique lock is held
   *
   * @throw std::bad_alloc When creating a missing slot fails
   */
  void publish(uri target, std::shared_ptr<asset_data> data);

  /**
   * @brief Advance the published-data generation by one.
   *
   * Called once after a batch of `publish()` calls so readers observe one new
   * table version per commit.
   *
   * @pre The owning manager state unique lock is held
   *
   */
  void advance_generation() noexcept;

private:
  /** @brief One shared slot per tracked asset URI. */
  slot_map slots_;

  /** @brief Atomic epoch of the published asset-data table. */
  std::atomic<generation_type> generation_{ initial_generation };
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
