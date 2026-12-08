# resource repository rules

- `resource` depends on the C++ standard library, `Threads::Threads`, and
  `cyberverse::runtime::static_lib` for `runtime::execution::handle` (returned
  by `manager::acquire` and `asset_set::acquire`). resource does not reference
  `scope_handle` or `stdexec::task` directly. Do not depend on render-core,
  Diligent, platform, UI, or GLM.
- Public headers live under `src/cyberverse/resource/` and use
  `cyberverse/resource/<name>.hpp`; `src/cyberverse/resource.hpp` is the
  umbrella. Add new public headers and sources to `HEADER_FILES` /
  `SOURCE_FILES` in `src/CMakeLists.txt`.
- The URI layer is stable: `uri` is a pointer+uno handle into a private
  process-wide registry defined in `uri.cpp`; the registry has no public API
  and no freeze, and is sharded into per-shard read-write locks selected by the
  exact text hash. `detail::uri_parts` is defined only in `uri.cpp`; the header
  forward-declares it. Use `uno()` as the preferred data key; `hash()` is the
  uno, and uno values are unique but not necessarily contiguous or ordered by
  registration time (a process-wide atomic counter allocates them; a failed
  registration can leave a gap).
  `uri_registry_size()` returns the number of interned URIs by aggregating the
  shards, and `operator<<` for `uri` writes the exact text (nothing for an
  invalid handle). Do not expose registry lookup/erase/freeze APIs.
- `uri` is a 16-byte trivially copyable identity handle. **Prefer passing it
  by value** in function parameters and returning it by value; do not add
  `const uri&` parameters for URI arguments. The only allowed `const uri&`
  occurrences are the implicitly defined copy constructor/assignment
  (required by the language) and views or iterators that expose URI elements
  by reference.
- URI text is exact and case-sensitive. The kind segment must exactly match a
  lower-case canonical kind name; org and every path segment use only
  `[a-z0-9_-]`. There is no lower-casing, legacy aliasing, or other
  canonicalization. `make_uri(std::string_view)` returns
  `std::expected<uri, std::error_code>`; `must_make_uri` throws
  `std::system_error`; `make_uri(uri_literal<Text>)` registers a literal whose
  text, kind, org, and path were validated and split at compile time.
- `uri_literal<Text>` and `literals::operator""_uri` are the compile-time entry
  points. Invalid literals fail a static_assert. `uri_literal<"...">` and
  `"..."_uri` are the same type. The `literals` namespace must be brought into
  scope explicitly (`using namespace cyberverse::resource::literals;`).
- `kind` is the canonical resource-kind catalog. Enumerator values are
  append-only; never renumber or reuse a value. `kind_from_string` is constexpr
  in `kind.hpp` and matches exact lower-case names only; the legacy names
  `binding` and `buffer` are not accepted. `operator<<` writes the canonical
  kind name.
- `asset_data_impl_type<K>` / `asset_data_impl_type_t<K>` live in
  `asset_data.hpp` (not `kind.hpp`, which stays a pure kind catalog). The
  primary template intentionally has no `type`: a kind is castable only after
  the module owning its data type provides an explicit specialization inside
  `cyberverse::resource`. resource itself provides no specializations, and no
  specialization may rely on RTTI.
- `asset_data` is final, non-polymorphic, has no virtual functions, and cannot
  be inherited or copied/moved. It has no `data()` and no `void*` entry point:
  it stores the implementation value in private type-erased storage
  (`std::shared_ptr<void>`) and exposes it only through kind-checked
  `cast<K>()`. Its private fields are `kind_`, `create_by_`, `recipe_hash_`
  (a plain `int` placeholder until a dedicated recipe hash type lands), and
  `impl_`; it deliberately stores no publication generation. The only
  construction path is `make_asset_data<K>(create_kind, int recipe_hash,
  asset_data_impl_type_t<K>)`. Pass `recipe_hash == 0` exactly when
  `create_by == create_kind::manual`; the factory asserts that relation in
  debug builds and never invents a hash. Do not add a public constructor or any
  raw pointer accessor. `cast<K>()` must remain a kind comparison plus
  `static_cast`; the `cyberverse_resource_rtti_free_probe` OBJECT target
  compiles the public headers with RTTI disabled and guards this rule.
