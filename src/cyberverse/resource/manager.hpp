/**
 * @file manager.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Top-level resource manager facade
 * @version 0.8
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <atomic>
#include <concepts>
#include <cstddef>
#include <memory>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/recipe.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"
#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse {
namespace resource {

namespace detail {

class asset_slot;

} // namespace detail

/**
 * @brief Top-level facade that owns every asset slot and publishes asset data.
 *
 * The manager is the only component that creates slots and the only component
 * that may publish, replace, or release an asset slot's current
 * `std::shared_ptr<asset_data>`. Slots are held through
 * `std::shared_ptr<detail::asset_slot>` in one URI-keyed map; the managed
 * read-write lock protects the map and each slot's `data_`, while each slot's
 * demand count and the manager generation are atomics. Leases share ownership
 * of the slots, so they may outlive the manager; the manager must outlive every
 * call made through it and every `asset_set` bound to it.
 *
 * Demand and loading are one operation now: `acquire()` registers demand
 * synchronously and returns a tuple of the demand lease and a non-owning
 * `runtime::execution::handle` observing the background load it starts. The
 * load pass is not implemented in this stage, so the handle is currently
 * unattached. The lease holds at most one demand reference per distinct URI.
 *
 * Observation is split into three entry points:
 * - `get(uri)` returns the current asset data of one asset.
 * - `get(range, out_generation)` returns one current value per requested URI and
 *   optionally writes the manager generation observed under the same lock.
 * - `compute_updates(range)` compares caller-held `shared_ptr<asset_data>`
 *   pointers with the manager's current values and returns only the changed
 *   entries as an `updates_diff`.
 *
 * Acquire locking: the common case (slot already exists) takes only the shared
 * lock and fills the lease there. Only a missing slot upgrades to the unique
 * lock to insert the map entry. The bulk overload keeps the shared lock while
 * every target is present and upgrades once at the first miss; the demand
 * references taken before the hand-off keep their slots out of the reaping
 * pass. If a future profile shows a very large bulk acquire stalling a frame,
 * add a chunked synchronous API rather than an asynchronous acquire.
 *
 * Locking:
 * - `get()` (single and range), `compute_updates()`, `contains()`,
 *   `asset_count()`, and `use_count()` take the shared lock.
 * - `acquire()` uses the shared fast path above and takes the unique lock only
 *   to create missing slots.
 * - The future publish and reaping paths take the unique lock. They replace a
 *   slot's `data_` and increment `generation_` inside that lock, so a reader
 *   that copies a value under the shared lock sees a consistent pair.
 * - `generation()` is a lock-free atomic load.
 *
 * Versions and reaping: `generation_` is the epoch of the manager's published
 * asset-data table. A future publication pass increments it under the unique
 * lock and stores the new `asset_data` in the slot. Values do not carry a
 * generation themselves: `compute_updates` detects a change by comparing
 * `std::shared_ptr<asset_data>` identity, so republishing a URI always produces
 * a new pointer. A slot with demand count zero is not reaped by a lease
 * destructor (that would race with readers); the future update pass releases
 * the data and erases the map entry under the unique lock. That pass is not
 * implemented in this stage, so releasing a lease currently leaves the slot in
 * the map.
 *
 * Stage boundary: acquire, `get`, `compute_updates`, `contains`, `generation`,
 * `asset_count`, and `use_count` are implemented as in-memory
 * reads/bookkeeping. Loading, recipe evaluation, asset-data publication
 * (including generation bumps), and reaping are not implemented; acquire
 * returns an unattached load observer instead of starting a real task.
 *
 * Recipe storage: the manager owns a private `recipe_graph`. This stage
 * deliberately exposes no recipe registration or query API; the update pass
 * that consumes the graph is part of the next stage.
 *
 * Lifecycle: `asset_set` and every acquire call require a live manager. A lease
 * shares ownership of its slots through `detail::asset_slot`'s `shared_ptr`, so
 * a lease may outlive the manager and remains safe to destroy; the manager must
 * not be accessed through a dangling pointer after destruction.
 *
 * Thread safety: the query and acquire methods are safe for concurrent
 * callers. No background thread or task is started in this stage.
 *
 * The trivial observers (constructors/destructor, `get(uri)`, the range `get`
 * and `compute_updates` templates, `contains`, `generation`, `asset_count`)
 * are inline here; `latest_data_of()` lets those inline readers use the
 * incomplete `detail::asset_slot` without exposing the detail header, and it
 * lives in `manager.cpp`. `find_or_create_slot_locked`, `use_count`, and the
 * acquire overloads also live in `manager.cpp`.
 */
class manager {
public:
  manager() = default;

  manager(const manager&) = delete;
  manager(manager&&) = delete;
  manager& operator=(const manager&) = delete;
  manager& operator=(manager&&) = delete;
  ~manager() = default;

