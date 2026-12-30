#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

#include "cyberverse/resource.hpp"

using namespace cyberverse::resource;

namespace {

anchor_handle make_ready_anchor(manager& owner, int value) {
  return owner.adopt(make_shared_handle(std::make_shared<int>(value)));
}

} // namespace

TEST_CASE("bindless anchors start unbound and publish versions", "[resource][anchor]") {
  manager owner;
  anchor_handle anchor = owner.make_anchor();

  REQUIRE(anchor);
  CHECK(owner.query(anchor).state == anchor_state::unbound);

  auto initial = make_shared_handle(std::make_shared<int>(11));
  owner.publish(anchor, initial);
  CHECK(owner.query(anchor).state == anchor_state::ready);

  std::array<anchor_handle, 1> requested{ anchor };
  const std::shared_ptr<const snapshot> first = owner.pin(requested);
  REQUIRE(first);
  CHECK(first->size() == 1);
  CHECK(first->contains(anchor));

  const shared_handle<const int> first_value = first->resolve<int>(anchor);
  REQUIRE(first_value);
  CHECK(*first_value == 11);
  CHECK_FALSE(first->resolve<long>(anchor));

  auto replacement = make_shared_handle(std::make_shared<int>(22));
  owner.publish(anchor, replacement);
  CHECK(owner.query(anchor).state == anchor_state::ready);

  // The old snapshot never follows a publish; a fresh pin sees the new value.
  CHECK(*first->resolve<int>(anchor) == 11);
  std::array<anchor_handle, 1> requested_again{ anchor };
  const std::shared_ptr<const snapshot> second = owner.pin(requested_again);
  CHECK(second->generation() > first->generation());
  CHECK(*second->resolve<int>(anchor) == 22);
  CHECK(*first_value == 11);
}

TEST_CASE("bindless anchors support adopt, empty pins, and foreign handles", "[resource][anchor]") {
  manager owner;
  anchor_handle adopted = make_ready_anchor(owner, 7);
  CHECK(owner.query(adopted).state == anchor_state::ready);

  anchor_handle unbound = owner.make_anchor();
  std::array<anchor_handle, 2> requested{ adopted, unbound };
  const std::shared_ptr<const snapshot> pinned = owner.pin(requested);
  CHECK(pinned->size() == 2);
  CHECK(pinned->contains(adopted));
  CHECK(pinned->contains(unbound));
  CHECK_FALSE(pinned->resolve<int>(unbound));
  CHECK(*pinned->resolve<int>(adopted) == 7);

  manager other;
  anchor_handle foreign = make_ready_anchor(other, 9);
  CHECK(owner.query(foreign).state == anchor_state::invalid);
  CHECK(other.query(foreign).state == anchor_state::ready);

  std::array<anchor_handle, 1> foreign_set{ foreign };
  const std::shared_ptr<const snapshot> foreign_pin = owner.pin(foreign_set);
  CHECK(foreign_pin->size() == 0);
  CHECK_FALSE(foreign_pin->contains(foreign));

  anchor_handle empty;
  CHECK(owner.query(empty).state == anchor_state::invalid);
  CHECK_THROWS_AS(owner.publish(empty, make_shared_handle(std::make_shared<int>(1))), std::invalid_argument);

  shared_handle<int> empty_content;
  CHECK_THROWS_AS(owner.adopt(empty_content), std::invalid_argument);
}

TEST_CASE("anchor statistics count distinct live resource versions", "[resource][anchor]") {
  manager owner;
  manager other;
  anchor_handle unbound = owner.make_anchor();
  anchor_handle ready = make_ready_anchor(owner, 4);
  anchor_handle uri_anchor = owner.make_anchor(must_make_uri("@mesh/cyberverse-engine/statistics_missing"));
  anchor_handle foreign = make_ready_anchor(other, 5);
  anchor_handle empty;

  // Duplicate anchors collapse by stable slot; bindless and URI anchors both
  // participate, while empty and foreign handles do not.
  std::array<anchor_handle, 6> with_duplicate{ unbound, ready, uri_anchor, foreign, empty, ready };
  anchor_statistics statistics = owner.stats(with_duplicate);
  CHECK(statistics.total == 3);
  CHECK(statistics.ready == 1);
  CHECK(statistics.missing == 2);

  owner.publish(unbound, make_shared_handle(std::make_shared<int>(9)));
  statistics = owner.stats(with_duplicate);
  CHECK(statistics.total == 3);
  CHECK(statistics.ready == 2);
  CHECK(statistics.missing == 1);

  const anchor_statistics empty_statistics = owner.stats(std::span<const anchor_handle>{});
  CHECK(empty_statistics.total == 0);
  CHECK(empty_statistics.ready == 0);
  CHECK(empty_statistics.missing == 0);
}

TEST_CASE("anchor copies share logical ownership and snapshots outlive the manager", "[resource][anchor]") {
  std::shared_ptr<const snapshot> saved;
  shared_handle<const int> saved_value;
  {
    manager owner;
    anchor_handle first = make_ready_anchor(owner, 31);
    anchor_handle second = first;
    std::array<anchor_handle, 1> requested{ second };
    saved = owner.pin(requested);
    saved_value = saved->resolve<int>(second);
    REQUIRE(saved_value);

    // Releasing one copy does not release the slot's logical ownership.
    anchor_handle released = first;
    released = anchor_handle{};
    CHECK(owner.query(second).state == anchor_state::ready);
    CHECK(*saved->resolve<int>(second) == 31);

    first = anchor_handle{};
    second = anchor_handle{};
    owner.reap_pending();
  }

  // The snapshot owns fixed versions and never depends on the destroyed
  // manager. The extracted shared_handle keeps its concrete version alive.
  REQUIRE(saved);
  CHECK(*saved_value == 31);
}

TEST_CASE("anchor_set replaces membership and pins an independent snapshot", "[resource][anchor]") {
  manager owner;
  anchor_handle first = make_ready_anchor(owner, 1);
  anchor_handle second = make_ready_anchor(owner, 2);
  anchor_handle third = make_ready_anchor(owner, 3);

  anchor_set set{ owner };
  CHECK(set.size() == 0);
  CHECK_FALSE(set.pin()->size());

  std::array<anchor_handle, 4> members{ first, second, third, first };
  set.replace(members);
  CHECK(set.size() == 3);
  CHECK(set.contains(first));
  CHECK(set.contains(second));
  CHECK(set.contains(third));
  CHECK(set.anchors().size() == 3);

  const std::shared_ptr<const snapshot> before = set.pin();
  REQUIRE(before->size() == 3);
  CHECK(*before->resolve<int>(first) == 1);
  CHECK(*before->resolve<int>(second) == 2);
  CHECK(*before->resolve<int>(third) == 3);

  std::array<anchor_handle, 2> remaining{ third, second };
  set.replace(remaining);
  CHECK(set.size() == 2);
  CHECK_FALSE(set.contains(first));
  CHECK(set.contains(second));
  CHECK(set.contains(third));

  // Replacing membership never mutates an already pinned snapshot.
  CHECK(before->contains(first));
  CHECK(*before->resolve<int>(first) == 1);
  const std::shared_ptr<const snapshot> after = set.pin();
  CHECK_FALSE(after->contains(first));
  CHECK(after->size() == 2);
  CHECK(*after->resolve<int>(second) == 2);
  CHECK(*after->resolve<int>(third) == 3);

  set.replace(std::span<const anchor_handle>{});
  CHECK(set.size() == 0);
  CHECK(set.pin()->size() == 0);
  CHECK_FALSE(set.contains(second));
}
