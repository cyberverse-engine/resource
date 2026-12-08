/**
 * @file resource_model_test.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Contract tests for the resource data model API
 * @version 0.6
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cyberverse/resource.hpp"

// The data model is not tied to one concrete data type. These stubs stand in
// for the real kind implementations that modules such as render-core will
// register through asset_data_impl_type specializations.
namespace resource_model_test {

struct mesh_data_stub {
  int vertex_count = 0;
};

struct texture_data_stub {
  int width = 0;
};

} // namespace resource_model_test

namespace cyberverse {
namespace resource {

template <>
struct asset_data_impl_type<kind::mesh> {
  using type = resource_model_test::mesh_data_stub;
};

template <>
struct asset_data_impl_type<kind::texture> {
  using type = resource_model_test::texture_data_stub;
};

} // namespace resource
} // namespace cyberverse

using namespace cyberverse::resource;

namespace {

/** @brief Detects a public `get()` on a lease-like type. */
template <typename T>
concept ExposesLeaseGetter = requires(const T& lease) { lease.get(); };

/** @brief Detects the removed multi-get result type. */
template <typename T>
concept HasMultiGetResult = requires { typename T::multi_get_result; };

/** @brief Detects a URI-list `async_load()` overload. */
template <typename T>
concept HasAsyncLoad = requires(T& value, std::span<const uri> targets) { value.async_load(targets); };

/** @brief Detects a URI-list `async_update()` overload. */
template <typename T>
concept HasAsyncUpdate = requires(T& value, std::span<const uri> targets) { value.async_update(targets); };

/** @brief Detects an eager `spawn_load()` overload. */
template <typename T>
concept HasSpawnLoad = requires(T& value, std::vector<uri> targets) { value.spawn_load(targets); };

/** @brief Detects an eager `start_load()` overload. */
template <typename T>
concept HasStartLoad = requires(T& value, std::vector<uri> targets) { value.start_load(targets); };

/** @brief Detects an instance-style generation accessor. */
template <typename T>
concept ExposesGeneration = requires(const T& value) { value.generation(); };

/** @brief Detects a removed asynchronous bulk acquire entry point. */
template <typename T>
concept HasAsyncAcquire = requires(T& value, std::span<const uri> targets) { value.async_acquire(targets); };

/** @brief Detects a removed eager bulk acquire entry point. */
template <typename T>
concept HasStartAcquire = requires(T& value, std::vector<uri> targets) { value.start_acquire(targets); };

/** @brief Move the lease out of a manager acquire result, dropping the handle. */
[[nodiscard]] asset_lease take_lease(std::tuple<asset_lease, cyberverse::runtime::execution::handle> acquired) {
  return std::move(std::get<0>(acquired));
}

} // namespace

// ---------------------------------------------------------------------------
// Compile-time contract: the API shape and the type-level properties that the
// design relies on. If any of these change, the design changed.
// ---------------------------------------------------------------------------

static_assert(std::is_final_v<asset_data>);
static_assert(!std::is_polymorphic_v<asset_data>);
static_assert(!std::has_virtual_destructor_v<asset_data>);
static_assert(!std::is_copy_constructible_v<asset_data>);
static_assert(!std::is_move_constructible_v<asset_data>);
static_assert(std::is_same_v<asset_data_impl_type_t<kind::mesh>, resource_model_test::mesh_data_stub>);
static_assert(std::is_same_v<decltype(make_asset_data<kind::mesh>(
                                 create_kind::manual, 0, std::declval<resource_model_test::mesh_data_stub>())),
                             std::shared_ptr<asset_data>>);
static_assert(
    std::is_same_v<decltype(std::declval<asset_data&>().cast<kind::mesh>()), resource_model_test::mesh_data_stub*>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().cast<kind::mesh>()),
                             const resource_model_test::mesh_data_stub*>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().kind()), kind>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().create_by()), create_kind>);
static_assert(std::is_same_v<decltype(std::declval<const asset_data&>().recipe_hash()), int>);
// Asset data no longer records a publication generation; a changed value is
// detected by shared_ptr identity in manager::compute_updates.
static_assert(!ExposesGeneration<asset_data>);

// asset_lease is a multi-URI demand set: it never exposes its asset pointers.
static_assert(!ExposesLeaseGetter<asset_lease>);
static_assert(std::is_nothrow_default_constructible_v<asset_lease>);
static_assert(std::is_copy_constructible_v<asset_lease>);
static_assert(std::is_nothrow_move_constructible_v<asset_lease>);
static_assert(std::is_nothrow_move_assignable_v<asset_lease>);
static_assert(std::is_nothrow_destructible_v<asset_lease>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().is_attached()), bool>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().size()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const asset_lease&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().erase(std::declval<uri>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().erase(std::declval<std::span<const uri>>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().merge(std::declval<const asset_lease&>())), void>);
static_assert(std::is_same_v<decltype(std::declval<asset_lease&>().merge(std::declval<asset_lease&&>())), void>);

