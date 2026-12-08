/**
 * @file asset_lease.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the multi-URI demand lease
 * @version 0.2
 * @date 2026-12-07
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/asset_lease.hpp"

#include <memory>
#include <span>
#include <utility>

#include "cyberverse/resource/detail/asset_slot.hpp"

namespace cyberverse {
namespace resource {

asset_lease::asset_lease(const asset_lease& other) {
  try {
    slots_.reserve(other.slots_.size());
    for (const auto& entry : other.slots_) {
      add(entry.first, entry.second);
    }
  } catch (...) {
    // add() increments a count only after the map entry exists, so releasing
    // the partially built map balances every count already taken.
    release();
    throw;
  }
}

asset_lease::asset_lease(asset_lease&& other) noexcept : slots_(std::move(other.slots_)) {}

asset_lease& asset_lease::operator=(const asset_lease& other) {
  if (this != &other) {
    // Build the copy first so a failed allocation leaves *this unchanged.
    asset_lease copy(other);
    slots_.swap(copy.slots_);
  }
  return *this;
}

asset_lease& asset_lease::operator=(asset_lease&& other) noexcept {
  if (this != &other) {
    release();
    slots_ = std::move(other.slots_);
  }
  return *this;
}

asset_lease::~asset_lease() { release(); }

void asset_lease::erase(uri target) noexcept {
  auto entry = slots_.find(target);
  if (entry == slots_.end()) {
    return;
  }
  entry->second->remove_use();
  slots_.erase(entry);
}

void asset_lease::erase(std::span<const uri> targets) noexcept {
  for (const uri target : targets) {
    erase(target);
  }
}

void asset_lease::merge(const asset_lease& other) {
  if (this == &other) {
    return;
  }
  for (const auto& entry : other.slots_) {
    add(entry.first, entry.second);
  }
}

void asset_lease::merge(asset_lease&& other) {
  if (this == &other) {
    return;
  }
  for (auto entry = other.slots_.begin(); entry != other.slots_.end();) {
    if (slots_.contains(entry->first)) {
      // The destination already owns this URI's demand reference, so the
      // source's duplicate reference is redundant. Release it and remove the
      // entry so a moved-from lease ends up empty.
      entry->second->remove_use();
      entry = other.slots_.erase(entry);
      continue;
    }

    // Transfer the shared_ptr ownership and the demand reference together: the
    // erased source entry holds a moved-from shared_ptr, so it drops no count.
    slots_.emplace(entry->first, std::move(entry->second));
    entry = other.slots_.erase(entry);
  }
}

void asset_lease::add(uri target, const std::shared_ptr<detail::asset_slot>& target_slot) {
  if (target_slot == nullptr) {
    return;
  }
  // try_emplace does not consume the mapped argument when the key already
  // exists, so an existing URI never takes an extra demand reference.
  auto [entry, inserted] = slots_.try_emplace(target, target_slot);
  if (inserted) {
    entry->second->add_use();
  }
}

void asset_lease::release() noexcept {
  for (auto& entry : slots_) {
    entry.second->remove_use();
  }
  slots_.clear();
}

} // namespace resource
} // namespace cyberverse
