/**
 * @file asset_set.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Demand set that tracks acquired asset data and publishes snapshots
 * @version 0.5
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <system_error>
#include <unordered_map>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"
#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse {
namespace resource {

class manager;

/**
 * @brief Demand set that tracks the current asset data of every acquired URI.
 *
 * An asset set owns one private `asset_lease` demand set and one
 * URI-to-`std::shared_ptr<asset_data>` map. Acquiring a URI registers demand
 * through the manager, merges the returned lease, and inserts the URI with a
 * null value; `update()` then refreshes the map from the manager by comparing
 * the held `shared_ptr<asset_data>` pointers. A null value means the URI is
 * acquired but has no published data yet.
 *
 * The set itself is mutable bookkeeping, not a consistency boundary: `get()`
 * reads the current map. `pin()` copies the map into a fresh immutable
 * `asset_set::snapshot` every time it is called, so a pinned view is stable
 * even while the set later acquires or updates. A pinned view owns its map and
 * values and may outlive the asset set and the manager.
 *
 * The manager must outlive the set; the private lease keeps the slots
 * themselves alive through shared ownership. Acquiring a URI that is already
 * present keeps its current value (it is not reset to null); the new demand is
 * merged into the lease without duplicating references.
 *
 * Thread safety: no method is internally synchronized. Use one asset set from
 * one thread, or serialize externally. A pinned `asset_set::snapshot` is
 * immutable and safe for concurrent reads. The set is move-only: copying would
 * duplicate demand leases and the tracked map.
 */
class asset_set {
public:
  /** @brief Non-owning observer of the load started by `acquire()`. */
  using load_handle_type = runtime::execution::handle<std::expected<void, std::error_code>>;

  /**
   * @brief Outcome of one `asset_set::update()`.
   *
   * Counts describe the set after the update has been applied. `updated`
   * reports whether at least one held entry changed during the call; an entry
   * whose current value became null is a change too.
   */
  struct update_result {
    /** @brief Whether at least one held entry changed during this update. */
    bool updated = false;
    /** @brief Manager generation observed by the update. */
    generation_type generation = initial_generation;
    /** @brief URIs acquired by the set after the update. */
    std::size_t acquired_count = 0;
    /** @brief Acquired URIs that currently have non-null asset data. */
    std::size_t loaded_count = 0;
    /** @brief Held entries whose value changed during this update. */
    std::size_t updated_count = 0;
    /** @brief Acquired URIs that still have no data. */
    std::size_t missing_count = 0;
  };

  /**
   * @brief Immutable URI-to-asset-data map pinned to one manager generation.
   *
   * A snapshot is the consistency boundary of the asset-data design: every
   * `get()` performed on the same snapshot reads the same published value,
   * even if the owning asset set later publishes a newer one. The snapshot
   * owns its map and the values in it, so it stays valid after the asset set
   * (or the manager) is destroyed.
   *
   * The map contains every URI demanded when the snapshot was published. A
   * null `shared_ptr` means that the URI is demanded but no data has been
   * published yet; `get()` returns null for it. The snapshot is therefore
   * still a complete picture of the asset set's demand set at that generation.
   *
   * Snapshots are values: copying or moving one is cheap (a shared_ptr plus a
   * generation), and a snapshot is safe for concurrent reads because nothing
   * can mutate it after publication. The owning `asset_set` is not thread-safe;
   * the snapshot is produced by `asset_set::pin()`.
   *
   * Callers that need a fresh snapshot call `asset_set::pin()` again. Caching
   * a snapshot or its `shared_ptr` values is safe but keeps the old version;
   * mixing values from different snapshots is caller error.
   */
  class snapshot {
  public:
    /** @brief URI-keyed asset data published by one asset_set update. */
    using data_map = std::unordered_map<uri, std::shared_ptr<asset_data>>;

    /** @brief Create an empty snapshot at `initial_generation`. */
    snapshot() = default;

    snapshot(const snapshot&) = default;
    snapshot(snapshot&&) noexcept = default;
    snapshot& operator=(const snapshot&) = default;
    snapshot& operator=(snapshot&&) noexcept = default;
    ~snapshot() = default;

    /**
     * @brief Manager generation this snapshot was published from.
     *
     * @return Recorded generation
     */
    [[nodiscard]] generation_type generation() const noexcept { return generation_; }

    /**
     * @brief Asset data pinned by this snapshot for @p target.
     *
     * Returns null when the URI is not part of the snapshot's demand set or
     * when it is demanded but not loaded. The returned pointer keeps the value
     * alive for as long as the caller holds it, even after newer snapshots are
     * published.
     *
     * @param target URI to look up
     * @return Pinned asset data, or null
     */
    [[nodiscard]] std::shared_ptr<asset_data> get(uri target) const {
      if (!data_) {
        return nullptr;
      }
      auto data_entry = data_->find(target);
      return data_entry == data_->end() ? nullptr : data_entry->second;
    }

