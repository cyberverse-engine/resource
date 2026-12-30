/**
 * @file shared_handle.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Typed shared-ownership handle for one framework resource instance.
 * @version 0.1
 * @date 2026-12-28
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <memory>
#include <type_traits>
#include <utility>

#include "cyberverse/resource/shared_owner.hpp"
#include "cyberverse/resource/view.hpp"

namespace cyberverse::resource {

/**
 * @brief Owning, nullable, typed handle over a shared_owner.
 *
 * A shared_handle keeps its shared_owner alive and exposes the stored instance
 * as T. Copies share the same instance. The type check happens while resolving
 * the state; consumers never need a kind mapping or RTTI cast.
 *
 * The handle does not carry resource::kind, does not register manager demand,
 * and does not query reloads. It is a reference to one concrete instance; use
 * anchor_set and independent snapshots for manager demand and version
 * consistency. T must be a
 * framework resource type, not a raw backend interface such as Diligent's.
 *
 * An empty handle is valid. Conversion can only add const to T; converting a
 * const handle back to mutable access must not compile. A mutable handle can
 * be created directly from a mutable owner, or from a shared_owner whose
 * creator had mutable access; a read-only shared_owner yields an empty handle.
 */
template <typename T>
class shared_handle final {
public:
  static_assert(std::is_object_v<T> && !std::is_array_v<T>, "shared_handle requires one resource object type");

  /** @brief Type of the referenced resource, including its constness. */
  using element_type = T;

  /** @brief Borrowed view type for the referenced resource. */
  using view_type = cyberverse::resource::view<T>;

  shared_handle() noexcept = default;
  shared_handle(const shared_handle&) noexcept = default;
  shared_handle(shared_handle&&) noexcept = default;
  shared_handle& operator=(const shared_handle&) noexcept = default;
  shared_handle& operator=(shared_handle&&) noexcept = default;
  ~shared_handle() = default;

  /**
   * @brief Build a typed handle from an existing shared record.
   *
   * The type is authenticated by the shared_owner token. For mutable T, the
   * record must also have been created from a mutable owner; otherwise the
   * result is empty. An empty input produces an empty handle.
   *
   * @param owner Shared record to retain; may be null
   */
  explicit shared_handle(std::shared_ptr<const shared_owner> owner) noexcept {
    if (!owner) {
      return;
    }

    T* value = nullptr;
    if constexpr (std::is_const_v<T>) {
      value = owner->template cast<T>();
    } else {
      value = owner->template mutable_cast<T>();
    }
    if (value != nullptr) {
      owner_ = std::move(owner);
      value_ = value;
    }
  }

  /**
   * @brief Convert a handle by adding const to its pointee type.
   *
   * A const-to-mutable conversion is intentionally rejected at compile time.
   */
  template <typename U>
    requires((std::is_same_v<std::remove_cv_t<U>, std::remove_cv_t<T>> && std::is_convertible_v<U*, T*>))
  shared_handle(const shared_handle<U>& other) noexcept : owner_(other.owner()), value_(other.get()) {}

  /** @brief Borrowed pointer; null for an empty handle. */
  [[nodiscard]] T* get() const noexcept { return value_; }

  /** @brief Whether the handle references an instance. */
  [[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }

  /** @brief Access the referenced instance; the handle must be non-empty. */
  [[nodiscard]] T& operator*() const noexcept { return *value_; }

  /** @brief Member access on the referenced instance; the handle must be non-empty. */
  [[nodiscard]] T* operator->() const noexcept { return value_; }

  /** @brief Create a non-owning view of the same instance. */
  [[nodiscard]] view_type view() const noexcept { return view_type{ value_ }; }

  /**
   * @brief Shared record that owns the instance; null for an empty handle.
   *
   * This is the low-level lifetime hook used by deferred-release owners and
   * tests. Normal consumers should use the handle and its view.
   */
  [[nodiscard]] std::shared_ptr<const shared_owner> owner() const noexcept { return owner_; }

private:
  /** @brief Shared ownership record; null when value_ is null. */
  std::shared_ptr<const shared_owner> owner_;

  /** @brief Typed borrowed pointer resolved from owner_. */
  T* value_ = nullptr;
};

/**
 * @brief Create a typed handle around an existing shared instance.
 *
 * Passing `std::shared_ptr<T>` creates a mutable handle when @p T is mutable;
 * passing `std::shared_ptr<const T>` creates a read-only handle. A null owner
 * produces an empty handle.
 *
 * @tparam T Object type held by @p owner, possibly const
 * @param owner Existing shared instance to retain
 * @return Typed handle, or an empty handle when @p owner is null
 *
 * @throw std::bad_alloc When allocating the shared record fails
 */
template <typename T>
[[nodiscard]] shared_handle<T> make_shared_handle(std::shared_ptr<T> owner) {
  static_assert(detail::is_shared_owner_value_v<T>, "make_shared_handle requires one resource object type");
  return shared_handle<T>{ make_shared_owner(std::move(owner)) };
}

} // namespace cyberverse::resource
