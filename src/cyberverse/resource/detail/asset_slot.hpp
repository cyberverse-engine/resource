/**
 * @file asset_slot.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal logical asset slot bound one-to-one with a URI
 * @version 0.3
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {

class asset_lease;

namespace detail {

class asset_slot_set;

/**
 * @brief Internal logical resource slot bound one-to-one with a URI.
 *
 * This type is an implementation detail: it lives under `detail/`, is not
 * included by the umbrella header, and callers must never name it. Public code
 * observes assets through `manager` queries and holds demand through
 * `asset_lease`, which hides its `detail::asset_slot` pointers completely.
 *
 * A slot is the identity behind a URI. Conceptually it is a sequence of
 * published `asset_data` values: the currently published value is held in
 * `data_` and `asset_slot_set` is the only component that may read or replace it. A
 * null `data_` means the asset has not been loaded yet.
 *
 * Ownership: `asset_slot_set` creates slots with `std::make_shared` and stores
 * them in its URI-keyed map, while `asset_lease` values share ownership through
 * `std::shared_ptr`. A lease therefore keeps its slots alive even after the
 * manager has been destroyed; the manager state lock no longer protects the
 * lease lifetime, only `data_`.
 *
 * `use_count()` is the number of live demand references (`asset_lease` entries)
 * on the slot. It tracks *demand*, not actual usage: a caller may declare
 * demand early (preload) before it starts to consume the data. The slot set
 * only releases `data_` and only removes the slot from its map when this count
 * reaches zero on a future update pass, so a declared demand keeps the loaded
 * data alive even before it is used.
 *
 * Thread safety: `use_count()` is atomic and may be read from any thread.
 * `data_` is only read and written by `asset_slot_set` while the owning
 * manager state lock is held; no other code may access it. `add_use()`/`remove_use()` are private and only
 * called by `asset_lease`.
 */
class asset_slot {
public:
  /**
   * @brief Create an unloaded slot for @p target.
   *
   * Normal code obtains slots from `asset_slot_set`; this constructor exists so
   * the slot set can allocate map entries. It only records identity and does not
   * publish any asset data.
   *
   * @param target URI identifying the slot; must be valid
   */
  explicit asset_slot(resource::uri target) noexcept : uri_(target) { assert(target.is_valid()); }

  asset_slot(const asset_slot&) = delete;
  asset_slot(asset_slot&&) = delete;
  asset_slot& operator=(const asset_slot&) = delete;
  asset_slot& operator=(asset_slot&&) = delete;
  ~asset_slot() = default;

  /**
   * @brief URI this slot is bound to.
   *
   * @return Registered URI identity
   */
  [[nodiscard]] resource::uri uri() const noexcept { return uri_; }

  /**
   * @brief Number of live demand references on this slot.
   *
   * @return Current demand count; zero means the manager may release the
   *         published data and remove the slot on its next update pass
   */
  [[nodiscard]] std::size_t use_count() const noexcept { return use_count_.load(std::memory_order_acquire); }

private:
  friend class cyberverse::resource::asset_lease;
  friend class asset_slot_set;

  /** @brief Register one demand reference; called only by `asset_lease`. */
  void add_use() noexcept { use_count_.fetch_add(1, std::memory_order_relaxed); }

  /** @brief Release one demand reference; called only by `asset_lease`. */
  void remove_use() noexcept { use_count_.fetch_sub(1, std::memory_order_release); }

  /** @brief URI identity of this slot. */
  resource::uri uri_;

  /**
   * @brief Currently published asset data, or null when not loaded.
   *
   * Guarded by the owning manager's lock. The manager reads it while holding
   * the shared lock and replaces or resets it while holding the write lock.
   */
  std::shared_ptr<asset_data> data_;

  /** @brief Atomic number of live demand references. */
  std::atomic<std::size_t> use_count_{ 0 };
};

} // namespace detail
} // namespace resource
} // namespace cyberverse
