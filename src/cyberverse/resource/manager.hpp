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

#include "cyberverse/resource/anchor_handle.hpp"
#include "cyberverse/resource/anchor_statistics.hpp"
#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/detail/producer_registry.hpp"
#include "cyberverse/resource/detail/recipe_graph.hpp"
#include "cyberverse/resource/detail/slot_table.hpp"
#include "cyberverse/resource/producer_base.hpp"
#include "cyberverse/resource/shared_handle.hpp"
#include "cyberverse/resource/snapshot.hpp"
#include "cyberverse/resource/types.hpp"
#include "cyberverse/resource/uri.hpp"

namespace cyberverse {
namespace resource {

namespace detail {
class load_coordinator;
class slot_table;
} // namespace detail

/**
 * @brief Top-level facade owning recipe state, slots, and loading.
 *
 * The manager owns a producer registry, a `detail::slot_table` for every
 * current URI/bindless version, one private `state` holding the committed
 * `detail::recipe_graph`, and a load coordinator. The state mutex protects only
 * the recipe graph; the slot table has its own lock. The coordinator acquires
 * the state lock before any slot-table lock, and no slot-table operation ever
 * takes the state lock, so that order is the only supported nesting.
 *
 * Demand is provided by owning `anchor_handle` values held in an `anchor_set`,
 * `prefetch_set`, or by the caller directly. Requesting an anchor only creates
 * or reuses the stable URI slot and registers demand. Unknown and intermediate
 * URIs stay bound but unbound until a later terminal commit publishes to the
 * same slot. Loading is explicit through `spawn_load()`, which returns a
 * request `load_handle_type`. `stats(anchors)` returns a resource statistics
 * snapshot at the call and never triggers or observes a load. Both containers
 * expose the same `stats()` operation. There is no public `acquire` entry
 * point; `spawn_load(uri)` is the explicit URI trigger.
 *
 * Consumer reads:
 * - `get<T>(uri)` returns the current published owner as
 *   `shared_handle<const T>`, or an empty handle when absent, unloaded, or
 *   type-mismatched. It neither creates demand nor creates a slot.
 * - `anchor_set`/`prefetch_set` supply anchor statistics snapshots, while
 *   snapshots supply fixed versions; `get<T>` is a point-in-time convenience
 *   read.
 * - `use_count(uri)` is a diagnostic owner count and has no demand side effect.
 * - `recipe_revision()` is the graph-local committed revision.
 *
 * Publication and reaping: only the load coordinator commits recipe output,
 * publishing terminal `shared_owner` values into the slot table. Releasing the
 * last anchor owner queues a URI slot for deferred release; `pin()` and
 * `reap_pending()` drain that queue. Bindless slots and URI slots follow the same
 * owner-count rules, while only bindless slots are removed from the registry.
 *
 * `spawn_upsert_recipe()` and explicit load submission require
 * `runtime::execution::default_scheduler()` when producer work is needed. The
 * returned load handle reports submission or execution errors; a manager
 * constructed before scheduler initialization can still be queried and
 * anchored. Recipe query/edit APIs remain future work.
 *
 * Lifecycle: every manager call requires a live manager. Pinned snapshots and
 * concrete `shared_handle` values keep their observed versions alive after the
 * manager is destroyed; an anchor handle keeps its slot record alive but not
 * the manager facade. Loaded work runs on the scheduler pool; the coordinator
 * joins every job during destruction, and manager destruction may run
 * concurrently with `scheduler::close()` because both drain the shared scope.
 *
 * Thread safety: reads, anchor requests, loading, publication, and pinning are
 * safe for concurrent callers. `get<T>` and `stats()` may query one slot while
 * a commit replaces its version without invalidating previously returned
 * handles.
 */
class manager {
private:
  /**
   * @brief Committed manager state: recipe graph and its lock.
   *
   * The mutex protects the recipe graph. Slot publication uses the manager's
   * separate slot-table lock, always acquired after this one by the coordinator.
   * This type is private to manager; the load coordinator is a friend so it can
   * operate on the same private state without a public accessor.
   */
  struct state {
    /** @brief Committed recipe topology and immutable definitions. */
    detail::recipe_graph graph;

    /** @brief Lock protecting the committed graph. */
    mutable std::shared_mutex mutex;
  };

  friend class detail::load_coordinator;

public:
  /** @brief Non-owning observer of one submitted load. */
  using load_handle_type = resource::load_handle_type;

  /** @brief Producer implementations keyed by their stable id. */
  using producer_map_type = std::unordered_map<std::string, std::unique_ptr<producer_base>>;