static_assert(!std::is_copy_constructible_v<recipe_node>);
static_assert(!std::is_move_constructible_v<recipe_node>);
static_assert(!std::is_copy_constructible_v<recipe_graph>);
static_assert(!std::is_move_constructible_v<recipe_graph>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().revision()), revision_type>);
static_assert(std::is_same_v<recipe_node::node_set, std::unordered_set<recipe_node*>>);
static_assert(
    std::is_same_v<decltype(std::declval<const recipe_node&>().dependencies()), const recipe_node::node_set&>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_node&>().dependents()), const recipe_node::node_set&>);
static_assert(std::ranges::input_range<recipe_node::node_set>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().add_dependency(std::declval<recipe_node&>(),
                                                                                   std::declval<recipe_node&>())),
                             bool>);
static_assert(std::is_same_v<decltype(std::declval<recipe_graph&>().remove_dependency(std::declval<recipe_node&>(),
                                                                                      std::declval<recipe_node&>())),
                             bool>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().edge_count()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const recipe_graph&>().next_revision()), revision_type>);

using data_map = std::unordered_map<uri, std::shared_ptr<asset_data>>;
using held_entries = std::vector<std::pair<uri, std::shared_ptr<asset_data>>>;
using manager_acquire_result = std::tuple<asset_lease, cyberverse::runtime::execution::handle>;

static_assert(!std::is_copy_constructible_v<manager>);
static_assert(!std::is_move_constructible_v<manager>);
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<uri>())), std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().generation()), generation_type>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().use_count(std::declval<uri>())), std::size_t>);

// uri is a small trivially copyable handle: the single-URI overloads take it by
// value, not by const reference.
static_assert(std::is_same_v<decltype(std::declval<manager&>().acquire(std::declval<uri>())), manager_acquire_result>);
using manager_single_acquire = manager_acquire_result (manager::*)(uri);
static_assert(std::is_same_v<decltype(static_cast<manager_single_acquire>(&manager::acquire)), manager_single_acquire>);
// Bulk acquire returns one multi-URI lease plus a load observer.
static_assert(std::is_same_v<decltype(std::declval<manager&>().acquire(std::declval<std::span<const uri>>())),
                             manager_acquire_result>);

// Range get returns a plain asset-data map and writes the generation through
// an optional out-parameter; multi_get_result no longer exists.
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::span<const uri>>())), data_map>);
static_assert(std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::span<const uri>>(),
                                                                         std::declval<generation_type*>())),
                             data_map>);
static_assert(
    std::is_same_v<decltype(std::declval<const manager&>().get(std::declval<std::array<uri, 1>>())), data_map>);
static_assert(!HasMultiGetResult<manager>);

static_assert(std::is_same_v<decltype(std::declval<const manager&>().compute_updates(std::declval<held_entries&>())),
                             manager::updates_diff>);
// asset_set hands its own map to compute_updates: the tracked map is traversed
// directly, without a per-call transform view or copy.
static_assert(std::is_same_v<decltype(std::declval<const manager&>().compute_updates(std::declval<const data_map&>())),
                             manager::updates_diff>);
static_assert(std::is_same_v<decltype(manager::updates_diff::generation), generation_type>);
static_assert(std::is_same_v<decltype(manager::updates_diff::updated), data_map>);

// The async load/update families were removed; acquire starts the placeholder
// load itself and returns its observer.
static_assert(!HasAsyncLoad<manager>);
static_assert(!HasAsyncUpdate<manager>);
static_assert(!HasSpawnLoad<manager>);
static_assert(!HasStartLoad<manager>);
static_assert(!HasAsyncAcquire<manager>);
static_assert(!HasStartAcquire<manager>);

static_assert(std::is_constructible_v<asset_set, manager&>);
static_assert(!std::is_copy_constructible_v<asset_set>);
static_assert(std::is_move_constructible_v<asset_set>);
static_assert(std::is_same_v<decltype(std::declval<asset_set&>().acquire(std::declval<uri>())),
                             cyberverse::runtime::execution::handle>);
static_assert(std::is_same_v<decltype(std::declval<asset_set&>().acquire(std::declval<std::span<const uri>>())),
                             cyberverse::runtime::execution::handle>);
static_assert(std::is_same_v<decltype(std::declval<asset_set&>().update()), asset_set::update_result>);
static_assert(
    std::is_same_v<decltype(std::declval<const asset_set&>().get(std::declval<uri>())), std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set&>().pin()), asset_set::snapshot>);
static_assert(std::is_same_v<decltype(asset_set::update_result::updated), bool>);
static_assert(std::is_same_v<decltype(asset_set::update_result::generation), generation_type>);
static_assert(std::is_same_v<decltype(asset_set::update_result::acquired_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::loaded_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::updated_count), std::size_t>);
static_assert(std::is_same_v<decltype(asset_set::update_result::missing_count), std::size_t>);

