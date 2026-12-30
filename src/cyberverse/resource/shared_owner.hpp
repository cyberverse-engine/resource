/**
 * @file shared_owner.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Type-erased shared ownership of one concrete resource instance.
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

namespace cyberverse::resource {

class shared_owner;

namespace detail {

/**
 * @brief Whether @p T can be stored as one shared owner.
 *
 * Arrays, references, functions, and void are not individual resource
 * instances. Top-level const is allowed: it records whether the original
 * owner permits mutable access.
 */
template <typename T>
inline constexpr bool is_shared_owner_value_v = std::is_object_v<T> && !std::is_array_v<T> && !std::is_void_v<T>;

/**
 * @brief Process-local token identifying the unqualified object type @p T.
 *
 * The token is the address of one function-local static. It is unique for the
 * type within one program image and needs no RTTI. It expresses only the C++
 * type: resource::kind and asset publication metadata are separate concepts.
 */
template <typename T>
[[nodiscard]] const void* shared_owner_type_token_impl() noexcept {
  static const unsigned char token = 0;
  return &token;
}

/** @brief Return the token for @p T, ignoring top-level const. */
template <typename T>
[[nodiscard]] const void* shared_owner_type_token() noexcept {
  return shared_owner_type_token_impl<std::remove_cv_t<T>>();
}

struct shared_owner_access;

} // namespace detail

/**
 * @brief Immutable type-erased record that keeps one resource instance alive.
 *
 * A shared_owner stores one concrete object behind a shared owner pointer and
 * a process-local type token. It supplies only shared lifetime and checked
 * typed access; it does not know URI, resource::kind, manager demand, device,
 * GPU fence, or how the object was created.
 *
 * Instances are created by make_shared_owner() and are normally held through
 * `std::shared_ptr<const shared_owner>`. The object is immutable after
 * construction, so concurrent const access is safe. The pointee's own
 * synchronization contract is unchanged.
 *
 * A shared_owner created from a mutable owner additionally remembers a
 * mutable pointer to the same object. A shared_owner created from a
 * `shared_ptr<const T>` does not. This distinction lets a low-level owner
 * expose mutable access only when its creator actually had mutable access;
 * shared_owner never casts away constness.
 */
class shared_owner final {
public:
  shared_owner(const shared_owner&) = delete;
  shared_owner(shared_owner&&) = delete;
  shared_owner& operator=(const shared_owner&) = delete;
  shared_owner& operator=(shared_owner&&) = delete;
  ~shared_owner() = default;

  /** @brief Whether this record still holds a concrete instance. */
  [[nodiscard]] bool valid() const noexcept { return owner_ != nullptr; }

  /**
   * @brief View the stored instance as `const T*`.
   *
   * @tparam T Concrete object type; top-level const is ignored for the token
   * @return Pointer to the stored object, or nullptr when the type differs
   *
   * @note The returned pointer is borrowed and remains valid while a reference
   *       to this shared_owner is alive.
   */
  template <typename T>
  [[nodiscard]] const T* cast() const noexcept {
    static_assert(detail::is_shared_owner_value_v<T>, "shared_owner::cast requires one resource object type");
    if (type_ != detail::shared_owner_type_token<T>()) {
      return nullptr;
    }
    return static_cast<const T*>(owner_.get());
  }

  /**
   * @brief View the stored instance as mutable `T*` when the creator had
   *        mutable access.
   *
   * This is the explicit low-level escape hatch for construction and backend
   * update paths. Consumers should use const access unless mutation is part of
   * the resource's contract.
   *
   * @tparam T Concrete non-const object type
   * @return Pointer to the stored object, or nullptr when the type differs or
   *         this owner was created from a const instance
   */
  template <typename T>
    requires(detail::is_shared_owner_value_v<T> && !std::is_const_v<T>)
  [[nodiscard]] T* mutable_cast() const noexcept {
    if (type_ != detail::shared_owner_type_token<T>() || mutable_owner_ == nullptr) {
      return nullptr;
    }
    return static_cast<T*>(mutable_owner_);
  }

private:
  friend struct detail::shared_owner_access;

  shared_owner(std::shared_ptr<const void> owner, const void* type, void* mutable_owner) noexcept
      : owner_(std::move(owner)), mutable_owner_(mutable_owner), type_(type) {}

  /** @brief Shared owner of the concrete instance; never null. */
  std::shared_ptr<const void> owner_;

  /**
   * @brief Mutable pointer to the same instance when it was created mutable.
   *
   * The owning shared_ptr keeps the allocation alive; this field never owns.
   * It stays null for owners created from `shared_ptr<const T>`.
   */
  void* mutable_owner_ = nullptr;

  /** @brief Process-local token of the stored object's unqualified type. */
  const void* type_ = nullptr;
};

namespace detail {

/** @brief Private construction seam for make_shared_owner(). */
struct shared_owner_access {
  /**
   * @brief Allocate the immutable record around one erased owner.
   *
   * @param owner Non-null erased owner of the object
   * @param type Process-local token of the concrete object type
   * @param mutable_owner Mutable pointer to the same object, or null
   * @return New shared record; never null
   */
  [[nodiscard]] static std::shared_ptr<const shared_owner>
  make(std::shared_ptr<const void> owner, const void* type, void* mutable_owner) {
    return std::shared_ptr<const shared_owner>{ new shared_owner{ std::move(owner), type, mutable_owner } };
  }
};

} // namespace detail

/**
 * @brief Create a type-erased shared owner for an existing instance.
 *
 * Supplying `std::shared_ptr<T>` creates a type expecting @p T and permits
 * mutable access. Supplying `std::shared_ptr<const T>` creates a read-only
 * record. Passing a null owner returns an empty owner.
 *
 * @tparam T Object type held by @p owner, possibly const
 * @param owner Existing shared owner to retain
 * @return Shared record, or null when @p owner is null
 *
 * @throw std::bad_alloc When allocating the shared record fails
 */
template <typename T>
[[nodiscard]] std::shared_ptr<const shared_owner> make_shared_owner(std::shared_ptr<T> owner) {
  static_assert(detail::is_shared_owner_value_v<T>, "make_shared_owner requires one resource object type");
  if (!owner) {
    return {};
  }

  void* mutable_owner = nullptr;
  if constexpr (!std::is_const_v<T>) {
    mutable_owner = owner.get();
  }
  std::shared_ptr<const void> erased = owner;
  return detail::shared_owner_access::make(std::move(erased), detail::shared_owner_type_token<T>(), mutable_owner);
}

} // namespace cyberverse::resource