- `version.hpp` owns `revision_type`, `generation_type`, `no_revision` (0), and
  `initial_generation` (0); `no_generation` was removed together with
  `instance`. A manager generation is the epoch of its published asset-data
  table, not a field of `asset_data`: a future publication pass increments it
  under the write lock, while `compute_updates` detects a changed value by
  `std::shared_ptr<asset_data>` identity. A `recipe_graph` revision starts at 1
  and consumes the next graph-wide value on node allocation. `update(node)` and
  every successful dependency-edge insertion/removal consume one value for the
  directly changed node plus one for every transitive dependent, so a
  dependency change invalidates everything built from dependent recipes.
  Duplicate edges, self-edges, cycles, and missing-edge removal consume no
  revision.
- `recipe_graph` is an explicit DAG of unlabeled dependency edges between
  `recipe_node`s; edges to non-recipe assets are not supported. Rules:
  - Direction is `dependent -> dependency`: `add_dependency(dependent,
    dependency)` returns false for a duplicate edge, a self-edge, or an edge
    that would create a cycle; otherwise it updates both adjacency views,
    increments `edge_count()`, and bumps the dependent plus all transitive
    dependents. `remove_dependency` mirrors it and bumps on success.
  - `update(node)` bumps `node` and all transitive dependents, deduplicating
    diamond paths; the directly changed node receives the next graph revision
    first. `next_revision()` therefore advances by the number of affected
    nodes, not by one.
  - Nodes expose read-only `dependencies()` / `dependents()` views
    (`recipe_node::node_set` = `std::unordered_set<recipe_node*>`); iteration
    order is unspecified and views are invalidated by the next edge mutation.
    There is no label/port metadata, node deletion, or topological-order API.
  - Cycle detection and affected-set collection run before mutation, and the
    second adjacency insertion is rolled back on failure: a `bad_alloc` leaves
    the graph, revisions, and revision counter unchanged. Each mutation is
    O(V+E), nodes/graph are not thread-safe, and raw adjacency pointers stay
    valid because nodes are never moved or removed before graph destruction.
- `detail::asset_slot` (in `detail/asset_slot.hpp`, namespace
  `cyberverse::resource::detail`) is an internal type: the umbrella does not
  include it and public headers never include its header. It is created by
  `manager` with `std::make_shared` and held through
  `std::shared_ptr<detail::asset_slot>`; the manager map and every
  `asset_lease` share ownership. It is non-copyable/non-movable (atomic demand
  count); its `data_` (`std::shared_ptr<asset_data>`) is private and only the
  manager may read or write it under its lock. `asset_lease` never exposes
  these pointers: callers observe demand only through the lease API and
  `manager::use_count()`.
- Reaping policy: a lease destructor or `erase()` only performs lock-free atomic
  demand decrements. Releasing `detail::asset_slot::data_` and erasing the slot
  are reserved for the future manager update pass, under the write lock, when
  `use_count() == 0`. Reaping is not implemented in this stage, so releasing a
  lease leaves the slot in the map.
- resource is a compiled static library, never a header-only library. Decide
  where a member lives by its complexity, per member, not per class:
  - **Very simple members stay inline in the header**: defaulted special
    members, trivial constructors, and one-line accessors/observers, including
    a single locked map/atomic read (e.g. manager `get`/`contains`/
    `generation`/`asset_count`, and `asset_lease` `is_attached`/
    `size`/`contains`).
  - **Non-trivial operations live in the matching `.cpp`** (`manager.cpp`,
    `asset_lease.cpp`, `asset_set.cpp`, `recipe.cpp`): anything with lock
    hand-offs, allocation, dedupe, multi-step state, or an async operation
    entry point (the manager acquire/observation entry points, the lease
    copy/move/merge/erase bookkeeping, the asset-set acquire/update/pin
    bookkeeping, and the recipe edge/cycle/revision propagation). The
    intentional header exceptions are the constrained range `manager::get` and
    `manager::compute_updates` templates, which must be visible at the call
    site, and their use of the out-of-line `manager::latest_data_of()` seam so
    the public header can keep `detail::asset_slot` incomplete; keep the
    template bodies minimal (lock, one iteration, result fill).
  Keep `manager.cpp`, `asset_lease.cpp`, `asset_set.cpp`, and `recipe.cpp` in
  `SOURCE_FILES`. Do not blanket move a whole class into headers or into a
  `.cpp`; apply this rule per member and keep the Doxygen documentation in the
  header. The remaining data-model types are still header-inline in this stage.