  /**
   * @brief Current published asset data of @p target.
   *
   * The returned shared_ptr keeps the data version alive independently of the
   * slot, so a replacement never invalidates it. The call does not register
   * demand; callers that must keep an asset loaded across updates should
   * acquire a lease through `acquire()` or an `asset_set`.
   *
   * @param target URI to query
   * @return Published asset data, or null when the slot does not exist or has
   *         not been loaded yet
   */
  [[nodiscard]] std::shared_ptr<asset_data> get(uri target) const {
    std::shared_lock lock(mutex_);
    auto slot_entry = slots_.find(target);
    return slot_entry == slots_.end() ? nullptr : latest_data_of(slot_entry->second);
  }

  /**
   * @brief Current asset data of every URI in an input range at one generation.
   *
   * Accepts any input range whose value type is `uri` (span, array, vector,
   * ...), so callers can pass a demand collection without materializing a
   * contiguous copy. A single shared lock covers the generation and every
   * requested entry, so all values belong to the same published generation.
   * Missing or unloaded slots map to null; duplicates collapse because the
   * result is keyed by URI. The call does not register demand and never creates
   * a slot.
   *
   * @tparam Range Input range with `uri` values
   * @param targets URIs to query
   * @param out_generation When non-null, receives the generation observed with
   *        the returned values
   * @return One value per unique requested URI, null when missing/unloaded
   *
   * @throw std::bad_alloc When building the result map fails
   */
  template <std::ranges::input_range Range>
    requires std::same_as<std::ranges::range_value_t<Range>, uri>
  [[nodiscard]] std::unordered_map<uri, std::shared_ptr<asset_data>>
  get(Range&& targets, generation_type* out_generation = nullptr) const {
    std::shared_lock lock(mutex_);

    const generation_type generation = generation_.load(std::memory_order_acquire);
    if (out_generation != nullptr) {
      *out_generation = generation;
    }

    std::unordered_map<uri, std::shared_ptr<asset_data>> data;
    if constexpr (std::ranges::sized_range<Range>) {
      data.reserve(static_cast<std::size_t>(std::ranges::size(targets)));
    }
    for (const uri target : targets) {
      auto slot_entry = slots_.find(target);
      data.emplace(target, slot_entry == slots_.end() ? nullptr : latest_data_of(slot_entry->second));
    }
    return data;
  }

  /** @brief Difference between caller-held asset data and current values. */
  struct updates_diff {
    /** @brief Generation observed together with the changed values. */
    generation_type generation = initial_generation;
    /**
     * @brief Changed entries keyed by URI; null means no current data.
     *
     * An entry is present exactly when the URI's current published data
     * pointer differs from the held pointer supplied by the caller.
     */
    std::unordered_map<uri, std::shared_ptr<asset_data>> updated;
  };

  /**
   * @brief Difference between caller-held asset data and current values.
   *
   * `updated` contains one entry for every input URI whose current published
   * `std::shared_ptr<asset_data>` differs from the pointer supplied by the
   * caller. The comparison is by pointer identity, not by content: asset data
   * is immutable and every publication produces a new value, so the same
   * pointer means "unchanged" and a different pointer (including null) means
   * "changed". A null held pointer means the caller holds no data for that URI,
   * so a currently unloaded URI (null) produces no entry. The mapped value is
   * the manager's current data and may be null: a null entry means the URI is
   * currently unloaded and the caller should clear its held value while keeping
   * the demand/URI.
   *
   * Unchanged URIs are omitted, so a caller that already holds most values pays
   * only for the changed entries. The input range is traversed once and is never
   * copied or materialized: callers such as `asset_set` can pass their own
   * URI-to-asset-data map directly.
   *
   * @tparam Range Input range whose elements are convertible to
   *         `std::pair<uri, std::shared_ptr<asset_data>>`; URIs should be
   *         unique
   * @param held Held data per URI; null when no data is held
   * @return Manager generation plus one current value per changed URI
   *
   * @throw std::bad_alloc When building the result map fails
   */
  template <std::ranges::input_range Range>
    requires std::convertible_to<std::ranges::range_reference_t<Range>, std::pair<uri, std::shared_ptr<asset_data>>>
  [[nodiscard]] updates_diff compute_updates(Range&& held) const {
    std::shared_lock lock(mutex_);

    updates_diff result;
    result.generation = generation_.load(std::memory_order_acquire);
    for (auto&& entry : held) {
      const uri target = entry.first;

      auto slot_entry = slots_.find(target);
      std::shared_ptr<asset_data> current = slot_entry == slots_.end() ? nullptr : latest_data_of(slot_entry->second);
      if (current != entry.second) {
        result.updated.emplace(target, std::move(current));
      }
    }
    return result;
  }

