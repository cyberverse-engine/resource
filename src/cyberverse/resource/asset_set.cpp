/**
 * @file asset_set.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Implementation of the asset-set demand tracking and snapshot publisher
 * @version 0.3
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include "cyberverse/resource/asset_set.hpp"

#include <memory>
#include <span>
#include <unordered_map>
#include <utility>

#include "cyberverse/resource/manager.hpp"

namespace cyberverse {
namespace resource {

asset_set::asset_set(manager& source) noexcept : source_(&source), generation_(source.asset_generation()) {}

runtime::execution::handle<> asset_set::acquire(uri target) {
  auto acquired = source_->acquire(target);
  leases_.merge(std::move(std::get<0>(acquired)));
  data_.try_emplace(target, nullptr);
  return std::move(std::get<1>(acquired));
}

runtime::execution::handle<> asset_set::acquire(std::span<const uri> targets) {
  auto acquired = source_->acquire(targets);
  leases_.merge(std::move(std::get<0>(acquired)));
  for (const uri target : targets) {
    data_.try_emplace(target, nullptr);
  }
  return std::move(std::get<1>(acquired));
}

asset_set::update_result asset_set::update() {
  // The tracked map is handed over directly: compute_updates compares shared_ptr
  // identity, so only changed entries are copied into the diff and no
  // generation view or map copy is needed.
  manager::updates_diff diff = source_->compute_updates(data_);
  for (auto& entry : diff.updated) {
    data_.insert_or_assign(entry.first, std::move(entry.second));
  }
  generation_ = diff.generation;

  update_result result;
  result.updated = !diff.updated.empty();
  result.generation = diff.generation;
  result.updated_count = diff.updated.size();
  result.acquired_count = data_.size();
  for (const auto& entry : data_) {
    if (entry.second != nullptr) {
      ++result.loaded_count;
    }
  }
  result.missing_count = result.acquired_count - result.loaded_count;
  return result;
}

asset_set::snapshot asset_set::pin() const {
  // Every pin is an independent immutable view: one map copy per call.
  auto data = std::make_shared<snapshot::data_map>(data_);
  return snapshot{ std::move(data), generation_ };
}

} // namespace resource
} // namespace cyberverse