static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().get(std::declval<uri>())),
                             std::shared_ptr<asset_data>>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().contains(std::declval<uri>())), bool>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().size()), std::size_t>);
static_assert(std::is_same_v<decltype(std::declval<const asset_set::snapshot&>().generation()), generation_type>);
static_assert(std::is_copy_constructible_v<asset_set::snapshot>);
static_assert(std::is_move_constructible_v<asset_set::snapshot>);

// ---------------------------------------------------------------------------
// Runtime contract: the trivially correct bookkeeping semantics of the data
// model. Loading, recipe evaluation, publication, and reaping are not
// implemented in this stage.
// ---------------------------------------------------------------------------

TEST_CASE("create_kind has stable canonical names", "[resource][model]") {
  REQUIRE(to_string(create_kind::manual) == "manual");
  REQUIRE(to_string(create_kind::recipe) == "recipe");
  REQUIRE(no_revision == revision_type{ 0 });
  REQUIRE(initial_generation == generation_type{ 0 });
}

TEST_CASE("make_asset_data stores one typed immutable value", "[resource][model]") {
  auto mesh =
      make_asset_data<kind::mesh>(create_kind::manual, 0, resource_model_test::mesh_data_stub{ .vertex_count = 12 });
  REQUIRE(mesh != nullptr);
  REQUIRE(mesh->kind() == kind::mesh);
  REQUIRE(mesh->create_by() == create_kind::manual);
  REQUIRE(mesh->recipe_hash() == 0);

  auto* typed = mesh->cast<kind::mesh>();
  REQUIRE(typed != nullptr);
  REQUIRE(typed->vertex_count == 12);

  // A kind mismatch is a null result, not an exception and not a reinterpreting
  // cast, so no RTTI is involved.
  REQUIRE(mesh->cast<kind::texture>() == nullptr);

  const asset_data& read_only = *mesh;
  REQUIRE(read_only.cast<kind::mesh>() == typed);
  REQUIRE(read_only.cast<kind::texture>() == nullptr);

  // The recipe hash is a placeholder carried verbatim. A publication pass
  // identifies the value by shared_ptr identity, not by a stored generation.
  auto recipe_mesh = make_asset_data<kind::mesh>(
      create_kind::recipe, 0x1234, resource_model_test::mesh_data_stub{ .vertex_count = 3 });
  REQUIRE(recipe_mesh->create_by() == create_kind::recipe);
  REQUIRE(recipe_mesh->recipe_hash() == 0x1234);
  REQUIRE(recipe_mesh != mesh);
}

