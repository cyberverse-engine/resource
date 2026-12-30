/**
 * @file prefetch_set.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Owning demand container for managed URI prefetch requests.
 * @version 0.1
 * @date 2026-12-29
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
#include <vector>

#include "cyberverse/resource/anchor_handle.hpp"
#include "cyberverse/resource/anchor_statistics.hpp"
#include "cyberverse/resource/manager.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse::resource {

/**
 * @brief Owning prefetch-intent container for managed URIs.
 *
 * Each URI entry owns an internal anchor_handle. Inserting a URI therefore
 * registers real demand, so a loaded resource is not released merely because
 * the prefetch container's owner count would otherwise be zero. Erasing the
 * URI or destroying the container releases that anchor/demand; the normal
 * pending_release path then reclaims the slot when no other owner exists.
 *
 * The container is only a prefetch-intent facade: it exposes no snapshot or
 * content resolution and holds no content cache. Its internal anchors are not
 * handed out. Consumers that need a version must request their own anchor or
 * use a snapshot. A valid managed URI can be inserted before its recipe exists
 * or while it is intermediate; the entry stays unbound until a terminal commit
 * publishes into its slot. Bindless resources are rejected.
 *
 * The set is not internally synchronized; use it from one thread or serialize
 * externally. The manager must outlive the set.
 */
class prefetch_set final {
public:
  /**
   * @brief Create an empty prefetch container bound to @p owner.
   *
   * @param owner Manager used to resolve/manage URI anchors
   */
  explicit prefetch_set(manager& owner) noexcept : owner_(&owner) {}

  prefetch_set(const prefetch_set&) = delete;
  prefetch_set& operator=(const prefetch_set&) = delete;
  prefetch_set(prefetch_set&&) noexcept = default;
  prefetch_set& operator=(prefetch_set&&) noexcept = default;
  ~prefetch_set() = default;

  /**
   * @brief Add a managed URI as a prefetch demand.
   *
   * Duplicate inserts are idempotent and do not add a second owner. The first
   * insert requests the URI anchor from the manager and keeps that owning
   * handle internally. Insert only registers demand; call
   * `manager::spawn_load()` to start loading members explicitly.
   *
   * @param target Valid managed URI; its recipe may not exist yet
   * @return Success, or the manager's validation/allocation error
   *
   * @throw std::bad_alloc When allocating the container entry fails outside
   *        the returned error channel (the internal anchor is then released)
   */
  [[nodiscard]] std::expected<void, std::error_code> insert(uri target);

  /**
   * @brief Remove one prefetch URI and release its demand.
   *
   * @param target URI to remove
   * @return True when an entry was removed
   */
  bool erase(uri target) noexcept { return anchors_.erase(target) != 0; }

  /** @brief Whether @p target is currently held by this container. */
  [[nodiscard]] bool contains(uri target) const noexcept { return anchors_.contains(target); }

  /** @brief Number of distinct prefetch URIs held. */
  [[nodiscard]] std::size_t size() const noexcept { return anchors_.size(); }

  /**
   * @brief Count current resource availability of the held prefetch URIs.
   *
   * The snapshot covers the current members only. It does not add owners,
   * trigger loading, or observe load requests. Call again after publication or
   * release to observe new counts.
   *
   * @return Statistics snapshot for the internal anchors
   */
  [[nodiscard]] anchor_statistics stats() const {
    std::vector<anchor_handle> anchors;
    anchors.reserve(anchors_.size());
    for (const auto& [target, anchor] : anchors_) {
      (void)target;
      anchors.push_back(anchor);
    }
    return owner_->stats(std::span<const anchor_handle>{ anchors.data(), anchors.size() });
  }

private:
  /** @brief Manager providing managed URI anchors; non-null. */
  manager* owner_;

  /** @brief URI to internal owning anchor. */
  std::unordered_map<uri, anchor_handle> anchors_;
};

} // namespace cyberverse::resource
