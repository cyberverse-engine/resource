/**
 * @file shared_owner_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Tests for type-erased shared ownership, handles, and views.
 * @version 0.1
 * @date 2026-12-28
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <stdexcept>
#include <type_traits>

#include "cyberverse/resource.hpp"

namespace {

struct test_object {
  int value = 0;
};

struct other_test_object {
  int value = 0;
};

using cyberverse::resource::make_shared_handle;
using cyberverse::resource::make_shared_owner;
using cyberverse::resource::shared_handle;
using cyberverse::resource::shared_owner;
using cyberverse::resource::view;

static_assert(std::is_constructible_v<shared_handle<const test_object>, const shared_handle<test_object>&>);
static_assert(!std::is_constructible_v<shared_handle<test_object>, const shared_handle<const test_object>&>);
static_assert(!std::is_constructible_v<shared_handle<test_object>, const view<test_object>&>);
static_assert(!std::is_constructible_v<shared_handle<test_object>, test_object*>);
static_assert(!std::is_constructible_v<view<test_object>, test_object*>);

/** @brief Shared owner keeps the concrete instance alive across wrapper hand-offs. */
TEST_CASE("shared_handle retains the shared instance", "[resource][reference]") {
  auto instance = std::make_shared<test_object>(test_object{ .value = 3 });
  const std::weak_ptr<test_object> observed = instance;
  auto handle = make_shared_handle(instance);
  REQUIRE(handle);
  CHECK(handle->value == 3);

  instance.reset();
  CHECK_FALSE(observed.expired());

  auto copy = handle;
  CHECK(copy.get() == handle.get());
  CHECK(copy.owner() == handle.owner());

  handle = {};
  CHECK_FALSE(observed.expired());
  copy = {};
  CHECK(observed.expired());
}

/** @brief Null construction yields empty owners and handles. */
TEST_CASE("null shared owners produce empty handles", "[resource][reference]") {
  const std::shared_ptr<test_object> null_instance;
  CHECK_FALSE(make_shared_owner(null_instance));
  CHECK_FALSE(make_shared_handle(null_instance));

  const shared_handle<test_object> empty;
  CHECK_FALSE(empty);
  CHECK(empty.get() == nullptr);
  CHECK_FALSE(empty.owner());
}

/** @brief Views borrow access and do not extend the shared lifetime. */
TEST_CASE("view borrows a handle without owning it", "[resource][reference]") {
  view<const test_object> borrowed;
  std::weak_ptr<test_object> observed;

  {
    auto instance = std::make_shared<test_object>(test_object{ .value = 8 });
    observed = instance;
    auto handle = make_shared_handle(instance);
    const shared_handle<const test_object> read_only = handle;

    borrowed = read_only.view();
    REQUIRE(borrowed);
    CHECK(borrowed.get() == handle.get());
    CHECK(borrowed->value == 8);
    CHECK(borrowed.get() == read_only.get());
  }

  CHECK(observed.expired());
}

/** @brief Type tokens reject mismatched casts and mutable access to const owners. */
TEST_CASE("shared_owner checks type and mutability", "[resource][reference]") {
  auto instance = std::make_shared<test_object>(test_object{ .value = 4 });
  auto handle = make_shared_handle(instance);
  REQUIRE(handle);
  CHECK(handle.owner()->cast<test_object>() == handle.get());
  CHECK(handle.owner()->cast<const test_object>() == handle.get());
  CHECK(handle.owner()->cast<other_test_object>() == nullptr);

  shared_handle<other_test_object> wrong_type{ handle.owner() };
  CHECK_FALSE(wrong_type);
  CHECK_FALSE(wrong_type.owner());

  shared_handle<test_object> from_mutable_owner{ handle.owner() };
  REQUIRE(from_mutable_owner);
  CHECK(from_mutable_owner.get() == handle.get());

  const shared_handle<const test_object> read_only = handle;
  CHECK(read_only.get() == handle.get());
  CHECK(read_only.owner() == handle.owner());

  std::shared_ptr<const test_object> const_instance = instance;
  instance.reset();
  auto const_owner = make_shared_handle(const_instance);
  REQUIRE(const_owner);
  CHECK(const_owner.owner()->cast<test_object>() == const_owner.get());
  CHECK(const_owner.owner()->mutable_cast<test_object>() == nullptr);

  shared_handle<test_object> mutable_from_const_owner{ const_owner.owner() };
  CHECK_FALSE(mutable_from_const_owner);
  CHECK_FALSE(mutable_from_const_owner.owner());
}

} // namespace
