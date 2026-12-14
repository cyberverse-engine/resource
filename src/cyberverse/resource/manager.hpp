/**
 * @file manager.hpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Top-level resource manager facade
 * @version 0.12
 * @date 2026-12-08
 *
 * @copyright Copyright (c) 2026
 *
 */
#pragma once

#include <concepts>
#include <cstddef>
#include <expected>
#include <memory>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <string>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/detail/asset_slot_set.hpp"
#include "cyberverse/resource/detail/producer_registry.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/version.hpp"
#include "cyberverse/runtime/execution/handle.hpp"

namespace cyberverse {
namespace resource {

namespace detail {
class load_coordinator;
} // namespace detail

/**
 * @brief Top-level facade that owns every asset slot and publishes asset data.
 *
 * The manager owns one private nested `state`, which holds the committed
 * `detail::recipe_graph`, the `detail::asset_slot_set`, and the single state
 * mutex. It also owns the immutable `detail::producer_registry` used to resolve
 * recipe producers and a `detail::load_coordinator` that validates and commits
 * recipe updates. The state mutex protects both the graph and the published
 * asset slots; `detail::asset_slot_set::generation()` is atomic. Slots are held
 * through `std::shared_ptr<detail::asset_slot>` and leases share their
 * ownership, so a lease may outlive the manager. The manager must outlive every
 * call made through it and every `asset_set` bound to it.
 *
 * This public header includes `detail/asset_slot_set.hpp`,
 * `detail/recipe_graph.hpp`, and `detail/producer_registry.hpp` because the
 * private state and registry are held by value. That is a deliberate exception
 * to the usual public-header/detail-header boundary: consumers must not name or
 * use the detail types exposed transitively. `detail::load_coordinator` is a
 * friend and operates on the same private state.
 *
 * Demand and loading are one operation now: `acquire()` registers demand
 * synchronously and returns a tuple of the demand lease and a non-owning
 * `load_handle_type` observing the load it starts. Targets that already have
 * published data complete immediately; the remaining targets are submitted as
 * one acquire request and evaluated by the manager-owned load coordinator. The
 * lease holds at most one demand reference per distinct URI.
 *
 * Observation is split into three entry points:
 * - `get(uri)` returns the current asset data of one asset.
 * - `get(range, out_generation)` returns one current value per requested URI and
 *   optionally writes the manager generation observed under the same lock.
 * - `compute_updates(range)` compares caller-held `shared_ptr<asset_data>`
 *   pointers with the manager's current values and returns only the changed
 *   entries as an `updates_diff`.
 *
 * Acquire locking: the common case (slot already exists) takes only the shared
 * lock and fills the lease there. Only a missing slot upgrades to the unique
 * lock to insert the map entry. The bulk overload keeps the shared lock while
 * every target is present and upgrades once at the first miss; the demand
 * references taken before the hand-off keep their slots out of the reaping
 * pass. The state lock is released before submitting the acquire request,
 * because coordinator admission derives the plan under that same lock. If a
 * future profile shows a very large bulk acquire stalling a frame, add a
 * chunked synchronous API rather than an asynchronous acquire.
 *
 * Locking:
 * - `get()` (single and range), `compute_updates()`, `asset_contains()`,
 *   `asset_count()`, and `asset_use_count()` take the state shared lock.
 * - `acquire()` uses the shared fast path above and takes the unique lock only
 *   to create missing slots.
 * - The commit path takes the unique lock: it replaces slot data and advances
 *   the slot set's generation inside that lock, so a reader that copies a value
 *   under the shared lock sees a consistent graph/data pair. The future reaping
 *   pass will use the same lock.
 * - `asset_generation()` is a lock-free atomic load from the slot set.
 *
 * Versions and reaping: the slot set's generation is the epoch of the
 * manager's published asset-data table. A successful coordinator commit
 * increments it under the unique lock and stores the new `asset_data` in the
 * slot. Values do not carry a generation themselves: `compute_updates` detects
 * a change by comparing `std::shared_ptr<asset_data>` identity, so republishing
 * a URI always produces a new pointer. A slot with demand count zero is not
 * reaped by a lease destructor (that would race with readers); the future
 * reaping pass releases the data and erases the map entry under the unique
 * lock. That pass is not implemented in this stage, so releasing a lease
 * currently leaves the slot in the map.
 *
 * Stage boundary: acquire, `get`, `compute_updates`, `asset_contains`,
 * `asset_generation`, `asset_count`, and `asset_use_count` are implemented as
 * in-memory reads/bookkeeping plus acquire-driven loading. Asset-data
 * publication, including generation bumps, is implemented through the
 * coordinator commit; reaping and recipe query/edit APIs are still future work.
 * Acquire-driven producer execution runs on the scheduler pool, so the caller
 * must initialize `runtime::execution::default_scheduler()` before a load that
 * actually needs producer work; the returned handle then reports any
 * submission error.
 *
 * Recipe storage: the private manager state owns the committed
 * `detail::recipe_graph`. `spawn_upsert_recipe()` converts public `desc::recipe`
 * values into internal definitions and submits a request to the manager-owned
 * load coordinator. Graph validation, cycle detection, execution, and commit
 * are coordinator responsibilities; recipe query/edit APIs remain future work.
 *
 * Lifecycle: `asset_set` and every acquire call require a live manager. A lease
 * shares ownership of its slots through `detail::asset_slot`'s `shared_ptr`, so
 * a lease may outlive the manager and remains safe to destroy; the manager must
 * not be accessed through a dangling pointer after destruction.
 *
 * Thread safety: the query and acquire methods are safe for concurrent
 * callers. Loaded work runs on the scheduler pool; acquire itself does not
 * create a thread and the coordinator joins its jobs during destruction.
 *
 * The trivial observers (constructors/destructor, `get(uri)`, the range `get`
 * and `compute_updates` templates, `asset_contains`, `asset_generation`,
 * `asset_count`) are inline here and forward to the private manager state.
 * `asset_use_count` and the acquire overloads live in `manager.cpp`.
 */
class manager {
private:
  /**
   * @brief Committed manager state: graph, slots, and their shared lock.
   *
   * The single mutex protects both the recipe graph and the asset slot set, so
   * a recipe commit can update configuration and published data atomically.
   * This type is private to manager; the load coordinator is a friend so it can
   * operate on the same private state without a public accessor.
   */
  struct state {
    /** @brief Committed recipe topology and immutable definitions. */
    detail::recipe_graph graph;