TEST_CASE("asset_lease tracks a set of demanded assets", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/lease_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/lease_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/lease_third");
  const uri fourth_uri = must_make_uri("@texture/cyberverse-engine/lease_fourth");
  const uri missing_uri = must_make_uri("@mesh/cyberverse-engine/lease_missing");

  {
    asset_lease empty;
    REQUIRE_FALSE(empty.is_attached());
    REQUIRE(empty.size() == 0);
    REQUIRE_FALSE(empty.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 0);
    empty.erase(first_uri);
    const std::array<uri, 1> no_targets{ first_uri };
    empty.erase(std::span<const uri>{ no_targets });
    empty.merge(empty);
    asset_lease& empty_alias = empty;
    empty.merge(std::move(empty_alias));
    REQUIRE_FALSE(empty.is_attached());

    asset_lease first = take_lease(owner.acquire(first_uri));
    REQUIRE(first.is_attached());
    REQUIRE(first.size() == 1);
    REQUIRE(first.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 1);
    REQUIRE(owner.asset_count() == 1);

    // A second acquire is an independent lease: the demand count adds up.
    asset_lease duplicate = take_lease(owner.acquire(first_uri));
    REQUIRE(owner.use_count(first_uri) == 2);

    // Copying a lease copies every URI and adds one demand reference per URI.
    asset_lease copied{ first };
    REQUIRE(copied.size() == 1);
    REQUIRE(copied.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 3);

    // Moving transfers the leases without touching the counts.
    asset_lease moved{ std::move(copied) };
    REQUIRE_FALSE(copied.is_attached());
    REQUIRE(moved.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 3);

    asset_lease assigned;
    assigned = moved;
    REQUIRE(assigned.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 4);
    assigned = std::move(moved);
    REQUIRE_FALSE(moved.is_attached());
    REQUIRE(assigned.contains(first_uri));
    REQUIRE(owner.use_count(first_uri) == 3);

    // Bulk acquire returns one lease keyed by URI: the duplicate third_uri
    // collapses into a single demand reference.
    const std::array<uri, 3> targets{ second_uri, third_uri, third_uri };
    asset_lease batch = take_lease(owner.acquire(std::span<const uri>{ targets }));
    REQUIRE(batch.is_attached());
    REQUIRE(batch.size() == 2);
    REQUIRE(batch.contains(second_uri));
    REQUIRE(batch.contains(third_uri));
    REQUIRE(owner.use_count(second_uri) == 1);
    REQUIRE(owner.use_count(third_uri) == 1);

    // A copying merge adds only the missing URIs; the source keeps its entries.
    first.merge(batch);
    REQUIRE(first.size() == 3);
    REQUIRE(first.contains(second_uri));
    REQUIRE(first.contains(third_uri));
    REQUIRE(owner.use_count(first_uri) == 3);
    REQUIRE(owner.use_count(second_uri) == 2);
    REQUIRE(owner.use_count(third_uri) == 2);
    REQUIRE(batch.size() == 2);

    // A copying merge of an overlapping lease keeps the destination entry and
    // leaves the source (and its demand reference) untouched.
    asset_lease overlapping_copy = take_lease(owner.acquire(third_uri));
    first.merge(overlapping_copy);
    REQUIRE(first.size() == 3);
    REQUIRE(overlapping_copy.size() == 1);
    REQUIRE(overlapping_copy.contains(third_uri));
    REQUIRE(owner.use_count(third_uri) == 3);

    // A non-empty self merge is a no-op for both overloads.
    first.merge(first);
    asset_lease& first_alias = first;
    first.merge(std::move(first_alias));
    REQUIRE(first.size() == 3);
    REQUIRE(owner.use_count(first_uri) == 3);
    REQUIRE(owner.use_count(second_uri) == 2);
    REQUIRE(owner.use_count(third_uri) == 3);

    asset_lease extra = take_lease(owner.acquire(fourth_uri));
    asset_lease reassigned = take_lease(owner.acquire(fourth_uri));
    REQUIRE(owner.use_count(fourth_uri) == 2);
    reassigned = assigned;
    REQUIRE(owner.use_count(fourth_uri) == 1);
    REQUIRE(owner.use_count(first_uri) == 4);

    // A moving merge transfers missing URIs and empties the source.
    first.merge(std::move(extra));
    REQUIRE(first.size() == 4);
    REQUIRE(first.contains(fourth_uri));
    REQUIRE_FALSE(extra.is_attached());
    REQUIRE(owner.use_count(fourth_uri) == 1);

    // A moving merge of a duplicate URI releases the source's redundant demand
    // reference and removes the entry, so the moved-from lease becomes empty.
    asset_lease overlapping_move = take_lease(owner.acquire(third_uri));
    REQUIRE(owner.use_count(third_uri) == 4);
    first.merge(std::move(overlapping_move));
    REQUIRE_FALSE(overlapping_move.is_attached());
    REQUIRE(owner.use_count(third_uri) == 3);

    // Erasing is idempotent and drops only this lease's demand reference.
    first.erase(first_uri);
    REQUIRE_FALSE(first.contains(first_uri));
    REQUIRE(first.size() == 3);
    REQUIRE(owner.use_count(first_uri) == 3);

    const std::array<uri, 3> erased{ second_uri, third_uri, missing_uri };
    first.erase(std::span<const uri>{ erased });
    REQUIRE(first.size() == 1);
    REQUIRE(first.contains(fourth_uri));
    REQUIRE(owner.use_count(second_uri) == 1);
    REQUIRE(owner.use_count(third_uri) == 2);

    first.erase(fourth_uri);
    REQUIRE_FALSE(first.is_attached());
    REQUIRE(owner.use_count(fourth_uri) == 0);
  }

  // Every lease above has been destroyed, so all demand references are gone.
  REQUIRE(owner.use_count(first_uri) == 0);
  REQUIRE(owner.use_count(second_uri) == 0);
  REQUIRE(owner.use_count(third_uri) == 0);
  REQUIRE(owner.use_count(fourth_uri) == 0);
  // Releasing demand never removes assets from the manager in this stage.
  REQUIRE(owner.asset_count() == 4);
}

TEST_CASE("asset_lease merge handles duplicate URIs", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/merge_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/merge_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/merge_third");

  {
    asset_lease base = take_lease(owner.acquire(first_uri));
    const std::array<uri, 2> source_targets{ first_uri, second_uri };
    asset_lease source = take_lease(owner.acquire(std::span<const uri>{ source_targets }));
    REQUIRE(owner.use_count(first_uri) == 2);
    REQUIRE(owner.use_count(second_uri) == 1);

    // Copy merge keeps the duplicate in the source and adds only the missing
    // URI to the destination.
    base.merge(source);
    REQUIRE(base.size() == 2);
    REQUIRE(source.size() == 2);
    REQUIRE(base.contains(second_uri));
    REQUIRE(owner.use_count(first_uri) == 2);
    REQUIRE(owner.use_count(second_uri) == 2);

    // Move merge consumes the source completely: the duplicate reference is
    // released, the new URI is transferred, and the source ends up empty.
    const std::array<uri, 2> movable_targets{ first_uri, third_uri };
    asset_lease movable = take_lease(owner.acquire(std::span<const uri>{ movable_targets }));
    REQUIRE(owner.use_count(first_uri) == 3);
    REQUIRE(owner.use_count(third_uri) == 1);

    base.merge(std::move(movable));
    REQUIRE_FALSE(movable.is_attached());
    REQUIRE(base.size() == 3);
    REQUIRE(base.contains(third_uri));
    REQUIRE(owner.use_count(first_uri) == 2);
    REQUIRE(owner.use_count(third_uri) == 1);

    // Non-empty self merges are no-ops.
    base.merge(base);
    asset_lease& base_alias = base;
    base.merge(std::move(base_alias));
    REQUIRE(base.size() == 3);
    REQUIRE(owner.use_count(first_uri) == 2);
    REQUIRE(owner.use_count(second_uri) == 2);
    REQUIRE(owner.use_count(third_uri) == 1);
  }

  REQUIRE(owner.use_count(first_uri) == 0);
  REQUIRE(owner.use_count(second_uri) == 0);
  REQUIRE(owner.use_count(third_uri) == 0);
  REQUIRE(owner.asset_count() == 3);
}