  /**
   * @brief Create a manager with no producer implementations.
   *
   * The empty registry is valid for asset operations; recipe upserts that name
   * a producer fail until a manager with a populated map is constructed.
   */
  manager() : manager(producer_map_type{}) {}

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
   * @brief Current published asset exposed as a typed consumer handle.
   *
   * This is the consumer-facing read path. The shared_owner token must match
   * @p T; a missing, unloaded, or differently typed asset yields an empty
   * handle. The call does not register manager demand or pin the URI against
   * future updates; the returned handle retains the concrete version it
   * observed.
   *
   * @tparam T Concrete payload type to request, without const
   * @param target URI to query
   * @return Typed handle to the current value, or an empty handle
   */
  template <typename T>
    requires(detail::is_shared_owner_value_v<T> && !std::is_const_v<T>)
  [[nodiscard]] shared_handle<const T> get(uri target) const {
    const std::shared_ptr<const shared_owner> owner = slot_table_->published_owner(target);
    return owner ? shared_handle<const T>{ owner } : shared_handle<const T>{};
  }

  /**
   * @brief Create an unbound bindless anchor.
   *
   * The slot has no URI and no current version. The returned anchor owns one
   * hard-demand reference. Publishing a version through `publish()` makes it
   * ready; snapshots can include the unbound anchor and resolve it as empty.
   *
   * @return Owning handle to the new bindless slot
   * @throw std::bad_alloc When allocating the slot record fails
   */
  [[nodiscard]] anchor_handle make_anchor() { return slot_table_->make_anchor(); }

  /**
   * @brief Create an owning anchor for a managed URI.
   *
   * Any valid URI can be bound before its recipe is committed. The returned
   * anchor binds to the stable URI-bound slot and establishes hard demand; it
   * never starts a load. Unknown and intermediate URIs remain unbound, and a
   * later terminal commit publishes into this same slot so the anchor observes
   * the value without being recreated. Use `spawn_load(uri)` when the caller
   * wants to start loading explicitly.
   *
   * @param target Managed URI; its recipe may not be committed yet
   * @return Owning anchor to the URI slot
   * @throw std::invalid_argument When @p target is an invalid URI
   * @throw std::bad_alloc When allocating the slot record or anchor fails
   */
  [[nodiscard]] anchor_handle make_anchor(uri target) { return slot_table_->make_anchor(target); }

  /**
   * @brief Adopt an existing typed version as a ready bindless resource.
   *
   * The concrete shared_owner is retained by the new slot. The supplied handle
   * is only used to transfer that reference; the returned anchor is an
   * independent logical owner and does not carry a URI or resource kind.
   *
   * @tparam T Concrete object type stored in @p content, possibly const
   * @param content Concrete version to adopt; must be non-empty
   * @return Owning handle to the new bindless slot
   * @throw std::invalid_argument When @p content is empty
   * @throw std::bad_alloc When allocating the slot record fails
   */
  template <typename T>
    requires(detail::is_shared_owner_value_v<T>)
  [[nodiscard]] anchor_handle adopt(shared_handle<T> content) {
    return adopt_owner(content.owner());
  }

  /**
   * @brief Publish a new concrete version to a bindless slot.
   *
   * The previous version is not mutated. Existing snapshots and shared_handle
   * values keep the old version alive; this manager releases only its own
   * current-version reference. URI-bound and foreign slots are rejected.
   *
   * @tparam T Concrete object type stored in @p content, possibly const
   * @param anchor Non-empty handle to a bindless slot owned by this manager
   * @param content New concrete version; must be non-empty
   * @throw std::invalid_argument When the anchor is empty/foreign/not bindless or
   *        @p content is empty
   */
  template <typename T>
    requires(detail::is_shared_owner_value_v<T>)
  void publish(const anchor_handle& anchor, const shared_handle<T>& content) {
    publish_owner(anchor, content.owner());
  }

  /**
   * @brief Observe one anchor's source state.
   *
   * @param anchor Anchor to inspect
   * @return Current availability; empty/foreign handles report `invalid`
   */
  [[nodiscard]] anchor_status query(const anchor_handle& anchor) const { return slot_table_->query(anchor); }

  /**
   * @brief Pin one immutable version cut for a set of anchors.
   *
   * The returned snapshot is independent of the manager and table. Empty and
   * foreign anchors are ignored; each accepted anchor gets an entry even when
   * it has no current content. The pin does not add demand or owners.
   *
   * @param anchors Anchors to capture
   * @return Immutable snapshot
   * @throw std::bad_alloc When allocating the pinned map fails
   */
  [[nodiscard]] std::shared_ptr<const snapshot> pin(std::span<const anchor_handle> anchors) const;

