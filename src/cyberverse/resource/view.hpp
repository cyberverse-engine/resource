/**
 * @file view.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Non-owning typed access to one resource instance.
 * @version 0.1
 * @date 2026-12-28
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <type_traits>

namespace cyberverse::resource {

template <typename T>
class shared_handle;

/**
 * @brief Borrowed, nullable typed access to a resource instance.
 *
 * A view stores only a typed pointer. It never owns or extends the lifetime of
 * the instance; its caller must keep the root shared_handle, asset snapshot, or
 * frame owner alive for as long as the view is used. Views are intended for
 * per-frame or per-record consumption such as draw packets, not persistent
 * state.
 *
 * `T` may be cv-qualified. `view<T>` is created from a compatible handle by
 * shared_handle::view(); there is no public raw-pointer constructor.
 */
template <typename T>
class view final {
public:
  static_assert(std::is_object_v<T> && !std::is_array_v<T>, "view requires one resource object type");

  /** @brief Type of the referenced resource, including its constness. */
  using element_type = T;

  view() noexcept = default;
  view(const view&) noexcept = default;
  view(view&&) noexcept = default;
  view& operator=(const view&) noexcept = default;
  view& operator=(view&&) noexcept = default;
  ~view() = default;

  /**
   * @brief Tighten a view from `U` to a cv-compatible `T`.
   *
   * Only conversions that add const to the pointee are accepted.
   */
  template <typename U>
    requires((std::is_same_v<std::remove_cv_t<U>, std::remove_cv_t<T>> && std::is_convertible_v<U*, T*>))
  view(const view<U>& other) noexcept : value_(other.get()) {}

  /** @brief Borrowed pointer; null for an empty view. */
  [[nodiscard]] T* get() const noexcept { return value_; }

  /** @brief Whether the view references an instance. */
  [[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }

  /** @brief Access the referenced instance; the view must be non-empty. */
  [[nodiscard]] T& operator*() const noexcept { return *value_; }

  /** @brief Member access on the referenced instance; the view must be non-empty. */
  [[nodiscard]] T* operator->() const noexcept { return value_; }

private:
  friend class shared_handle<T>;

  explicit view(T* value) noexcept : value_(value) {}

  /** @brief Borrowed pointer; ownership remains with the originating owner. */
  T* value_ = nullptr;
};

} // namespace cyberverse::resource