TEST_CASE("recipe_graph assigns graph-wide revisions from one", "[resource][model]") {
  recipe_graph graph;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/recipe_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/recipe_second");

  REQUIRE(graph.size() == 0);
  REQUIRE(graph.next_revision() == 1);

  recipe_node& first = graph.add_node(first_uri);
  REQUIRE(first.uri() == first_uri);
  REQUIRE(first.revision() == 1);
  REQUIRE(graph.next_revision() == 2);
  REQUIRE(graph.find(first_uri) == &first);
  REQUIRE(graph.size() == 1);

  graph.update(first);
  REQUIRE(first.revision() == 2);
  REQUIRE(graph.next_revision() == 3);

  recipe_node& second = graph.add_node(second_uri);
  REQUIRE(second.revision() == 3);
  REQUIRE(graph.next_revision() == 4);
  REQUIRE(graph.find(second_uri) == &second);
  REQUIRE(graph.size() == 2);

  // Re-adding an existing URI returns the existing node and consumes no
  // revision; replacing recipe content is an explicit update.
  recipe_node& duplicate = graph.add_node(first_uri);
  REQUIRE(&duplicate == &first);
  REQUIRE(duplicate.revision() == 2);
  REQUIRE(graph.next_revision() == 4);
  REQUIRE(graph.find(must_make_uri("@mesh/cyberverse-engine/recipe_missing")) == nullptr);
}

