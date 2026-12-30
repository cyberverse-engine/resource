/**
 * @file slot_table.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Bindless anchor versions, pinning, and deferred release implementation.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/detail/slot_table.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cyberverse::resource::detail {

namespace {

/** @brief Process-unique slot identity allocator. */
[[nodiscard]] std::uint64_t next_slot_id() noexcept {
  static std::atomic<std::uint64_t> next{ 1 };
  return next.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

std::shared_ptr<slot> slot_table::make_slot(slot_binding_kind binding, uri resource_uri) {
  return std::make_shared<slot>(weak_from_this(), next_slot_id(), binding, resource_uri);
}

std::shared_ptr<slot> slot_table::ensure_uri_slot_locked(uri resource_uri) {
  const auto existing = uri_slots_.find(resource_uri);
  if (existing != uri_slots_.end()) {
    return existing->second;
  }

  const std::shared_ptr<slot> created = make_slot(slot_binding_kind::uri, resource_uri);
  slots_.emplace(created->id(), created);
  uri_slots_.emplace(resource_uri, created);
  return created;
}

anchor_handle slot_table::make_anchor() {
  const std::shared_ptr<slot> created = make_slot(slot_binding_kind::bindless, {});
  {
    const std::lock_guard lock(mutex_);
    slots_.emplace(created->id(), created);
  }
  return anchor_handle{ created };
}

anchor_handle slot_table::make_anchor(uri resource_uri) {
  if (!resource_uri.is_valid()) {
    throw std::invalid_argument("resource::manager::make_anchor requires a valid URI");
  }

  const std::lock_guard lock(mutex_);
  const std::shared_ptr<slot> target = ensure_uri_slot_locked(resource_uri);
  return anchor_handle{ target };
}

void slot_table::ensure_uri_slot(uri resource_uri) {
  if (!resource_uri.is_valid()) {
    throw std::invalid_argument("resource::manager::ensure_uri_slot requires a valid URI");
  }
  const std::lock_guard lock(mutex_);
  (void)ensure_uri_slot_locked(resource_uri);
}

bool slot_table::retire_uri_slot(uri resource_uri) {
  std::shared_ptr<const shared_owner> released_version;
  {
    const std::lock_guard lock(mutex_);
    const auto entry = uri_slots_.find(resource_uri);
    if (entry == uri_slots_.end()) {
      return true;
    }
    // Keep the slot alive while the URI map entry is erased.
    const std::shared_ptr<slot> target = entry->second;
    if (target->owner_count() != 0) {
      return false;
    }

    // The slot may already have been queued by the last anchor release. Remove
    // it from the intrusive list before dropping the record so the next
    // reap_pending() cannot dereference a retired slot.
    if (target->release_queued_) {
      slot** link = &pending_head_;
      while (*link != nullptr) {
        if (*link == target.get()) {
          *link = target->next_pending_;
          break;
        }
        link = &(*link)->next_pending_;
      }
      target->release_queued_ = false;
      target->next_pending_ = nullptr;
    }

    uri_slots_.erase(entry);
    const auto slot_entry = slots_.find(target->id());
    if (slot_entry != slots_.end()) {
      slots_.erase(slot_entry);
    }
    released_version = std::move(target->current_version_);
    generation_.fetch_add(1, std::memory_order_release);
  }
  // The retired slot's version is destroyed outside the table lock.
  return true;
}

void slot_table::publish(uri resource_uri, std::shared_ptr<const shared_owner> owner) {
  if (!resource_uri.is_valid()) {
    throw std::invalid_argument("resource::slot_table::publish requires a valid URI");
  }
  if (!owner) {
    throw std::invalid_argument("resource::slot_table::publish requires non-null content");
  }

  std::shared_ptr<const shared_owner> previous;
  {
    const std::lock_guard lock(mutex_);
    const std::shared_ptr<slot> target = ensure_uri_slot_locked(resource_uri);
    previous = std::move(target->current_version_);
    target->current_version_ = std::move(owner);
    generation_.fetch_add(1, std::memory_order_release);
  }
}

anchor_handle slot_table::adopt(std::shared_ptr<const shared_owner> owner) {
  if (!owner) {
    throw std::invalid_argument("resource::manager::adopt requires non-null content");
  }

  const std::shared_ptr<slot> created = make_slot(slot_binding_kind::bindless, {});
  created->current_version_ = std::move(owner);
  {
    const std::lock_guard lock(mutex_);
    slots_.emplace(created->id(), created);
    generation_.fetch_add(1, std::memory_order_release);
  }
  return anchor_handle{ created };
}

void slot_table::publish(const anchor_handle& anchor, std::shared_ptr<const shared_owner> owner) {
  if (!anchor.slot_) {
    throw std::invalid_argument("resource::manager::publish requires a non-empty anchor");
  }
  if (!owner) {
    throw std::invalid_argument("resource::manager::publish requires non-null content");
  }

  const std::shared_ptr<slot> target = anchor.slot_;
  std::shared_ptr<const shared_owner> previous;
  {
    const std::lock_guard lock(mutex_);
    if (!owns(*target) || target->binding_ != slot_binding_kind::bindless) {
      throw std::invalid_argument("resource::manager::publish requires a bindless slot owned by this manager");
    }
    if (!slots_.contains(target->id())) {
      throw std::invalid_argument("resource::manager::publish requires a live slot");
    }

    // Move the old reference out so a resource destructor never runs while the
    // table mutex is held. The new version is installed in the same critical
    // section as the state change.
    previous = std::move(target->current_version_);
    target->current_version_ = std::move(owner);
    generation_.fetch_add(1, std::memory_order_release);
  }
}

std::shared_ptr<const snapshot_data> slot_table::pin(std::span<const anchor_handle> anchors) const {
  std::shared_ptr<snapshot_data> result = std::make_shared<snapshot_data>();
  result->versions.reserve(anchors.size());

  const std::lock_guard lock(mutex_);
  result->generation = generation_.load(std::memory_order_acquire);
  for (const anchor_handle& anchor : anchors) {
    if (!anchor.slot_) {
      continue;
    }
    const std::shared_ptr<slot> target = anchor.slot_;
    if (!owns(*target)) {
      continue;
    }
    result->versions.insert_or_assign(target->id(), target->current_version_);
  }
  return result;
}

anchor_statistics slot_table::statistics(std::span<const anchor_handle> anchors) const {
  anchor_statistics result;
  std::unordered_set<std::uint64_t> seen;
  seen.reserve(anchors.size());

  const std::lock_guard lock(mutex_);
  for (const anchor_handle& anchor : anchors) {
    if (!anchor.slot_) {
      continue;
    }
    const std::shared_ptr<slot>& candidate = anchor.slot_;
    const auto entry = slots_.find(candidate->id());
    if (entry == slots_.end() || entry->second.get() != candidate.get()) {
      continue;
    }
    if (!seen.insert(candidate->id()).second) {
      continue;
    }

    ++result.total;
    if (entry->second->current_version_ != nullptr) {
      ++result.ready;
    } else {
      ++result.missing;
    }
  }
  return result;
}

void slot_table::request_release(const std::shared_ptr<slot>& slot_entry) noexcept {
  if (!slot_entry) {
    return;
  }

  const std::lock_guard lock(mutex_);
  if (slot_entry->release_queued_ || slot_entry->owner_count() != 0) {
    return;
  }
  slot_entry->release_queued_ = true;
  slot_entry->next_pending_ = pending_head_;
  pending_head_ = slot_entry.get();
}

void slot_table::reap_pending() {
  std::vector<std::shared_ptr<const shared_owner>> released_versions;
  std::vector<std::shared_ptr<slot>> released_slots;
  {
    const std::lock_guard lock(mutex_);

    std::size_t pending_count = 0;
    for (const slot* current = pending_head_; current != nullptr; current = current->next_pending_) {
      ++pending_count;
    }
    // Reserve before changing the list so allocation failure leaves the queue
    // intact and the caller may retry.
    released_versions.reserve(pending_count);
    released_slots.reserve(pending_count);

    slot* current = pending_head_;
    pending_head_ = nullptr;
    while (current != nullptr) {
      slot* next = current->next_pending_;
      current->next_pending_ = nullptr;
      current->release_queued_ = false;
      if (current->owner_count() == 0) {
        const auto entry = slots_.find(current->id_);
        if (entry != slots_.end()) {
          if (entry->second->binding_ == slot_binding_kind::bindless) {
            released_slots.push_back(entry->second);
            slots_.erase(entry);
          }
          released_versions.push_back(std::move(current->current_version_));
          generation_.fetch_add(1, std::memory_order_release);
        }
      }
      current = next;
    }
  }
  // `released_versions` and `released_slots` are destroyed here, outside the
  // table lock, so arbitrary resource destructors cannot re-enter the table.
}

} // namespace cyberverse::resource::detail