  /**
   * @brief Whether a slot exists for @p target.
   *
   * A slot exists as soon as demand is registered for it, even if no data has
   * been loaded yet. Use `get() != nullptr` to test for loaded data.
   *
   * @param target URI to query
   * @return True when the slot is present in the manager map
   */
  [[nodiscard]] bool contains(uri target) const {
    std::shared_lock lock(mutex_);
    return slots_.contains(target);
  }

  /**
   * @brief Register demand for @p target, start a load, and return its lease.
   *
   * The common path takes only the shared lock and returns a lease holding the
   * existing slot. A missing slot upgrades to the unique lock to insert the map
   * entry. The returned handle observes the background load started by this
   * call; the load pass is not implemented in this stage, so the handle is
   * currently unattached. The lease hides its slot pointer; destroy it to drop
   * the demand.
   *
   * @param target URI to acquire
   * @return Demand lease for @p target plus a non-owning load observer
   *
   * @throw std::bad_alloc When creating the slot or the lease map entry fails
   */
  [[nodiscard]] std::tuple<asset_lease, runtime::execution::handle> acquire(uri target);

  /**
   * @brief Register demand for every distinct URI in @p targets and load them.
   *
   * Returns one lease containing one demand reference per distinct URI plus a
   * non-owning observer of the background load. Duplicate URIs (repeated in
   * the input) collapse into a single reference; call `acquire()` again if
   * independent demand references are required. The lease map has no
   * meaningful iteration order. The handle is currently unattached because the
   * load pass is not implemented.
   *
   * The shared lock is held while every target already exists. The first miss
   * releases it and continues under the unique lock, creating the remaining
   * slots; the demand references taken before the hand-off keep those slots out
   * of the reaping pass. If an allocation throws, the partially built lease is
   * destroyed and releases the counts already taken; newly created slots stay
   * in the map at zero demand.
   *
   * @param targets URIs to acquire
   * @return Demand lease for every distinct input URI plus a load observer
   *
   * @throw std::bad_alloc When creating a slot or a lease entry fails
   */
  [[nodiscard]] std::tuple<asset_lease, runtime::execution::handle> acquire(std::span<const uri> targets);

  /**
   * @brief Generation of the published asset-data table.
   *
   * @return Manager generation; `initial_generation` before any publication
   */
  [[nodiscard]] generation_type generation() const noexcept { return generation_.load(std::memory_order_acquire); }

  /**
   * @brief Number of assets currently tracked by the manager.
   *
   * One slot is tracked per asset URI, including assets that are not loaded yet.
   *
   * @return Asset count
   */
  [[nodiscard]] std::size_t asset_count() const {
    std::shared_lock lock(mutex_);
    return slots_.size();
  }

  /**
   * @brief Current demand count of the slot bound to @p target.
   *
   * This is the number of live `asset_lease` demand references on the slot. It
   * is a read-only diagnostic observer: the call does not register demand, does
   * not create a slot, and does not affect reaping.
   *
   * @param target URI to query
   * @return Demand count, or 0 when the slot does not exist
   */
  [[nodiscard]] std::size_t use_count(uri target) const;

private:
  /**
   * @brief Published asset data of @p target_slot, which may be null.
   *
   * Defined in `manager.cpp` so this public header can keep
   * `detail::asset_slot` incomplete while the inline `get` overloads still read
   * the current value.
   *
   * @param target_slot Slot to read; may be null
   * @return Published data, or null when the slot is unloaded
   *
   * @pre The manager lock (shared or unique) is held by the caller
   */
  [[nodiscard]] static std::shared_ptr<asset_data>
  latest_data_of(const std::shared_ptr<detail::asset_slot>& target_slot) noexcept;

  /**
   * @brief Find or insert the slot for @p target.
   *
   * Defined in `manager.cpp` because it needs the complete
   * `detail::asset_slot` type to allocate the shared slot.
   *
   * @param target URI whose slot should be created or found
   * @return Shared slot owned by the manager map and shared with leases
   *
   * @pre The manager's write lock is held
   *
   * @throw std::bad_alloc When allocating the slot or inserting it fails
   */
  [[nodiscard]] std::shared_ptr<detail::asset_slot> find_or_create_slot_locked(uri target);

  /** @brief Protects `slots_` and each slot's published `data_`. */
  mutable std::shared_mutex mutex_;

  /** @brief Every tracked slot, keyed by URI; ownership is shared with leases. */
  std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_;

  /**
   * @brief Private recipe storage.
   *
   * The update pass of the next stage consumes it. The API stage intentionally
   * exposes no registration or query entry point, so the member is currently
   * unused outside of construction.
   */
  [[maybe_unused]] recipe_graph recipes_;

  /** @brief Monotonic generation of the published asset-data table. */
  std::atomic<generation_type> generation_{ initial_generation };
};

} // namespace resource
} // namespace cyberverse