TEST_CASE("recipe_graph tracks dependencies and propagates revisions", "[resource][model]") {
  recipe_graph graph;
  const uri a_uri = must_make_uri("@mesh/cyberverse-engine/deps_a");
  const uri b_uri = must_make_uri("@mesh/cyberverse-engine/deps_b");
  const uri c_uri = must_make_uri("@mesh/cyberverse-engine/deps_c");
  const uri d_uri = must_make_uri("@mesh/cyberverse-engine/deps_d");
  const uri e_uri = must_make_uri("@mesh/cyberverse-engine/deps_e");

  recipe_node& a = graph.add_node(a_uri);
  recipe_node& b = graph.add_node(b_uri);
  recipe_node& c = graph.add_node(c_uri);
  recipe_node& d = graph.add_node(d_uri);

  REQUIRE(graph.edge_count() == 0);
  REQUIRE(a.revision() == 1);
  REQUIRE(b.revision() == 2);
  REQUIRE(c.revision() == 3);
  REQUIRE(d.revision() == 4);
  REQUIRE(graph.next_revision() == 5);

  // a depends on b. Only the dependent is bumped; the dependency is unchanged.
  REQUIRE(graph.add_dependency(a, b));
  REQUIRE(graph.edge_count() == 1);
  REQUIRE(a.dependencies().size() == 1);
  REQUIRE(a.dependencies().contains(&b));
  REQUIRE(b.dependents().size() == 1);
  REQUIRE(b.dependents().contains(&a));
  REQUIRE(a.revision() == 5);
  REQUIRE(b.revision() == 2);
  REQUIRE(graph.next_revision() == 6);

  // Duplicate and self edges are rejected without consuming a revision.
  REQUIRE_FALSE(graph.add_dependency(a, b));
  REQUIRE_FALSE(graph.add_dependency(a, a));
  REQUIRE(graph.edge_count() == 1);
  REQUIRE(graph.next_revision() == 6);
  REQUIRE(a.revision() == 5);

  // Add a second dependency of a and a dependency of b. Adding b -> d bumps b
  // and b's transitive dependent a.
  REQUIRE(graph.add_dependency(a, c));
  REQUIRE(a.revision() == 6);
  REQUIRE(graph.next_revision() == 7);

  REQUIRE(graph.add_dependency(b, d));
  REQUIRE(graph.edge_count() == 3);
  REQUIRE(b.revision() == 7);
  REQUIRE(a.revision() == 8);
  REQUIRE(c.revision() == 3);
  REQUIRE(d.revision() == 4);
  REQUIRE(graph.next_revision() == 9);

  REQUIRE(graph.add_dependency(c, d));
  REQUIRE(graph.edge_count() == 4);
  REQUIRE(c.revision() == 9);
  REQUIRE(a.revision() == 10);
  REQUIRE(graph.next_revision() == 11);

  // The graph is a DAG: d cannot depend on a (a -> b -> d) or on b, and no
  // side of a rejected edge, edge count, or revision may change.
  const std::size_t edges_before_cycle = graph.edge_count();
  const revision_type next_before_cycle = graph.next_revision();
  const revision_type a_before_cycle = a.revision();
  const revision_type b_before_cycle = b.revision();
  const revision_type c_before_cycle = c.revision();
  const revision_type d_before_cycle = d.revision();
  REQUIRE_FALSE(graph.add_dependency(d, a));
  REQUIRE_FALSE(graph.add_dependency(d, b));
  REQUIRE(graph.edge_count() == edges_before_cycle);
  REQUIRE(graph.next_revision() == next_before_cycle);
  REQUIRE(a.revision() == a_before_cycle);
  REQUIRE(b.revision() == b_before_cycle);
  REQUIRE(c.revision() == c_before_cycle);
  REQUIRE(d.revision() == d_before_cycle);
  REQUIRE_FALSE(d.dependencies().contains(&a));
  REQUIRE_FALSE(d.dependencies().contains(&b));

  // Diamond: d -> b -> a and d -> c -> a. Updating d bumps all four nodes once.
  graph.update(d);

  // The direct node receives the next revision, then every transitive dependent
  // receives a unique following revision.
  REQUIRE(d.revision() == 11);
  REQUIRE(graph.next_revision() == 15);
  REQUIRE(a.revision() != a_before_cycle);
  REQUIRE(b.revision() != b_before_cycle);
  REQUIRE(c.revision() != c_before_cycle);
  const std::unordered_set<revision_type> diamond_revisions{ a.revision(), b.revision(), c.revision(), d.revision() };
  REQUIRE(diamond_revisions.size() == 4);

  // Updating b only affects b and a; c and d stay at their diamond revisions.
  const revision_type c_after_diamond = c.revision();
  const revision_type d_after_diamond = d.revision();
  graph.update(b);
  REQUIRE(b.revision() == 15);
  REQUIRE(a.revision() == 16);
  REQUIRE(c.revision() == c_after_diamond);
  REQUIRE(d.revision() == d_after_diamond);
  REQUIRE(graph.next_revision() == 17);

  // Removing a -> b bumps a and its dependents only (a has none).
  REQUIRE(graph.remove_dependency(a, b));
  REQUIRE(graph.edge_count() == 3);
  REQUIRE_FALSE(a.dependencies().contains(&b));
  REQUIRE_FALSE(b.dependents().contains(&a));
  REQUIRE(a.revision() == 17);
  REQUIRE(graph.next_revision() == 18);
  REQUIRE_FALSE(graph.remove_dependency(a, b));
  REQUIRE(graph.next_revision() == 18);

  // Removing c -> d bumps c and its transitive dependent a.
  REQUIRE(graph.remove_dependency(c, d));
  REQUIRE(graph.edge_count() == 2);
  REQUIRE(c.revision() == 18);
  REQUIRE(a.revision() == 19);
  REQUIRE(graph.next_revision() == 20);
  REQUIRE_FALSE(d.dependents().contains(&c));

  // A node created later participates in edges like any other node.
  recipe_node& e = graph.add_node(e_uri);
  REQUIRE(e.revision() == 20);
  REQUIRE(graph.next_revision() == 21);
  REQUIRE(graph.add_dependency(a, e));
  REQUIRE(graph.edge_count() == 3);
  REQUIRE(a.revision() == 21);
  REQUIRE(e.revision() == 20);
  REQUIRE(e.dependents().contains(&a));
  REQUIRE(graph.next_revision() == 22);

  REQUIRE(graph.remove_dependency(a, e));
  REQUIRE(graph.edge_count() == 2);
  REQUIRE(a.revision() == 22);
  REQUIRE_FALSE(e.dependents().contains(&a));
  REQUIRE(graph.next_revision() == 23);

  // Remaining edges: a -> c and b -> d.
  REQUIRE(a.dependencies().contains(&c));
  REQUIRE_FALSE(a.dependencies().contains(&e));
  REQUIRE(b.dependencies().contains(&d));
  const std::size_t dependency_sum = a.dependencies().size() + b.dependencies().size() + c.dependencies().size() +
                                     d.dependencies().size() + e.dependencies().size();
  REQUIRE(dependency_sum == graph.edge_count());
}

