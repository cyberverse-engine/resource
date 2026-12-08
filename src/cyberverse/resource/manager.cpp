/**
 * @file manager.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the manager acquire and observation operations
 * @version 0.6
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/manager.hpp"

#include <cstddef>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/detail/asset_slot.hpp"

namespace cyberverse {
namespace resource {

std::shared_ptr<asset_data> manager::latest_data_of(const std::shared_ptr<detail::asset_slot>& target_slot) noexcept {
  return target_slot == nullptr ? nullptr : target_slot->data_;
}

std::shared_ptr<detail::asset_slot> manager::find_or_create_slot_locked(uri target) {
  auto slot_entry = slots_.find(target);
  if (slot_entry != slots_.end()) {
    return slot_entry->second;
  }

  // Allocate before inserting so a failed allocation never leaves a null entry
  // in the map. The write lock guarantees no concurrent insertion for target.
  auto created = std::make_shared<detail::asset_slot>(target);
  return slots_.emplace(target, std::move(created)).first->second;
}

std::size_t manager::use_count(uri target) const {
  std::shared_lock lock(mutex_);
  auto slot_entry = slots_.find(target);
  return slot_entry == slots_.end() ? 0 : slot_entry->second->use_count();
}

std::tuple<asset_lease, runtime::execution::handle> manager::acquire(uri target) {
  asset_lease lease;
  {
    std::shared_lock lock(mutex_);
    auto slot_entry = slots_.find(target);
    if (slot_entry != slots_.end()) {
      lease.add(target, slot_entry->second);
      return { std::move(lease), runtime::execution::handle{} };
    }
  }

  // The slot is missing, so the insert needs the write lock. The released
  // shared lock was held only for the failed lookup; no demand exists for this
  // target yet, so a concurrent reaping pass may have done anything in between
  // and the insert below is still correct.
  std::unique_lock lock(mutex_);
  lease.add(target, find_or_create_slot_locked(target));

  // The background load task is not implemented in this stage. The observer is
  // intentionally unattached until the load pass starts producing operations.
  return { std::move(lease), runtime::execution::handle{} };
}

std::tuple<asset_lease, runtime::execution::handle> manager::acquire(std::span<const uri> targets) {
  asset_lease lease;

  std::size_t index = 0;
  {
    std::shared_lock lock(mutex_);
    for (; index < targets.size(); ++index) {
      const uri target = targets[index];
      if (lease.contains(target)) {
        continue;
      }
      auto slot_entry = slots_.find(target);
      if (slot_entry == slots_.end()) {
        break;
      }
      lease.add(target, slot_entry->second);
    }
  }

  if (index == targets.size()) {
    return { std::move(lease), runtime::execution::handle{} };
  }

  // Continue under the write lock from the first miss. The demand references
  // taken above keep their slots out of the reaping pass, so the hand-off is
  // safe; the remaining targets may need insertion. Duplicates of already
  // leased URIs are skipped because the lease is keyed by URI.
  std::unique_lock lock(mutex_);
  for (; index < targets.size(); ++index) {
    const uri target = targets[index];
    if (lease.contains(target)) {
      continue;
    }
    lease.add(target, find_or_create_slot_locked(target));
  }

  // As in the single-URI overload, the load task is a documented placeholder.
  return { std::move(lease), runtime::execution::handle{} };
}

} // namespace resource
} // namespace cyberverse