    /** @brief Published asset slots and the asset-data generation. */
    detail::asset_slot_set slots;

    /** @brief Single lock protecting both @c graph and @c slots. */
    mutable std::shared_mutex mutex;
  };

  friend class detail::load_coordinator;

public:
  /** @brief Non-owning observer of one submitted load. */
  using load_handle_type = runtime::execution::handle<std::expected<void, std::error_code>>;

  /** @brief Producer implementations keyed by their stable id. */
  using producer_map_type = std::unordered_map<std::string, std::unique_ptr<producer_base>>;

  /**
   * @brief Create a manager with no producer implementations.
   *
   * The empty registry is valid for asset operations; recipe upserts that name
   * a producer fail until a manager with a populated map is constructed.
   */
  manager();

  /**
   * @brief Create a manager owning @p producers.
   *
   * The map is moved into the manager-owned producer registry. Keys must be
   * non-empty and values non-null.
   *
   * @param producers Complete producer id-to-implementation map
   *
   * @throw std::invalid_argument When an id is empty or an implementation is null
   * @throw std::bad_alloc When allocating the registry map fails
   */
  explicit manager(producer_map_type producers);

  manager(const manager&) = delete;
  manager(manager&&) = delete;
  manager& operator=(const manager&) = delete;
  manager& operator=(manager&&) = delete;
  ~manager();

  /**
   * @brief Current published asset data of @p target.
   *
   * The returned shared_ptr keeps the data version alive independently of the
   * slot, so a replacement never invalidates it. The call does not register
   * demand; callers that must keep an asset loaded across updates should
   * acquire a lease through `acquire()` or an `asset_set`.
   *
   * @param target URI to query
   * @return Published asset data, or null when the slot does not exist or has
   *         not been loaded yet
   */
  [[nodiscard]] std::shared_ptr<asset_data> get(uri target) const {
    std::shared_lock lock(state_.mutex);
    return state_.slots.data_of(state_.slots.find(target));
  }