TEST_CASE("manager acquire returns a demand lease and load handle", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/manager_acquire_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/manager_acquire_second");

  REQUIRE(owner.generation() == initial_generation);
  REQUIRE(owner.asset_count() == 0);
  REQUIRE(owner.use_count(first_uri) == 0);

  auto [single, single_load] = owner.acquire(first_uri);
  REQUIRE_FALSE(single_load.is_attached());
  REQUIRE(single.is_attached());
  REQUIRE(single.size() == 1);
  REQUIRE(single.contains(first_uri));
  REQUIRE(owner.use_count(first_uri) == 1);
  REQUIRE(owner.contains(first_uri));
  REQUIRE(owner.get(first_uri) == nullptr);
  REQUIRE(owner.asset_count() == 1);

  // Acquiring an existing URI only adds an independent demand reference; it
  // does not create a second asset.
  auto [repeated, repeated_load] = owner.acquire(first_uri);
  REQUIRE_FALSE(repeated_load.is_attached());
  REQUIRE(repeated.is_attached());
  REQUIRE(owner.use_count(first_uri) == 2);
  REQUIRE(owner.asset_count() == 1);

  // The bulk overload returns one lease per distinct URI. Duplicates inside
  // the batch collapse into a single demand reference.
  const std::array<uri, 3> targets{ first_uri, second_uri, second_uri };
  auto [bulk, bulk_load] = owner.acquire(std::span<const uri>{ targets });
  REQUIRE_FALSE(bulk_load.is_attached());
  REQUIRE(bulk.is_attached());
  REQUIRE(bulk.size() == 2);
  REQUIRE(bulk.contains(first_uri));
  REQUIRE(bulk.contains(second_uri));
  REQUIRE(owner.use_count(first_uri) == 3);
  REQUIRE(owner.use_count(second_uri) == 1);
  REQUIRE(owner.asset_count() == 2);
  REQUIRE(owner.generation() == initial_generation);

  // A batch whose targets all already exist takes the shared-lock path and
  // still takes one new demand reference per distinct URI.
  auto [existing, existing_load] = owner.acquire(std::span<const uri>{ targets });
  REQUIRE_FALSE(existing_load.is_attached());
  REQUIRE(existing.size() == targets.size() - 1);
  REQUIRE(owner.use_count(first_uri) == 4);
  REQUIRE(owner.use_count(second_uri) == 2);
  REQUIRE(owner.asset_count() == 2);

  // An empty batch leases nothing and touches no asset.
  auto [no_targets, no_targets_load] = owner.acquire(std::span<const uri>{});
  REQUIRE_FALSE(no_targets_load.is_attached());
  REQUIRE_FALSE(no_targets.is_attached());
  REQUIRE(owner.asset_count() == 2);
}

TEST_CASE("manager get returns asset data maps and optional generation", "[resource][model]") {
  manager owner;
  const uri target_uri = must_make_uri("@mesh/cyberverse-engine/manager_get_target");
  const uri missing_uri = must_make_uri("@mesh/cyberverse-engine/manager_get_missing");
  const std::array<uri, 2> lookup{ target_uri, missing_uri };

  // Every requested URI gets an entry; missing assets map to null and are not
  // created by a read.
  generation_type observed = 123;
  const data_map absent = owner.get(std::span<const uri>{ lookup }, &observed);
  REQUIRE(observed == initial_generation);
  REQUIRE(absent.size() == lookup.size());
  REQUIRE(absent.at(target_uri) == nullptr);
  REQUIRE(absent.at(missing_uri) == nullptr);
  REQUIRE(owner.asset_count() == 0);

  // A demand lease keeps the slot present; the unloaded value is still
  // reported as null together with the current generation.
  {
    auto [acquired_lease, acquired_load] = owner.acquire(target_uri);
    REQUIRE(acquired_lease.is_attached());
    REQUIRE_FALSE(acquired_load.is_attached());
    generation_type current = 123;
    const data_map values = owner.get(std::span<const uri>{ lookup }, &current);
    REQUIRE(current == initial_generation);
    REQUIRE(values.size() == lookup.size());
    REQUIRE(values.at(target_uri) == nullptr);
    REQUIRE(owner.asset_count() == 1);
    REQUIRE(owner.use_count(target_uri) == 1);

    // The out-generation parameter is optional.
    const data_map plain = owner.get(std::span<const uri>{ lookup });
    REQUIRE(plain.size() == lookup.size());
    REQUIRE(plain.at(target_uri) == nullptr);
  }

  // There is no public reaping entry point in this stage, so releasing the
  // last lease leaves the asset in place for the future update pass.
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.contains(target_uri));
  REQUIRE(owner.use_count(target_uri) == 0);

  // Any URI range can be used, including a plain array, and duplicate URIs
  // collapse into one map entry.
  const std::array<uri, 3> duplicates{ target_uri, missing_uri, target_uri };
  const data_map from_array = owner.get(duplicates);
  REQUIRE(from_array.size() == 2);
  REQUIRE(from_array.at(target_uri) == nullptr);
  REQUIRE(from_array.at(missing_uri) == nullptr);
}

