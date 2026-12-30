/**
 * @file anchor_handle.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief anchor_handle owner counting and release bookkeeping.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/anchor_handle.hpp"

#include <cstdint>
#include <memory>
#include <utility>

#include "cyberverse/resource/detail/slot.hpp"
#include "cyberverse/resource/detail/slot_table.hpp"

namespace cyberverse::resource {

void anchor_handle::retain() noexcept {
  if (slot_) {
    slot_->add_owner();
  }
}

void anchor_handle::release() noexcept {
  if (!slot_) {
    return;
  }

  std::shared_ptr<detail::slot> slot = std::move(slot_);
  if (!slot->remove_owner()) {
    return;
  }

  // Dropping the last logical owner only makes the slot eligible. The table
  // performs actual reclamation from its maintenance point; taking the weak
  // table reference here also keeps handle destruction safe after a manager
  // has been destroyed.
  if (const std::shared_ptr<detail::slot_table> table = slot->table().lock()) {
    table->request_release(slot);
  }
}

std::uint64_t anchor_handle::slot_id() const noexcept { return slot_ ? slot_->id() : 0; }

} // namespace cyberverse::resource
