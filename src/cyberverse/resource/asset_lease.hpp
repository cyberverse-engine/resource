/**
 * @file asset_lease.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief RAII demand lease over a set of assets
 * @version 0.2
 * @date 2026-12-07
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <unordered_map>

#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {

namespace detail {

class asset_slot;

} // namespace detail

/**
 * @brief RAII demand lease that keeps a set of assets above zero demand.
 *
 * A lease owns one demand reference per leased URI. Constructing the lease with
 * a new entry (through `manager::acquire`) increments that slot's
 * `use_count()`; destroying the lease decrements every entry. Copying the lease
 * copies every entry and therefore adds one demand reference per URI, moving it
 * transfers the entries without changing any count, and `merge()` folds another
 * lease into this one.
 *
 * The lease is a set keyed by URI: it holds at most one demand reference per
 * URI. Duplicate acquirement attempts collapse into the existing entry.
 * A copying merge is an idempotent union: an entry already present in this
 * lease is kept, and the source keeps its own reference. A moving merge
 * consumes the source completely: missing URIs transfer their reference, while
 * duplicate URIs release the source's reference and are removed from it, so the
 * moved-from lease is empty on success.
 *
 * The referenced `detail::asset_slot` objects are owned through
 * `std::shared_ptr` and are intentionally never exposed: callers can only test
 * membership, merge, erase, and observe the number of leased URIs. A lease may
 * outlive the manager that created it; the shared ownership keeps the slots
 * alive, and the lease destructor only performs atomic demand decrements.
 *
 * Removing demand (`erase`, destruction) never releases the published asset data
 * or removes the slot from the manager's map: that is reserved for the manager's
 * future update pass, under its write lock, when `use_count() == 0`. Reaping is
 * not implemented in this stage.
 *
 * Thread safety: no method is synchronized. Use one lease from one thread, or
 * serialize externally. The demand counts themselves are atomic; the lease's
 * URI map is not. Merging is assumed to involve leases obtained from the same
 * manager; if two managers produced the same URI, the destination's existing
 * slot wins and a copying source keeps its duplicate reference, while a moved
 * source releases it.
 *
 * Copying and merging allocate map storage, so they may throw `std::bad_alloc`.
 * Moves and erases do not allocate. `release()` and `erase()` never throw.
 */
class asset_lease {
public:
  /** @brief Create an empty lease that references no slot. */
  asset_lease() noexcept = default;

  /**
   * @brief Copy @p other, adding one demand reference per leased URI.
   *
   * @param other Lease to copy; may be empty
   *
   * @throw std::bad_alloc When copying the URI map fails; already-added demand
   *        references are rolled back before the exception escapes
   */
  asset_lease(const asset_lease& other);

  /**
   * @brief Move @p other; the counts are unchanged and @p other becomes empty.
   *
   * @param other Lease to move from
   */
  asset_lease(asset_lease&& other) noexcept;

  /**
   * @brief Replace this lease with a copy of @p other.
   *
   * @param other Lease to copy; may be empty
   * @return `*this`
   *
   * @throw std::bad_alloc When copying the URI map fails; `*this` is unchanged
   *        in that case
   */
  asset_lease& operator=(const asset_lease& other);

  /**
   * @brief Replace this lease by moving @p other.
   *
   * @param other Lease to move from; becomes empty
   * @return `*this`
   */
  asset_lease& operator=(asset_lease&& other) noexcept;

  /** @brief Release every leased URI, decrementing each slot's use count. */
  ~asset_lease();

  /**
   * @brief Whether this lease references at least one slot.
   *
   * @return True when the lease map is non-empty
   */
  [[nodiscard]] bool is_attached() const noexcept { return !slots_.empty(); }

  /**
   * @brief Number of distinct URIs leased by this object.
   *
   * @return Leased URI count
   */
  [[nodiscard]] std::size_t size() const noexcept { return slots_.size(); }

  /**
   * @brief Whether @p target is leased by this object.
   *
   * @param target URI to query
   * @return True when this lease holds a demand reference for @p target
   */
  [[nodiscard]] bool contains(uri target) const noexcept { return slots_.contains(target); }

  /**
   * @brief Release the demand reference for @p target, if present.
   *
   * The call is idempotent and never removes the slot from the manager. It does
   * not release the slot's published asset data.
   *
   * @param target URI whose demand should be released
   */
  void erase(uri target) noexcept;

  /**
   * @brief Release the demand reference for every URI in @p targets.
   *
   * Missing URIs and duplicates are ignored. The call is idempotent and never
   * removes assets from the manager.
   *
   * @param targets URIs whose demand should be released
   */
  void erase(std::span<const uri> targets) noexcept;

  /**
   * @brief Add a copy of every URI leased by @p other that this lease lacks.
   *
   * Existing URIs are kept and do not gain another demand reference, so the
   * merge is idempotent. @p other is unchanged and still owns its demand
   * references.
   *
   * @param other Lease to copy from; may be empty
   *
   * @throw std::bad_alloc When allocating the merged entries fails. Entries
   *        merged before the exception remain in this lease (basic guarantee).
   */
  void merge(const asset_lease& other);

  /**
   * @brief Consume @p other, transferring missing URIs and dropping duplicates.
   *
   * Missing URIs transfer their demand reference without changing any count.
   * For a URI already present in this lease, the source's duplicate reference
   * is released and its entry removed; this lease keeps its existing entry.
   * On success @p other is empty, so a moved-from lease is always detached.
   *
   * @param other Lease to move from; becomes empty on success
   *
   * @throw std::bad_alloc When allocating a transferred entry fails. Entries
   *        processed before the exception stay consumed (basic guarantee).
   */
  void merge(asset_lease&& other);

private:
  friend class manager;

  /**
   * @brief Lease @p target_slot under @p target and add one demand reference.
   *
   * Called only by `manager`, which uses it to build the lease returned by
   * `acquire`. An already-present URI is ignored.
   *
   * @param target URI of the slot
   * @param target_slot Slot to lease; must not be null
   *
   * @throw std::bad_alloc When inserting the map entry fails
   */
  void add(uri target, const std::shared_ptr<detail::asset_slot>& target_slot);

  /** @brief Release every leased URI and clear the map. */
  void release() noexcept;

  /** @brief One demand reference per distinct leased URI. */
  std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_;
};

} // namespace resource
} // namespace cyberverse