- `manager` uses one `std::shared_mutex`: `get()`/`get(range)`/
  `compute_updates()`/`contains`/`asset_count`/`use_count` take the shared
  lock; `acquire` takes the shared lock on its hit path and the unique lock
  only to create a missing slot; the future publish/reaping pass will replace
  a slot's `data_` and increment the atomic `generation_` inside that lock.
  `slots_` is `std::unordered_map<uri, std::shared_ptr<detail::asset_slot>>`.
  - Single `get(uri)` returns the current `std::shared_ptr<asset_data>` (null
    when missing/unloaded).
  - Range `get(range, generation_type* out_generation = nullptr)` returns one
    value per unique URI and optionally writes the generation observed under
    the same lock. `multi_get_result` was removed; no replacement wrapper type.
  - `compute_updates(range)` takes an iterable convertible to
    `std::pair<uri, std::shared_ptr<asset_data>>` (null when no data is held),
    compares each held pointer with the current published pointer by identity,
    and returns `manager::updates_diff` (`generation` + one `updated` map of
    changed entries). Unchanged URIs are omitted, the input is traversed once
    and never copied, and a null mapped value means the URI is currently
    unloaded. `asset_set` passes its tracked map directly. Only the out-of-line
    `latest_data_of()` seam reads `detail::asset_slot`.
  - Do not expose the private `recipe_graph` (`recipes()` was deliberately
    removed); recipe registration and the publication path are next-stage work.
- Acquire is deliberately **synchronous in its demand registration**; do not
  add `async_acquire` or `start_acquire` back. It is a pure in-memory operation
  (hash lookup, atomic demand count, occasional map insertion, one lease-map
  node per distinct URI), an asynchronous wrapper around the registration
  would make the instant demand becomes effective nondeterministic relative to
  update/reap passes, and the manager lock still serializes it. Details:
  - `acquire(uri) -> std::tuple<asset_lease, runtime::execution::handle>`:
    shared lock + find on the hit path; the miss path upgrades to the unique
    lock, inserts the asset, and returns a one-URI lease. The call also starts
    the background load; the load task is not implemented in this stage, so the
    returned handle is unattached.
  - `acquire(std::span<const uri>) -> std::tuple<asset_lease,
    runtime::execution::handle>`: keeps the shared lock while every target
    exists; the first miss releases it and continues under the unique lock for
    the remaining targets. It returns one lease keyed by URI, so duplicate URIs
    collapse into one demand reference; there is no order guarantee. Demand
    references taken before the lock hand-off keep the slots out of the
    reaping pass. If a future profile shows a very large bulk acquire stalling
    a frame, add a chunked synchronous API, not an async one.
  - The old `async_load`/`async_update`/`start_load`/`spawn_load` entry points
    were removed; do not reintroduce them. Acquire owns the load observer.
- `asset_lease` is the public multi-URI demand set:
  - It holds one private
    `std::unordered_map<uri, std::shared_ptr<detail::asset_slot>> slots_` and
    exposes
    `is_attached()`, `size()`, `contains(uri)`, `erase(uri)`,
    `erase(std::span<const uri>)`, `merge(const asset_lease&)`, and
    `merge(asset_lease&&)`. No method is synchronized; the demand counters are
    atomic.
  - It holds at most one demand reference per URI. Copying adds one reference
    per URI; moving transfers them without changing counts. A copying merge is
    an idempotent union: URI collisions keep the destination entry and leave the
    source unchanged. A moving merge consumes the source completely: missing
    URIs transfer, duplicate URIs release the source's reference and are
    removed, so a moved-from lease ends up empty.
  - Copy and merge allocate and may throw `std::bad_alloc`; copy construction
    rolls back the counts it already added, and merge gives the basic guarantee.
    Erase, release, moves, and destruction do not allocate.
  - `erase()` and destruction only decrement demand; they never release the
    published data or remove the slot from the manager.
  - A lease may outlive the manager because it shares slot ownership; merge
    assumes leases from the same manager.
