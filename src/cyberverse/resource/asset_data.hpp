/**
 * @file asset_data.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief One immutable resource value and its typed factory
 * @version 0.1
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <cassert>
#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

#include "cyberverse/resource/kind.hpp"

namespace cyberverse {
namespace resource {

/**
 * @brief Concrete data type stored by asset data of kind @p K.
 *
 * The primary template intentionally has no definition and no default `type`.
 * A kind becomes castable only after the module that owns its data type
 * provides an explicit specialization that defines `type`:
 *
 * @code
 * namespace cyberverse::resource {
 * template <>
 * struct asset_data_impl_type<kind::mesh> {
 *   using type = cyberverse::geometry::mesh_data;
 * };
 * } // namespace cyberverse::resource
 * @endcode
 *
 * Specializations must be declared inside `cyberverse::resource`, must not
 * rely on RTTI, and must be visible before the first use of
 * `asset_data_impl_type_t<K>` in a translation unit. Using an unregistered kind
 * in `asset_data::cast()` or `make_asset_data()` is a compile error by design.
 *
 * @tparam K Resource kind
 */
template <kind K>
struct asset_data_impl_type;

/**
 * @brief Concrete data type stored by asset data of kind @p K.
 *
 * Alias of `asset_data_impl_type<K>::type`; instantiating it for a kind without
 * a specialization is a compile error.
 *
 * @tparam K Resource kind
 */
template <kind K>
using asset_data_impl_type_t = typename asset_data_impl_type<K>::type;

/**
 * @brief How a resource value was created.
 *
 * `manual` values are created by engine code directly and can never be
 * refreshed by a recipe. `recipe` values are produced by a `recipe_node` and
 * record that node's recipe hash so a future manager update pass can tell
 * whether the value is stale after the recipe changed. The enumerators are
 * append-only.
 */
enum class create_kind : std::uint8_t {
  /** @brief Created directly by code, not from a recipe */
  manual = 0,
  /** @brief Created from a recipe */
  recipe,
};

/**
 * @brief Canonical name of a creation kind.
 *
 * @param value Creation kind
 * @return `"manual"` or `"recipe"`
 */
[[nodiscard]] constexpr std::string_view to_string(create_kind value) noexcept {
  switch (value) {
  case create_kind::recipe:
    return "recipe";
  case create_kind::manual:
  default:
    return "manual";
  }
}

class asset_data;

namespace detail {

/**
 * @brief Construction seam for `asset_data`.
 *
 * `asset_data` has no public constructor; the only public way to create one is
 * `make_asset_data()`. This seam keeps the type-erased storage private while
 * letting the factory build the object without exposing a raw `void*` to
 * callers.
 */
struct asset_data_access {
  /**
   * @brief Create asset data around an already type-erased implementation.
   *
   * @param type Resource kind of the stored implementation
   * @param create_by How the value was created
   * @param recipe_hash Recipe hash, or `0` when `create_by` is manual
   * @param impl Non-null owning pointer to the implementation value; the
   *        shared_ptr deleter must destroy the concrete type
   * @return Shared value; never null
   *
   * @pre @p impl is non-null and its pointee is exactly the
   *      `asset_data_impl_type_t<type>` value.
   */
  [[nodiscard]] static std::shared_ptr<asset_data>
  make(resource::kind type, create_kind create_by, int recipe_hash, std::shared_ptr<void> impl);
};

} // namespace detail

/**
 * @brief One immutable resource value identified by kind and creation origin.
 *
 * An `asset_data` represents exactly one real resource value (for example one
 * mesh geometry or one texture). It is not a base class: the type is final,
 * has no virtual functions, and cannot be inherited. The only way to create one
 * is the `make_asset_data<kind>()` factory, which stores the concrete
 * `asset_data_impl_type_t<kind>` value inside the object. The type-erased
 * storage is private; callers reach the value only through the typed
 * `cast<kind>()` accessor, so no raw `void*` ever escapes the API.
 *
 * Values are immutable in the sense that they are never rebound: kind, creation
 * origin, recipe hash, and the implementation value are fixed for the object's
 * lifetime. A recipe refresh produces a new `asset_data` and the previous
 * version stays alive while callers or pinned asset-set snapshots still hold
 * the `std::shared_ptr`.
 *
 * There is deliberately no generation stored on the value. A manager
 * publication assigns an epoch to its published table, and callers detect a
 * changed value by comparing `std::shared_ptr<asset_data>` identity: the same
 * published value always yields the same pointer, a republished value yields a
 * different one. See `manager::compute_updates`.
 *
 * `cast<kind>()` does not use RTTI: it compares `kind()` with the requested
 * kind and then casts the private implementation pointer. It is the caller's
 * responsibility not to mutate the implementation concurrently with other
 * readers; the non-const overload returns a mutable pointer for construction
 * and device-side update code only.
 *
 * The value is not copyable or movable, so `std::shared_ptr<asset_data>` is the
 * only ownership form. Concurrent `const` access, including `const`
 * `cast<kind>()`, is safe because the object never changes after creation.
 */
class asset_data final {
public:
  asset_data(const asset_data&) = delete;
  asset_data(asset_data&&) = delete;
  asset_data& operator=(const asset_data&) = delete;
  asset_data& operator=(asset_data&&) = delete;
  ~asset_data() = default;

  /**
   * @brief Resource kind of the stored implementation.
   *
   * @return Kind passed to `make_asset_data()`
   */
  [[nodiscard]] resource::kind kind() const noexcept { return kind_; }

  /**
   * @brief How this value was created.
   *
   * @return Creation origin passed to `make_asset_data()`
   */
  [[nodiscard]] create_kind create_by() const noexcept { return create_by_; }