  /**
   * @brief Current asset data of every URI in an input range at one generation.
   *
   * Accepts any input range whose value type is `uri` (span, array, vector,
   * ...), so callers can pass a demand collection without materializing a
   * contiguous copy. A single shared lock covers the generation and every
   * requested entry, so all values belong to the same published generation.
   * Missing or unloaded slots map to null; duplicates collapse because the
   * result is keyed by URI. The call does not register demand and never creates
   * a slot.
   *
   * @tparam Range Input range with `uri` values
   * @param targets URIs to query
   * @param out_generation When non-null, receives the generation observed with
   *        the returned values
   * @return One value per unique requested URI, null when missing/unloaded
   *
   * @throw std::bad_alloc When building the result map fails
   */
  template <std::ranges::input_range Range>
    requires std::same_as<std::ranges::range_value_t<Range>, uri>
  [[nodiscard]] std::unordered_map<uri, std::shared_ptr<asset_data>>
  get(Range&& targets, generation_type* out_generation = nullptr) const {
    std::shared_lock lock(state_.mutex);

    const generation_type generation = state_.slots.generation();
    if (out_generation != nullptr) {
      *out_generation = generation;
    }

    std::unordered_map<uri, std::shared_ptr<asset_data>> data;
    if constexpr (std::ranges::sized_range<Range>) {
      data.reserve(static_cast<std::size_t>(std::ranges::size(targets)));
    }
    for (const uri target : targets) {
      data.emplace(target, state_.slots.data_of(state_.slots.find(target)));
    }
    return data;
  }

  /** @brief Difference between caller-held asset data and current values. */
  struct updates_diff {
    /**
     * @brief Asset-table generation observed with the changed values.
     *
     * This is the published asset-data epoch, not the recipe-graph revision;
     * recipe revision is queried separately through `recipe_revision()`.
     */
    generation_type generation = initial_generation;
    /**
     * @brief Changed entries keyed by URI; null means no current data.
     *
     * An entry is present exactly when the URI's current published data
     * pointer differs from the held pointer supplied by the caller.
     */
    std::unordered_map<uri, std::shared_ptr<asset_data>> updated;
  };

  /**
   * @brief Difference between caller-held asset data and current values.
   *
   * `updated` contains one entry for every input URI whose current published
   * `std::shared_ptr<asset_data>` differs from the pointer supplied by the
   * caller. The comparison is by pointer identity, not by content: asset data
   * is immutable and every publication produces a new value, so the same
   * pointer means "unchanged" and a different pointer (including null) means
   * "changed". A null held pointer means the caller holds no data for that URI,
   * so a currently unloaded URI (null) produces no entry. The mapped value is
   * the manager's current data and may be null: a null entry means the URI is
   * currently unloaded and the caller should clear its held value while keeping
   * the demand/URI.
   *
   * Unchanged URIs are omitted, so a caller that already holds most values pays
   * only for the changed entries. The input range is traversed once and is never
   * copied or materialized: callers such as `asset_set` can pass their own
   * URI-to-asset-data map directly.
   *
   * Recipe revision is deliberately not part of this diff. Revision versions
   * the graph and lives on `detail::recipe_node`; it is not stored on
   * `asset_data` and is not comparable with an asset pointer. A commit can
   * advance the graph revision while publishing the same value pointer, and an
   * acquire commit can publish new values without changing the revision, so
   * consumers that also need the graph epoch must read `recipe_revision()`.
   *
   * @tparam Range Input range whose elements are convertible to
   *         `std::pair<uri, std::shared_ptr<asset_data>>`; URIs should be
   *         unique
   * @param held Held data per URI; null when no data is held
   * @return Manager generation plus one current value per changed URI
   *
   * @throw std::bad_alloc When building the result map fails
   */
  template <std::ranges::input_range Range>
    requires std::convertible_to<std::ranges::range_reference_t<Range>, std::pair<uri, std::shared_ptr<asset_data>>>
  [[nodiscard]] updates_diff compute_updates(Range&& held) const {
    std::shared_lock lock(state_.mutex);

    updates_diff result;
    result.generation = state_.slots.generation();
    for (auto&& entry : held) {
      const uri target = entry.first;

      std::shared_ptr<asset_data> current = state_.slots.data_of(state_.slots.find(target));
      if (current != entry.second) {
        result.updated.emplace(target, std::move(current));
      }
    }
    return result;
  }