- `asset_set` tracks acquired URIs and publishes snapshots:
  - It holds `manager*`, a private `asset_lease` demand set, a
    `std::unordered_map<uri, std::shared_ptr<asset_data>> data_` map, and the
    last update generation; it is move-only and **not internally
    synchronized**. It does not store a snapshot.
  - `acquire(uri)` / `acquire(std::span<const uri>)` call `manager::acquire`,
    merge the returned lease into the private demand set, `try_emplace` every
    requested URI with a null value (an existing entry is never reset), and
    return the manager's load handle.
  - `update()` passes `data_` directly to `manager::compute_updates`, applies
    each changed entry with `insert_or_assign` (null clears the value but keeps
    the URI), records the observed generation, and returns `update_result`.
  - `update_result` fields are `updated` (at least one entry changed, including
    a clear to null), `generation`, `acquired_count`, `loaded_count`,
    `updated_count`, and `missing_count`; `loaded_count + missing_count ==
    acquired_count`.
  - `get(uri)` reads the tracked map (null when not acquired/unloaded).
    `pin()` copies the map into a **new** immutable `asset_set::snapshot` on
    every call and records the last update generation; it is not noexcept.
  - The manager must outlive the set; a pinned `asset_set::snapshot` is
    immutable, copyable, and safe for concurrent reads. Its public map alias is
    `asset_set::snapshot::data_map`; `asset_set::snapshot::get(uri)` returns
    `std::shared_ptr<asset_data>`.
- Stage boundary: `manager::acquire` (tuple), `manager::get` (single and range
  with optional generation), `manager::compute_updates`, `manager::use_count`,
  the multi-URI `asset_lease` bookkeeping, the `asset_set`
  acquire/update/get/pin bookkeeping, and the recipe DAG topology (edge
  insertion/removal, cycle rejection, transitive revision invalidation) are
  implemented. The background load task (and therefore the returned handle),
  asset-data publication, generation stamps, reaping, recipe payload/evaluation,
  and manager recipe registration remain intentionally unimplemented. The
  manager does not publish asset data yet, so an `asset_set` update sees only
  null values. Do not add loader, producer, manager-level demand-release, or
  recipe-registration APIs as part of this stage.
- URI registration errors use `errc` / `error_category()`; keep the enumerator
  values stable. Do not add load/update error enumerators; failures are reported
  through the execution handle or `update_result`.
- Tests and benchmarks must be built and run under `/tmp`, never inside the
  repository.
  `test/resource_model_test.cpp` covers the data model contract, including
  manager acquire tuples (single/bulk duplicate collapse), range get with and
  without the generation out-parameter, `manager::compute_updates` including a
  caller map passed directly (pointer-identity diff), `manager::use_count`,
  multi-URI lease
  copy/move/merge/erase (including duplicate-URI copy and move merges), the
  asset_set acquire/update/pin behavior, and the recipe DAG
  (duplicate/self/cycle rejection, diamond revision dedup, edge removal); the
  RTTI-free probe is a compile-only OBJECT target, so it has no test executable
  and needs no `main`. Runtime is resolved by `cmake/engine_dep_runtime.cmake`; set `CYBERVERSE_STDEXEC_DIR`
  (and, when needed, `FETCHCONTENT_SOURCE_DIR_RAPIDS-CMAKE`) to reuse an
  existing stdexec checkout in offline builds.
- `benchmark/uri_benchmark.cpp` is the URI identity benchmark suite
  (`cyberverse_resource_benchmarks`, Google Benchmark). It measures
  single-threaded reads (accessors, `to_string`, already-interned `make_uri`,
  uri-keyed `unordered_map`), single-threaded new-text registration, and
  multithreaded (`ThreadRange(1, 8)`) read, registration, and mixed read/write
  sweeps. New-text registration is one-way (the registry has no erase API), so
  the write benchmarks pin `->Iterations(2048)` against a pre-generated,
  per-thread text pool instead of auto-scaling; every timed iteration must miss
  the registry, or it silently becomes a read. Build and run benchmarks under
  `/tmp` in a Release configuration, like tests.
- The design review and next-stage decisions live in
  `docs/resource_model.md`; the URI architecture and TODO list live in
  `docs/uri.md`; keep both in sync when the API changes.