  /**
   * @brief Drain slots whose last anchor owner was released.
   *
   * This is the maintenance point for pending_release. Bindless slots with no
   * remaining owner are retired; URI-bound slots keep their identity but
   * lose their current version. Snapshot and shared_handle references keep
   * concrete versions alive independently of this call.
   *
   * @throw std::bad_alloc Before mutating state when release bookkeeping
   *        cannot be allocated
   */
  void reap_pending() { slot_table_->reap_pending(); }

  /**
   * @brief Count current resource availability for an anchor batch.
   *
   * The returned snapshot covers every distinct non-empty anchor owned by this
   * manager, including bindless anchors. Empty and foreign anchors are ignored.
   * The call does not add owners, start a load, create a slot, or keep content
   * alive. Counts reflect the slot table at this call only; call `stats()`
   * again after publication or release. It does not inspect load requests.
   *
   * @param anchors Anchors to count
   * @return Statistics snapshot for the supported anchors
   */
  [[nodiscard]] anchor_statistics stats(std::span<const anchor_handle> anchors) const {
    return slot_table_->statistics(anchors);
  }

  /**
   * @brief Submit one explicit load request for @p target.
   *
   * This is the low-level URI-based load trigger. It does not create an anchor,
   * register demand, or create a slot. No slot records the request or its
   * outcome. A known committed terminal recipe is loaded (or skipped when its
   * current version is already published); unknown, intermediate, or invalid
   * targets complete the returned handle with an error. An empty batch completes
   * successfully; duplicate targets collapse.
   *
   * @param target URI to load
   * @return Non-owning observer of the submitted load request
   */
  [[nodiscard]] load_handle_type spawn_load(uri target);

  /**
   * @brief Submit one explicit batch load request for @p targets.
   *
   * All distinct valid targets share one load plan and one atomic failure
   * domain. Invalid URIs make the whole call complete with `invalid_argument`.
   * An empty batch returns an attached successful handle. Demand remains owned
   * by existing anchors; this call never creates anchors or slots, and no slot
   * records the request or its outcome.
   *
   * @param targets URIs to load; duplicates collapse
   * @return Non-owning observer of the submitted batch request
   */
  [[nodiscard]] load_handle_type spawn_load(std::span<const uri> targets);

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
   * @brief Revision of the committed recipe graph.
   *
   * The value starts at `initial_revision`. A successful update commit merges
   * its plan subgraph and advances this revision exactly once; load-only commits,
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
   * @brief Current demand count of the slot bound to @p target.
   *
   * This is the number of owning anchors of the URI slot in the new slot table.
   * It is a read-only diagnostic observer: the call does not register demand,
   * does not create a slot, and does not affect reaping.
   *
   * @param target URI to query
   * @return Demand count, or 0 when the slot does not exist
   */
  [[nodiscard]] std::size_t use_count(uri target) const { return slot_table_->uri_owner_count(target); }

private:
  /**
   * @brief Adopt an erased concrete version into a new bindless slot.
   *
   * @param owner Concrete shared version; must be non-null
   * @return Owning anchor for the new bindless slot
   * @throw std::invalid_argument When @p owner is null
   */
  [[nodiscard]] anchor_handle adopt_owner(std::shared_ptr<const shared_owner> owner) {
    return slot_table_->adopt(std::move(owner));
  }

  /**
   * @brief Publish an erased concrete version to a bindless slot.
   *
   * @param anchor Non-empty bindless anchor owned by this manager
   * @param owner New concrete version; must be non-null
   * @throw std::invalid_argument When the anchor/owner is not valid
   */
  void publish_owner(const anchor_handle& anchor, std::shared_ptr<const shared_owner> owner) {
    slot_table_->publish(anchor, std::move(owner));
  }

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
   * @brief Immutable producer registry.
   *
   * Declared before `state_` so graph definitions holding non-owning producer
   * pointers are destroyed before the registry they point into.
   */
  detail::producer_registry producers_;

  /**
   * @brief Slot/version table shared by URI-bound and bindless resources.
   *
   * Declared before `state_` so anchor handles may keep slot records alive
   * after manager destruction through their shared references, while the
   * table itself is destroyed with the manager.
   */
  std::shared_ptr<detail::slot_table> slot_table_;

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