  /**
   * @brief Whether a slot exists for @p target.
   *
   * A slot exists as soon as demand is registered for it, even if no data has
   * been loaded yet. Use `get() != nullptr` to test for loaded data.
   *
   * @param target URI to query
   * @return True when the slot is present in the manager map
   */
  [[nodiscard]] bool asset_contains(uri target) const {
    std::shared_lock lock(state_.mutex);
    return state_.slots.contains(target);
  }

  /**
   * @brief Register demand for @p target and start its load when needed.
   *
   * The common path takes only the shared lock and returns a lease holding the
   * existing slot. A missing slot upgrades to the unique lock to insert the map
   * entry. Demand registration is synchronous; when the target has no published
   * data, the call additionally submits one acquire request to the load
   * coordinator after releasing the state lock. The returned handle observes
   * that request; if the target is already published, the handle is already
   * attached and successful and no producer runs.
   *
   * A non-empty acquire always returns an attached handle. Errors and
   * cancellation are reported through the handle's
   * `std::expected<void, std::error_code>` value; an unknown recipe completes
   * with `std::errc::no_such_file_or_directory`, and an uninitialized scheduler
   * completes with the scheduler's error code.
   *
   * @param target URI to acquire
   * @return Demand lease for @p target plus a non-owning load observer
   *
   * @throw std::bad_alloc When creating the slot, the lease, or the request fails
   */
  [[nodiscard]] std::tuple<asset_lease, load_handle_type> acquire(uri target);

  /**
   * @brief Register demand for every distinct URI in @p targets and load them.
   *
   * Returns one lease containing one demand reference per distinct URI plus a
   * non-owning observer of the load of the targets that were not published at
   * registration time. Duplicate URIs (repeated in the input) collapse into a
   * single reference; call `acquire()` again if independent demand references
   * are required. The lease map has no meaningful iteration order.
   *
   * Every missing target is submitted as one acquire request, so the batch
   * shares that plan's atomic failure domain. If no target needs loading, the
   * returned handle is already attached and successful. An empty input returns
   * an empty lease and an unattached handle.
   *
   * The shared lock is held while every target already exists. The first miss
   * releases it and continues under the unique lock, creating the remaining
   * slots; the demand references taken before the hand-off keep those slots out
   * of the reaping pass. If an allocation throws, the partially built lease is
   * destroyed and releases the counts already taken; newly created slots stay
   * in the map at zero demand.
   *
   * @param targets URIs to acquire
   * @return Demand lease for every distinct input URI plus a load observer
   *
   * @throw std::bad_alloc When creating a slot, a lease entry, or the request fails
   */
  [[nodiscard]] std::tuple<asset_lease, load_handle_type> acquire(std::span<const uri> targets);

  /**
   * @brief Build a recipe update and submit it to the load coordinator.
   *
   * Each description is converted into a `detail::recipe_definition` before
   * queueing. This stage validates URI text, derives the output kind from the
   * URI, validates producer lookup, per-definition dependency structure, and
   * the producer contract, and it decodes source producer parameters through
   * the resolved producer. It does
   * not check whether dependency URIs exist in the graph, whether they form a
   * cycle, or whether they overwrite an existing recipe. Those graph checks are
   * performed by `detail::load_coordinator::pump()`.
   *
   * A synchronous conversion error completes the returned handle with
   * `std::unexpected(error)`. Parameter-decoding errors returned by the
   * producer are forwarded unchanged; exceptions thrown by a producer's
   * `load_params()` are converted to `std::errc::invalid_argument`. On
   * successful conversion the request is queued; graph validation, stdexec
   * submission, and commit happen asynchronously. The returned handle is
   * non-owning and remains valid while its shared completion state is alive.
   *
   * @pre `runtime::execution::default_scheduler()` has been initialized before
   *      a valid update is submitted; otherwise the handle completes with the
   *      scheduler's submission error.
   *
   * @param descriptions Public recipe descriptions to submit
   * @return Typed completion observer for the submitted update
   *
   * @throw std::invalid_argument When a dependency name is empty or a batch
   *        contains duplicate recipe URIs
   * @throw ... Whatever producer implementations throw from validate()
   * @throw std::bad_alloc When constructing a definition or queue entry fails
   */
  [[nodiscard]] load_handle_type spawn_upsert_recipe(std::span<const desc::recipe> descriptions);