TEST_CASE("manager compute_updates compares held asset data pointers", "[resource][model]") {
  manager owner;
  const uri tracked_uri = must_make_uri("@mesh/cyberverse-engine/compute_updates_tracked");
  const uri untracked_uri = must_make_uri("@texture/cyberverse-engine/compute_updates_untracked");

  auto [lease, load] = owner.acquire(tracked_uri);
  REQUIRE(lease.is_attached());
  REQUIRE_FALSE(load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.use_count(tracked_uri) == 1);

  // Holding no data (null pointers) while the manager publishes nothing is not
  // a difference. The caller map is handed over directly, exactly like
  // asset_set::update does.
  data_map held_map{ { tracked_uri, nullptr }, { untracked_uri, nullptr } };
  const manager::updates_diff no_change = owner.compute_updates(held_map);
  REQUIRE(no_change.generation == owner.generation());
  REQUIRE(no_change.updated.empty());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.use_count(tracked_uri) == 1);

  // A held value differs from the manager's current null slot, so the URI is
  // reported as changed with a null current value. A null held value for an
  // untracked URI stays unchanged.
  const auto held_data =
      make_asset_data<kind::mesh>(create_kind::manual, 0, resource_model_test::mesh_data_stub{ .vertex_count = 1 });
  held_map.insert_or_assign(tracked_uri, held_data);
  const manager::updates_diff changed = owner.compute_updates(held_map);
  REQUIRE(changed.generation == owner.generation());
  REQUIRE(changed.updated.size() == 1);
  REQUIRE(changed.updated.contains(tracked_uri));
  REQUIRE(changed.updated.at(tracked_uri) == nullptr);

  // A vector of explicit (uri, held data) pairs is accepted too.
  const held_entries held_pairs{ { tracked_uri, held_data }, { untracked_uri, nullptr } };
  const manager::updates_diff pair_changed = owner.compute_updates(held_pairs);
  REQUIRE(pair_changed.generation == owner.generation());
  REQUIRE(pair_changed.updated.size() == 1);
  REQUIRE(pair_changed.updated.contains(tracked_uri));

  // The "held pointer == current non-null pointer" branch is unreachable until
  // the manager publication pass exists; see docs/resource_model.md.

  // compute_updates registers no demand and creates no slot.
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.use_count(tracked_uri) == 1);
}

TEST_CASE("asset_set tracks acquired URIs, updates and pins copies", "[resource][model]") {
  manager owner;
  const uri first_uri = must_make_uri("@mesh/cyberverse-engine/asset_set_first");
  const uri second_uri = must_make_uri("@texture/cyberverse-engine/asset_set_second");
  const uri third_uri = must_make_uri("@texture/cyberverse-engine/asset_set_third");

  asset_set set{ owner };
  REQUIRE(set.pin().size() == 0);
  REQUIRE(set.get(first_uri) == nullptr);

  const auto first_load = set.acquire(first_uri);
  REQUIRE_FALSE(first_load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.use_count(first_uri) == 1);
  REQUIRE(set.get(first_uri) == nullptr);
  REQUIRE(set.pin().size() == 1);

  // A duplicate acquire keeps one tracked URI and one demand reference: the
  // manager lease is consumed by the set's lease merge.
  const auto duplicate_load = set.acquire(first_uri);
  REQUIRE_FALSE(duplicate_load.is_attached());
  REQUIRE(owner.asset_count() == 1);
  REQUIRE(owner.use_count(first_uri) == 1);
  REQUIRE(set.pin().size() == 1);

  const asset_set::snapshot before = set.pin();
  REQUIRE(before.size() == 1);
  REQUIRE(before.contains(first_uri));
  REQUIRE(before.get(first_uri) == nullptr);
  REQUIRE(before.generation() == owner.generation());

  const std::array<uri, 2> batch{ second_uri, third_uri };
  const auto batch_load = set.acquire(std::span<const uri>{ batch });
  REQUIRE_FALSE(batch_load.is_attached());
  REQUIRE(owner.asset_count() == 3);
  REQUIRE(owner.use_count(second_uri) == 1);
  REQUIRE(owner.use_count(third_uri) == 1);

  // pin() copies the current map: the old view does not grow with the set.
  REQUIRE(before.size() == 1);
  REQUIRE(set.pin().size() == 3);
  REQUIRE(set.get(second_uri) == nullptr);

  // No asset data has been published by the manager in this stage, so update()
  // applies no changes but still reports bookkeeping.
  const asset_set::update_result result = set.update();
  REQUIRE_FALSE(result.updated);
  REQUIRE(result.updated_count == 0);
  REQUIRE(result.acquired_count == 3);
  REQUIRE(result.loaded_count == 0);
  REQUIRE(result.missing_count == 3);
  REQUIRE(result.generation == owner.generation());

  const asset_set::snapshot after = set.pin();
  REQUIRE(after.size() == 3);
  REQUIRE(after.contains(second_uri));
  REQUIRE(after.get(second_uri) == nullptr);
  REQUIRE(after.generation() == result.generation);
}
