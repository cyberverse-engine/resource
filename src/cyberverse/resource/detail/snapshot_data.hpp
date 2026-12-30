/**
 * @file snapshot_data.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Internal immutable version map used by a resource snapshot.
 * @version 0.1
 * @date 2026-12-29
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/types.hpp"

namespace cyberverse::resource::detail {

/**
 * @brief Immutable set of content versions fixed at one table cut.
 *
 * The map is keyed by stable slot id. A null value records that the slot was
 * part of the pin request but had no current content. The object is built
 * under the slot table lock and never mutated afterwards.
 */
struct snapshot_data {
  /** @brief Table generation observed while pinning. */
  generation_type generation = initial_generation;

  /** @brief Slot id to fixed content version. */
  std::unordered_map<std::uint64_t, std::shared_ptr<const shared_owner>> versions;
};

} // namespace cyberverse::resource::detail