  /**
   * @brief Generation of the published asset-data table.
   *
   * @return Manager generation; `initial_generation` before any publication
   */
  [[nodiscard]] generation_type asset_generation() const noexcept { return state_.slots.generation(); }

  /**
   * @brief Revision of the committed recipe graph.
   *
   * The value starts at `initial_revision`. A successful update commit merges
   * its plan subgraph and advances this revision exactly once; acquire commits,
   * failed loads, and cancellations do not change it. The value is graph-local:
   * it describes this manager's recipe graph only, cannot be compared with another
   * manager's revision, and is not a content identity.
   *
   * @return Committed recipe-graph revision
   */
  [[nodiscard]] revision_type recipe_revision() const {
    std::shared_lock lock(state_.mutex);
    return state_.graph.revision();
  }

  /**
   * @brief Number of assets currently tracked by the manager.
   *
   * One slot is tracked per asset URI, including assets that are not loaded yet.
   *
   * @return Asset count
   */
  [[nodiscard]] std::size_t asset_count() const {
    std::shared_lock lock(state_.mutex);
    return state_.slots.size();
  }

  /**
   * @brief Current demand count of the slot bound to @p target.
   *
   * This is the number of live `asset_lease` demand references on the slot. It
   * is a read-only diagnostic observer: the call does not register demand, does
   * not create a slot, and does not affect reaping.
   *
   * @param target URI to query
   * @return Demand count, or 0 when the slot does not exist
   */
  [[nodiscard]] std::size_t asset_use_count(uri target) const;

private:
  /**
   * @brief Convert one public description into an internal definition.
   *
   * Resolves the target URI and kind, all dependency URIs, and the producer
   * implementation; binds source producer parameters through that producer's
   * `load_params()`; validates the producer contract; then constructs the
   * immutable definition. This is the only place where a producer is resolved
   * for a recipe, so one description performs exactly one registry lookup.
   *
   * @param description Public recipe description
   * @return Definition, or the first URI/producer/parameter/validation error
   *
   * @throw std::invalid_argument When a dependency name is empty, a dependency
   *        URI is duplicated or equals the target, or the producer id is empty
   * @throw ... Whatever the producer implementation throws from validate()
   */
  [[nodiscard]] std::expected<detail::recipe_definition, std::error_code>
  make_recipe_definition(const desc::recipe& description) const;

  /**
   * @brief Submit one acquire request for @p targets.
   *
   * Must be called without holding the manager state lock: coordinator
   * admission derives the plan under that lock on the caller thread.
   *
   * @param targets Non-empty acquire roots; ownership is transferred
   * @return Non-owning observer of the submitted request
   *
   * @throw std::bad_alloc When queueing the request fails
   */
  [[nodiscard]] load_handle_type submit_acquire(std::vector<uri> targets);

  /**
   * @brief Immutable producer registry.
   *
   * Declared before `state_` so graph definitions holding non-owning producer
   * pointers are destroyed before the registry they point into.
   */
  detail::producer_registry producers_;

  /** @brief Private committed graph/slots state and its shared lock. */
  state state_;

  /**
   * @brief Queueing and commit coordinator.
   *
   * Declared after @c state_ so the coordinator is destroyed before the state
   * and producer registry it references. `manager.hpp` holds it through a
   * unique pointer because `load_coordinator.hpp` includes this header; the
   * destructor is defined in manager.cpp where the type is complete.
   */
  std::unique_ptr<detail::load_coordinator> coordinator_;
};

} // namespace resource
} // namespace cyberverse