    /**
     * @brief Whether @p target is part of this snapshot's demand set.
     *
     * @param target URI to query
     * @return True when the URI was demanded at publication time
     */
    [[nodiscard]] bool contains(uri target) const noexcept { return data_ && data_->contains(target); }

    /**
     * @brief Number of demanded URIs recorded in this snapshot.
     *
     * @return Demand count, including URIs that have no loaded data yet
     */
    [[nodiscard]] std::size_t size() const noexcept { return data_ ? data_->size() : 0; }

  private:
    friend class asset_set;

    /**
     * @brief Create a snapshot over an already-built immutable map.
     *
     * @param data Published map; ownership is shared with every copy
     * @param generation Manager generation the map was read from
     *
     * @pre @p data is not mutated after this call
     */
    snapshot(std::shared_ptr<const data_map> data, generation_type generation) noexcept
        : data_(std::move(data)), generation_(generation) {}

    /** @brief Published demand set and asset data; null means empty. */
    std::shared_ptr<const data_map> data_;

    /** @brief Manager generation observed at publication. */
    generation_type generation_ = initial_generation;
  };

  /**
   * @brief Create an empty set bound to @p source.
   *
   * The set starts with no demand and an empty map at the manager's current
   * generation.
   *
   * @param source Manager this set reads from and leases through; must outlive
   *        the set
   */
  explicit asset_set(manager& source) noexcept;

  asset_set(const asset_set&) = delete;
  asset_set(asset_set&&) noexcept = default;
  asset_set& operator=(const asset_set&) = delete;
  asset_set& operator=(asset_set&&) noexcept = default;
  ~asset_set() = default;

  /**
   * @brief Demand @p target, start its load when needed, and track it.
   *
   * Calls `manager::acquire`, merges the returned lease into the private demand
   * set, inserts @p target with a null value when it is not already tracked,
   * and returns the manager's load observer. The tracked value stays null until
   * a later `update()` applies the published data.
   *
   * @param target URI to acquire
   * @return Non-owning observer of the load started by the manager
   *
   * @throw std::bad_alloc When the manager acquire or the lease/map insertion
   *        fails
   */
  load_handle_type acquire(uri target);

  /**
   * @brief Demand every URI in @p targets and track them as unloaded.
   *
   * Forwards the whole batch to `manager::acquire`, merges the returned lease,
   * inserts every not-yet-tracked URI with a null value, and returns the
   * manager's load observer.
   *
   * @param targets URIs to acquire
   * @return Non-owning observer of the load started by the manager
   *
   * @throw std::bad_alloc When the manager acquire or the lease/map insertion
   *        fails
   */
  load_handle_type acquire(std::span<const uri> targets);

  /**
   * @brief Refresh the tracked map from the manager's current asset data.
   *
   * Hands the tracked `uri -> std::shared_ptr<asset_data>` map directly to
   * `manager::compute_updates`, applies every changed entry in place (a null
   * value clears the tracked data while keeping the URI), records the observed
   * manager generation, and returns post-update counts.
   *
   * Entries whose held pointer is still the manager's current pointer are not
   * copied. The call does not trigger manager loading.
   *
   * Recipe revision is intentionally not consulted or recorded: asset updates
   * are detected by `shared_ptr<asset_data>` identity, while the graph revision
   * is a separate graph-local epoch available as `manager::recipe_revision()`.
   *
   * @return Post-update bookkeeping
   *
   * @throw std::bad_alloc When the diff or a map assignment fails; the map may
   *        be partially updated in that case
   */
  update_result update();

  /**
   * @brief Asset data currently tracked for @p target.
   *
   * @param target URI to look up
   * @return Tracked asset data, or null when not acquired or not loaded
   */
  [[nodiscard]] std::shared_ptr<asset_data> get(uri target) const {
    auto entry = data_.find(target);
    return entry == data_.end() ? nullptr : entry->second;
  }

  /**
   * @brief Create a new immutable snapshot of the tracked map.
   *
   * Copies the URI-to-asset-data map once per call. The returned
   * `asset_set::snapshot` records the generation of the last successful
   * `update()` (or the manager generation at construction when no update has
   * run yet). Later acquisitions or updates do not modify the returned view.
   *
   * @return New immutable view; copying costs one map copy
   *
   * @throw std::bad_alloc When allocating or copying the map fails
   */
  [[nodiscard]] snapshot pin() const;

private:
  /** @brief Manager this set reads from and leases through. */
  manager* source_ = nullptr;

  /** @brief Demand references for every acquired URI. */
  asset_lease leases_;

  /** @brief Current asset data per acquired URI; null means not loaded yet. */
  std::unordered_map<uri, std::shared_ptr<asset_data>> data_;

  /** @brief Manager generation recorded by the last update (or construction). */
  generation_type generation_ = initial_generation;
};

} // namespace resource
} // namespace cyberverse