  /**
   * @brief Recipe hash that produced this value.
   *
   * The hash is currently a plain `int` placeholder: `0` means the value was
   * created manually and has no recipe hash, while recipe values carry a
   * non-zero placeholder. A later stage replaces the type with a dedicated
   * recipe hash type; the field, the factory parameter, and this accessor
   * change together.
   *
   * @return Placeholder recipe hash, or `0` when `create_by()` is
   *         `create_kind::manual`
   */
  [[nodiscard]] int recipe_hash() const noexcept { return recipe_hash_; }

  /**
   * @brief View the stored implementation as kind @p K.
   *
   * The call is a pure kind check: it does not use RTTI and never allocates.
   *
   * @tparam K Kind whose implementation type is requested
   * @return Pointer to the stored value, or `nullptr` when `kind() != K`
   *
   * @pre `asset_data_impl_type<K>` has a specialization exposing `type`
   *
   * @note The returned pointer is non-owning and remains valid only while this
   *       value is alive. Mutating the pointee after publication bypasses the
   *       versioning model; synchronize externally or treat it as immutable.
   */
  template <resource::kind K>
  [[nodiscard]] asset_data_impl_type_t<K>* cast() noexcept {
    return kind() == K ? static_cast<asset_data_impl_type_t<K>*>(impl_.get()) : nullptr;
  }

  /**
   * @brief View the stored implementation as kind @p K (read-only).
   *
   * @tparam K Kind whose implementation type is requested
   * @return Pointer to the stored value, or `nullptr` when `kind() != K`
   *
   * @pre `asset_data_impl_type<K>` has a specialization exposing `type`
   */
  template <resource::kind K>
  [[nodiscard]] const asset_data_impl_type_t<K>* cast() const noexcept {
    return kind() == K ? static_cast<const asset_data_impl_type_t<K>*>(impl_.get()) : nullptr;
  }

private:
  friend struct detail::asset_data_access;

  /**
   * @brief Create asset data around private type-erased storage.
   *
   * @param type Resource kind of the stored implementation
   * @param create_by How the value was created
   * @param recipe_hash Recipe hash, or `0` for manual data
   * @param impl Non-null owning pointer to the implementation value
   */
  asset_data(resource::kind type, create_kind create_by, int recipe_hash, std::shared_ptr<void> impl) noexcept
      : kind_(type), create_by_(create_by), recipe_hash_(recipe_hash), impl_(std::move(impl)) {
    assert(type != resource::kind::undefined);
    assert(impl_ != nullptr);
    assert(create_by_ == create_kind::recipe ? recipe_hash_ != 0 : recipe_hash_ == 0);
  }

  /** @brief Resource kind of the stored implementation. */
  resource::kind kind_;

  /** @brief How the value was created. */
  create_kind create_by_;

  /**
   * @brief Placeholder recipe hash, or `0` for manual data.
   *
   * Assigned once at construction; the value never rebinds it. Replaced by a
   * dedicated recipe hash type in a later stage.
   */
  int recipe_hash_;

  /**
   * @brief Type-erased owning storage of the `asset_data_impl_type_t<kind>`
   *        value.
   *
   * The shared_ptr deleter is created by `make_asset_data()` for the concrete
   * type, so destruction is correct without virtual functions or RTTI. The raw
   * pointer never leaves the object except through the typed `cast<kind>()`
   * accessors.
   */
  std::shared_ptr<void> impl_;
};

/**
 * @brief Create the single value for kind @p K.
 *
 * This is the only way to create an `asset_data`. The implementation value is
 * moved into private type-erased storage owned by the object; it must be a
 * movable object type. Each call produces a distinct, immutable value, so
 * rebuilding a resource always creates a new version rather than mutating an
 * existing one.
 *
 * The recipe hash is supplied by the caller: values built directly by engine
 * code pass `0` and `create_kind::manual`, while a future recipe evaluation
 * pass passes the producing node's recipe hash. The factory never invents a
 * hash, so a manual value can never claim to come from a recipe.
 *
 * @tparam K Resource kind; `asset_data_impl_type<K>` must be specialized
 * @param create_by How the value is created
 * @param recipe_hash Recipe hash, or `0` when @p create_by is
 *        `create_kind::manual`
 * @param impl Implementation value stored in the object
 * @return New shared value; never null
 *
 * @pre `create_by == create_kind::recipe` implies `recipe_hash != 0`;
 *      otherwise `recipe_hash` must be `0`. This is asserted in debug builds.
 *
 * @throw std::bad_alloc When allocating the value or its storage fails
 */
template <resource::kind K>
[[nodiscard]] std::shared_ptr<asset_data>
make_asset_data(create_kind create_by, int recipe_hash, asset_data_impl_type_t<K> impl) {
  static_assert(K != resource::kind::undefined, "make_asset_data requires a real resource kind");
  static_assert(std::is_object_v<asset_data_impl_type_t<K>>, "asset_data_impl_type_t<K> must be an object type");
  static_assert(std::is_move_constructible_v<asset_data_impl_type_t<K>>,
                "asset_data_impl_type_t<K> must be move constructible");

  auto storage = std::make_shared<asset_data_impl_type_t<K>>(std::move(impl));
  std::shared_ptr<void> erased = storage;
  return detail::asset_data_access::make(K, create_by, recipe_hash, std::move(erased));
}

inline std::shared_ptr<asset_data> detail::asset_data_access::make(resource::kind type,
                                                                   create_kind create_by,
                                                                   int recipe_hash,
                                                                   std::shared_ptr<void> impl) {
  return std::shared_ptr<asset_data>{ new asset_data{ type, create_by, recipe_hash, std::move(impl) } };
}

} // namespace resource
} // namespace cyberverse
