/**
 * @file asset_slot_set.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the internal asset-slot storage
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/asset_slot_set.hpp"

#include <memory>
#include <utility>

namespace cyberverse {
namespace resource {
namespace detail {

std::shared_ptr<asset_slot> asset_slot_set::find_or_create(uri target) {
  auto slot_entry = slots_.find(target);
  if (slot_entry != slots_.end()) {
    return slot_entry->second;
  }

  // Allocate before inserting so a failed allocation never leaves a null entry
  // in the map. The state write lock guarantees no concurrent insertion.
  auto created = std::make_shared<asset_slot>(target);
  return slots_.emplace(target, std::move(created)).first->second;
}

void asset_slot_set::publish(uri target, std::shared_ptr<asset_data> data) {
  // find_or_create is the only allocating step; assigning a shared_ptr is
  // noexcept, so a successful lookup cannot leave a partially published slot.
  auto slot = find_or_create(target);
  slot->data_ = std::move(data);
}

void asset_slot_set::advance_generation() noexcept { generation_.fetch_add(1, std::memory_order_acq_rel); }

} // namespace detail
} // namespace resource
} // namespace cyberverse
