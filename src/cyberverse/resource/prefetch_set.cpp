/**
 * @file prefetch_set.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Managed URI prefetch demand bookkeeping.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/prefetch_set.hpp"

#include <memory>
#include <new>
#include <system_error>
#include <utility>
#include <vector>

#include "cyberverse/resource/manager.hpp"

namespace cyberverse::resource {

std::expected<void, std::error_code> prefetch_set::insert(uri target) {
  if (!target.is_valid()) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if (anchors_.contains(target)) {
    return {};
  }

  anchor_handle requested = owner_->make_anchor(target);

  try {
    anchors_.emplace(target, std::move(requested));
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
  }
  return {};
}

} // namespace cyberverse::resource
