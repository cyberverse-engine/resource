# resource repository rules

- `resource` depends on the C++ standard library, `Threads::Threads`, and
  `cyberverse::runtime::static_lib` for typed
  `runtime::execution::handle<R, E>` values (returned by `manager::acquire`,
  `asset_set::acquire`, and `manager::spawn_upsert_recipe`), and directly uses
  `stdexec::task` in the public producer interface. resource does not reference
  `scope_handle`. Do not depend on render-core,
  Diligent, platform, UI, or GLM.

- The core `cyberverse::resource::static_lib` remains Boost-free. Optional
  description-format targets add Boost only for consumers that opt in:
  `CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER` (default `ON`) builds the
  header-only `cyberverse::resource::format_decoder` target from
  Boost.Describe headers; `CYBERVERSE_RESOURCE_WITH_JSON` (default `ON`)
  builds `cyberverse::resource::format_json` and
  `cyberverse::resource::recipe_json` from Boost.JSON. A consumer that includes
  `desc/format_decoder.hpp` must link `format_decoder` and every enabled
  format target. `find_package(Boost CONFIG COMPONENTS json)` resolves the
  Boost headers and `Boost::json`; a core-only consumer can set both options
  off.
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
  `cast<K>()`. Its private fields are `kind_`, `create_by_`, and `impl_`; it
  deliberately stores no revision or publication generation. The only
  construction path is `make_asset_data<K>(create_kind, asset_data_impl_type_t<K>)`.
  Do not add a public constructor or any raw pointer accessor. `cast<K>()` must
  remain a kind comparison plus `static_cast`; the
  `cyberverse_resource_rtti_free_probe` OBJECT target compiles the public
  headers with RTTI disabled and guards this rule.
- `version.hpp` owns `generation_type`/`initial_generation` (0) and
  `revision_type`/`initial_revision` (0). A manager generation is the epoch of
  its published asset-data table, not a field of `asset_data`: a successful
  commit increments it under the write lock, while `compute_updates` detects a
  changed value by `std::shared_ptr<asset_data>` identity. A recipe revision is
  graph-local: a `detail::recipe_node` carries the revision at which it was last
  written, and a `detail::recipe_graph` owns the current revision. Revisions of
  nodes from different graphs are not comparable; they are not content
  identities and are never persisted.
- `detail::recipe_graph` (in `detail/recipe_graph.hpp`) is the internal
  URI-keyed node graph used for both the committed manager graph and owned
  candidate snapshots. It owns stable-address `detail::recipe_node` objects and
  maintains symmetric named adjacency. A candidate snapshot such as the one in
  `detail::load_plan` is just a `const recipe_graph` owned through
  `std::unique_ptr`; there is no separate subgraph type or base class.
  - Implemented: `add_node(uri)`, `add_node(uri, definition)`, `contains(uri)`,
    `find(uri)` (const and non-const),
    `add_dependency(dependent, name, dependency)`,
    `remove_dependency(dependent, name)` and the URI convenience overload,
    `size()`, `edge_count()`, `for_each_node`,
    `build_sub_graph(span<const uri>)`, and
    `merge_sub_graph(const recipe_graph&)`. The definition-aware overload
    attaches or replaces the node's immutable definition payload without
    touching its edges. `add_dependency` requires both nodes to exist and a
    non-empty unique name; it rejects missing nodes, duplicate names, duplicate
    edges to the same node, self-edges, and cycles. Edges are symmetric; a
    `bad_alloc` during the second adjacency insertion rolls the first one back.
    `build_sub_graph` returns the dependency closure of the existing roots as
    a new owned graph through `std::unique_ptr<recipe_graph>` (missing roots
    are ignored); the graph itself is never moved.
    `merge_sub_graph` overwrites same-URI nodes (preserving target dependents,
    dropping the old node's outgoing dependencies, and installing the incoming
    dependencies), auto-creates missing dependency nodes, and rejects the whole
    merge with `false` and no change if it would create a cycle. Merging a graph
    into itself is a no-op that returns true. It stamps every source node and
    every node created by the merge with `revision() + 1`; source revisions are
    ignored. The graph revision is advanced by `advance_revision()` after a
    successful update commit. It prevalidates the complete post-merge adjacency
    before mutating, but its apply phase only gives the basic guarantee (see the
    commit transaction TODO). `build_sub_graph()` creates a fresh graph starting
    at `initial_revision`; revisions are not copied across graph objects.
  - Declared only in this stage (no definitions; do not call):
    `erase_node(uri)` and `erase_node(span<const uri>)` cascade to all
    transitive dependents and remove every touching edge (missing URIs are
    ignored).
  - Nodes expose a read-only `dependencies()` name→node map,
    `dependency(name)`, `dependents()`, and a graph-local `revision()`. Iteration
    order is unspecified and views are invalidated by the next edge mutation or
    node erasure. The name is the producer input port; the dependency URI remains
    the graph identity. There is no internal synchronization.
- `detail::recipe_node` (in `detail/recipe_node.hpp`) is owned by the graph; it
  exposes its URI, the two adjacency views, and an optional immutable
  `std::shared_ptr<const detail::recipe_definition>` through `definition()`.
  Nodes are non-copyable/non-movable.
- `desc::recipe` (in `desc/recipe.hpp`) is the only public recipe description
  type; `producer_base` is the public producer interface. `desc::recipe` carries
  `uri`, `desc::recipe_role`, an optional name-keyed
  `std::optional<std::unordered_map<std::string, desc::recipe_dependency>>`
  (the dependency value stores only its URI), and `desc::producer`. The output
  kind is derived from `uri` during definition conversion. `desc::producer`
  carries `id`, required `version`, and optional `desc::producer_params`.
  `desc::producer_params` has three states (`empty`, `decoded`, `source`):
  decoded is a producer-owned immutable `shared_ptr<const void>` value, while
  source is an unparsed, self-contained text fragment plus a
  `desc::recipe_format` tag. Source format/text are private; only `state()` is
  public, adapters create source values with `from_source(format, text)`, and
  typed decoding goes through `desc::params_decoder<T>` in
  `desc/format_decoder.hpp`. Source values are bound through the resolved
  producer's `load_params()` during definition conversion, so wire adapters
  never resolve producers. The descriptor performs no parsing, validation, or
  normalization, and it is copyable. `from_source("")` is the empty state.
  `recipe_role`, `recipe_dependency`, `producer`, `producer_params`, and
  `recipe` are namespace-level types in `cyberverse::resource::desc`; they are
  no longer nested in a descriptor.
- `detail::recipe_definition` (in `detail/recipe_definition.hpp`) is the
  immutable internal content of one recipe: `uri`, explicit output `kind`,
  `role`, named dependencies sorted by exact URI text, a non-owning resolved
  `producer_base*`, and the nested producer descriptor. `producer()` returns
  the implementation pointer; `producer_desc()` returns id/version/params. The
  producer owner must outlive every definition, graph, and load plan holding
  it. Dependency names are non-empty and unique; dependency URIs are unique;
  duplicates are rejected instead of silently deduplicated. It stores no
  source, priority, or fingerprint. It is copyable and shared through
  `std::shared_ptr<const recipe_definition>`; `manager::spawn_upsert_recipe`
  owns the `desc::recipe` -> definition conversion before submitting the request.
- `detail::load_plan` (in `detail/load_plan.hpp`) is the immutable, move-only
  execution snapshot for one loading operation:
  - it owns `std::unique_ptr<const detail::recipe_graph>`;
  - `dirty_nodes()` is the recompute set, `load_nodes()` is the full produced
    set, `materialized_inputs()` pins read-only dependency
    `std::shared_ptr<asset_data>` values, and `load_order()` is dependency-first;
  - **every subgraph node must carry a complete definition**, because an update
    commit applies the whole subgraph and both operations need the definitions
    to execute; the constructor validates definition URI,
    output kind, producer id, named dependency/adjacency match, input coverage,
    and order, and throws `std::invalid_argument` on inconsistency;
  - the whole plan is one atomic failure domain; the graph-to-plan builder,
    wavefront runtime execution (`detail/load_executor`), and success-gated
    commit are implemented.
- Load API (`load_coordinator` is manager-owned; queueing, plan validation,
  claims-based admission, wavefront producer execution, success-gated graph
  commit, cancellation, and progress are implemented for update and acquire
  requests):
  - `load_request` (`detail/load_request.hpp`): lightweight intent with
    `load_request_kind` (`update`/`reload`/`acquire`), update `definitions`,
    acquire/reload `targets`, and `submission_sequence`. It must not hold a
    subgraph, plan, claims, or pinned asset data; claims are derived when the
    coordinator considers activation. `reload` is still rejected with
    `operation_not_supported`.
  - `load_claims` (`detail/load_claims.hpp`/`.cpp`): `reads`/`writes` sets and
    implemented `conflicts_with`; `writes` conservatively covers the whole plan
    subgraph because an update commit applies it directly. `pump()` derives claims for
    every candidate plan and defers a request that conflicts with any active
    job; multiple non-conflicting jobs may run at once.
  - `load_job`/`load_result` (`detail/load_job.hpp`): the coordinator's active
    registry record, keyed by submission sequence. It holds the request, the
    shared immutable plan snapshot, derived claims, the terminal
    `load_result`, the completion state shared with the caller's typed handle,
    and a `load_job_state`. `on_job_finished()` stores the result on the job and
    advances `running` -> `committing` -> `completed`/`failed`/`cancelled`
    before releasing it, so commit reads the job instead of a separate
    plan/result pair. The job stores no handle; the returned handle belongs to
    the caller. The queue stores a `pending_load` (the `load_request` plus the
    caller's completion state), not a `load_job`.
  - `load_coordinator` (`detail/load_coordinator.hpp`/`.cpp`): manager-owned
    queue/validation/commit coordinator. `spawn_load(load_request)` creates a
    typed `handle<std::expected<void, std::error_code>>`, assigns a sequence,
    queues the request, and calls `pump()`. `pump()` derives the plan under the
    state shared lock (update: duplicate targets/missing dependencies/cycles;
    acquire: missing targets and their forward closure), derives claims, and
    admits every non-conflicting request; a request whose update dependency or
    acquire target may still be supplied by an active/pending update is
    deferred. Each admitted
    job is submitted through the coordinator's `runtime::execution::task_scope`
    while the coordinator mutex is held, so admission and scope closure cannot
    interleave; the submission starts on the pool and the scope joins it;
    the job body starts asynchronously on `default_scheduler()`. The coordinator
    owns one lazily created `runtime::execution::task_scope` for all of its jobs
    (created by `default_scheduler().make_scope()` on the first admitted job, so
    a manager may be constructed before the scheduler is initialized;
    `make_scope()` returns `std::nullopt` in that state and may throw
    `std::system_error` while constructing the scope, so `spawn_job_locked()`
    maps the empty result to `not_initialized` and catches the exception to
    keep the coordinator's error-code contract); the scope
    keeps the pool handle and is drained by `scheduler::close()` as well. The job runs
    `detail::async_evaluate_plan`, then `on_job_finished()` commits the
    validated operation under the state unique lock on success or leaves the
    graph unchanged on failure. An update merges its plan subgraph; an acquire
    publishes its produced values without merging the already-committed graph
    back into itself. `on_job_finished()` is `noexcept`; allocation failures
    during commit and stopped job completions are reported through the handle
    instead of unwinding. Cancellation uses the observer state's stop token: it
    is forwarded to the execution waves, so `handle::cancel()` stops in-flight
    producers and prevents later waves from starting. `pump()` also checks
    `completion->stop_requested()` for each candidate request after its plan
    builds and before admission/spawn: a request cancelled while deferred is
    completed with `operation_canceled` without entering `active_`, dispatching
    a job, or calling a producer. Planning still runs first, so an invalid plan
    keeps reporting its own error, and the check is advisory because
    cancellation can still arrive after admission. Cancelling a deferred
    request does not wake `pump()`; it is observed on the next pump triggered by
    a new submission or another job's completion. The destructor requests
    stop for every active job, closes the scope, and joins every in-flight job
    (blocking). `scheduler::close()` now also cancels and joins every child scope
    before releasing the pool, so a manager that outlives the scheduler is safe;
    destroying the manager concurrently with `close()` is still not allowed.
    Coordinator mutex is outer, manager state mutex inner; job spawning holds the
    coordinator mutex, and completion callbacks re-enter it only after it is
    released.
  - `load_executor` (`detail/load_executor.hpp`/`.cpp`) is the wavefront
    executor. `build_execution_layout(plan)` assigns every load node the depth
    `1 + max(dependency depth)` and groups nodes into waves; dependencies
    outside the load set must be materialized inputs. `async_evaluate_plan`
    evaluates one wave at a time with
    `execution::async_when_all(std::vector<task<void>>)`, so only nodes inside a
    wave run concurrently and every later wave reads complete result slots.
    Values live in an array indexed by `load_order()`, never in a concurrently
    mutated map. The task is one atomic failure domain: the first producer
    failure stops the wave, waits for its siblings, and returns that error
    without starting later waves; cancellation before a wave returns
    `operation_canceled`. It never commits, publishes, or advances a generation. Progress is reported
    per completed wave through an optional callback.
  - `producer_base` (public `producer_base.hpp`, namespace
    `cyberverse::resource`): URI-agnostic producer interface with nested
    `input_declaration_type = tuple<string, kind>`,
    `input_data_type = tuple<string, shared_ptr<asset_data>>`, and
    `task_type = stdexec::task<shared_ptr<asset_data>>`. `validate()` checks
    version/params/input declarations; `execute()` returns the task; and
    `load_params(version, const params_type&)` decodes a source parameter value
    and returns `std::expected<std::shared_ptr<const void>, std::error_code>`
    (success/null means no parameters). It is only called for `source` values;
    empty/decoded values pass through the registry. Typed decoding goes through
    `params_decoder<T>`; producers do not include or name Boost.JSON/YAML types.
    Producers are const/thread-safe after construction and do not receive URIs
    or a scheduler.
  - `producer_registry` (`detail/producer_registry.hpp`): implemented immutable
    `producer_map_type` id→`unique_ptr<producer_base>` lookup, with
    `producer_params_type` alias, a `load_params()` forwarding hook, and
    `bind_params()` which decodes a source declaration through an
    already-resolved producer (no second lookup, producer `error_code` passed
    through, exceptions converted to `invalid_argument`). `find()` returns a
    non-const `producer_base*` so the import layer can store it in
    `recipe_definition`. Producers are loaded once at startup: the registry is
    constructed with the complete map and never mutates, and there is
    intentionally **no** runtime registration, replacement, or removal API.
  - `desc/format_decoder.hpp` (optional public header, not in the umbrella):
    `desc::params_decoder<T>{}.decode(params, value)` dispatches on the private
    source format and calls `params_decoder<T>::decode_value(reader, value)`.
    The primary template maps public `BOOST_DESCRIBE_STRUCT`/`CLASS` members
    and rejects unknown fields; library specializations cover bool, signed and
    unsigned integers, float/double, `std::string`, `std::vector<T>`,
    `std::map<std::string,T>`, `std::optional<T>`, and described enums.
    Producers may fully specialize `params_decoder<T>` to supply a custom
    strategy. Missing fields keep the `T{}` default; numeric range, enum name,
    type, and unknown-field failures return `desc::format_errc`. Unsupported
    globally-disabled formats return `unsupported_format`. The generic
    traversal needs Boost.Describe; JSON uses `desc/format/json/json_reader.hpp`.
  - `desc/format/recipe_import.hpp/.cpp`: format-neutral `desc::recipe_errc`,
    `desc::recipe_diagnostic` (code/source/path/message), and
    `desc::recipe_import_result = expected<vector<desc::recipe>, vector<recipe_diagnostic>>`.
    `desc/format/json/recipe_json.hpp/.cpp` exposes
    `desc::parse_recipe_json(string/istream)` and
    `desc::parse_recipe_json_file(path)`.
    The JSON adapter reuses Boost.JSON described-class decoding: `schema`,
    `recipes`, each recipe's `uri`/`role`/`producer`, each producer's
    `id`/`version`, and each dependency `uri` are required; recipe
    `dependencies` and producer `params` decode to `nullopt` when absent. URI
    validity, empty dependency names, duplicate dependency URIs,
    self-dependencies, duplicate recipe URIs, producer lookup, and parameter
    decoding belong to the manager's `desc::recipe` ->
    `detail::recipe_definition` conversion and are not importer diagnostics.
    Limits: 16 MiB, 4096 recipes, JSON depth 64. Unknown fields are ignored;
    Boost.JSON collapses duplicate object keys to the last value, and
    duplicate-key rejection remains a TODO.
- `detail::asset_slot_set` (in `detail/asset_slot_set.hpp`) owns the slot map
  and atomic asset-data generation. It has no mutex: the owning
  `manager::state::mutex` serializes access except `generation()`.
  `find_or_create`/`publish`/`advance_generation` require the unique lock; the
  other reads require a lock. `publish` replaces one slot's data (creating the
  slot when missing, null unloads) and `advance_generation` bumps the published
  table epoch once per commit batch. It is friend of `asset_slot`; `manager` no
  longer reads slot internals directly.
- `manager::state` is a private nested type: `recipe_graph graph`,
  `asset_slot_set slots`, and one `mutable std::shared_mutex mutex` protecting
  both. manager separately owns a `detail::producer_registry producers_`
  declared before `state_`, so producer implementations outlive definitions in
  the graph, and a `std::unique_ptr<detail::load_coordinator> coordinator_`
  declared after `state_`. The coordinator receives only `manager::state&`;
  producer resolution and source-parameter binding happen in
  `manager::make_recipe_definition()` before a request reaches the
  coordinator. manager.hpp includes
  `detail/asset_slot_set.hpp`, `detail/recipe_graph.hpp`, and
  `detail/producer_registry.hpp` because those members are held by value; the
  coordinator is held through a unique pointer to break the header cycle.
- `manager` has `producer_map_type`; the constructor moves a producer map into
  the registry and creates the coordinator. `spawn_upsert_recipe()` accepts
  `std::span<const desc::recipe>`, converts descriptions into definitions, stops
  at the first prebuild error, and submits a `load_request` to
  `coordinator_->spawn_load()`. It does not perform graph dependency/cycle
  checks. It returns
  `runtime::execution::handle<std::expected<void, std::error_code>>`;
  prebuild errors are written as `unexpected(error_code)`. Source producer
  parameters are decoded through the resolved producer; the producer's
  `error_code` is forwarded unchanged, while a throwing `load_params()` becomes
  `invalid_argument`. Definition construction and producer `validate()`
  exceptions propagate from `make_recipe_definition` instead of being
  converted.
- `detail::asset_slot` (in `detail/asset_slot.hpp`, namespace
  `cyberverse::resource::detail`) is an internal type: the umbrella does not
  include it. It is created by `asset_slot_set` with `std::make_shared` and
  held through `std::shared_ptr<detail::asset_slot>`; the slot set and every
  `asset_lease` share ownership. It is non-copyable/non-movable (atomic demand
  count); its `data_` is private and only `asset_slot_set` may read or write it
  while the manager state lock is held. `asset_lease` never exposes these
  pointers; callers observe demand through the lease API and
  `manager::asset_use_count()`.
- Reaping policy: a lease destructor or `erase()` only performs lock-free atomic
  demand decrements. Releasing `detail::asset_slot::data_` and erasing the slot
  are reserved for the future manager update pass, under the write lock, when
  `use_count() == 0`. Reaping is not implemented in this stage, so releasing a
  lease leaves the slot in the map.
- resource is a compiled static library, never a header-only library. Decide
  where a member lives by its complexity, per member, not per class:
  - **Very simple members stay inline in the header**: defaulted special
    members, trivial constructors, and one-line accessors/observers, including
    a single locked map/atomic read (e.g. manager `get`/`asset_contains`/
    `asset_generation`/`recipe_revision`/`asset_count`, and `asset_lease`
    `is_attached`/`size`/`contains`).
  - **Non-trivial operations live in the matching `.cpp`** (`manager.cpp`,
    `detail/asset_slot_set.cpp`, `asset_lease.cpp`, `asset_set.cpp`,
    `detail/load_claims.cpp`, `detail/load_coordinator.cpp`,
    `detail/load_executor.cpp`, `detail/producer_registry.cpp`,
    `detail/recipe_definition.cpp`, `detail/load_plan.cpp`,
    `detail/recipe_graph.cpp`, `desc/recipe.cpp`): anything with lock
    hand-offs, allocation, dedupe, multi-step state, or an async operation
    entry point (the manager acquire/observation entry points, slot creation,
    lease copy/move/merge/erase bookkeeping, the asset-set acquire/update/pin
    bookkeeping, graph node/edge maintenance, recipe definition normalization,
    source parameter staging, and load-plan validation). The intentional
    header exceptions are the constrained range `manager::get` and
    `manager::compute_updates` templates, which must be visible at the call
    site; keep their bodies minimal (one lock, one iteration, result fill).
  Keep `manager.cpp`, `detail/asset_slot_set.cpp`, `asset_lease.cpp`,
  `asset_set.cpp`, `detail/load_claims.cpp`, `detail/load_coordinator.cpp`,
  `detail/load_executor.cpp`, `detail/producer_registry.cpp`,
  `detail/recipe_definition.cpp`, `detail/load_plan.cpp`,
  `detail/recipe_graph.cpp`, and `desc/recipe.cpp` in `SOURCE_FILES`.
  Do not blanket move a whole class into headers or into a `.cpp`; apply
  this rule per member and keep the Doxygen documentation in the header.
- `manager` privately holds one nested `state`, whose `mutex`
  protects the recipe graph, the `asset_slot_set`, and the published slot data.
  `get()`/`get(range)`/`compute_updates()`/`asset_contains`/`asset_count`/
  `asset_use_count`/`recipe_revision` take the shared lock; `acquire` takes the
  shared lock on its hit path and the unique lock only to create a missing slot.
  The commit path (and the future reaping pass) replaces slot data, advances the
  slot-set generation, and advances the recipe-graph revision inside that unique
  lock. `asset_generation` reads the slot-set atomic generation without the state
  lock. Public manager method names are `asset_contains`, `asset_generation`,
  `recipe_revision`, and `asset_use_count`; the old unprefixed names are gone.
  `asset_count` is unchanged. `recipe_revision` is graph-local and advances only
  after a successful update merge; acquire commits do not change it.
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
    unloaded. `asset_set` passes its tracked map directly.
  - Do not expose the private manager state or recipe graph; additional recipe
    query/edit APIs remain next-stage work. Commit-time publication goes
    through `load_coordinator::commit_plan`.
- Acquire is deliberately **synchronous in its demand registration**; do not
  add `async_acquire` or `start_acquire` back. Demand registration itself stays
  an in-memory operation (hash lookup, atomic demand count, occasional map
  insertion, one lease-map node per distinct URI); when a target has no
  published data, acquire additionally submits one acquire request and returns
  an attached typed handle. The state lock is released before submission because
  coordinator admission derives the plan under that lock on the caller thread.
  Details:
  - `acquire(uri) -> std::tuple<asset_lease, manager::load_handle_type>`:
    shared lock + find on the hit path; the miss path upgrades to the unique
    lock, inserts the asset, and takes the demand reference. An already-published
    target returns an attached success handle without submitting work; a missing
    target is submitted as a one-target acquire request.
  - `acquire(std::span<const uri>) -> std::tuple<asset_lease,
    manager::load_handle_type>`: keeps the shared lock while every target
    exists; the first miss releases it and continues under the unique lock for
    the remaining targets. It returns one lease keyed by URI, so duplicate URIs
    collapse into one demand reference; there is no order guarantee. Every
    target without published data is submitted together as one acquire request
    (single atomic failure domain); if none needs loading the handle is already
    successful, and an empty input returns an unattached handle. Demand
    references taken before the lock hand-off keep the slots out of the
    reaping pass. If a future profile shows a very large bulk acquire stalling
    a frame, add a chunked synchronous API, not an async one.
  - `manager::load_handle_type` is
    `handle<std::expected<void, std::error_code>>`. Plan/producer errors and
    cancellation are reported through the expected value (unknown target is
    `no_such_file_or_directory`; an uninitialized scheduler reports its error
    code).
  - The old manager-level eager `async_load`/`async_update`/`start_load`/
    `spawn_load` families were removed; do not reintroduce them. Acquire owns
    its own load observer. `detail::load_coordinator::spawn_load` is the
    internal update/acquire entry point.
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
    return the manager's typed load handle (`asset_set::load_handle_type`).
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
  with optional generation), `manager::compute_updates`, `manager::asset_contains`,
  `manager::asset_generation`, `manager::recipe_revision`, `manager::asset_use_count`, `manager::asset_count`,
  the multi-URI `asset_lease` bookkeeping, the `asset_set`
  acquire/update/get/pin bookkeeping, the detail recipe graph node/edge
  API, `desc::recipe`, `detail::recipe_definition`, the validated
  `detail::load_plan` data type, `manager::spawn_upsert_recipe`, coordinator
  queue/graph-validation/claims-admission/wavefront-execution/commit/cancel/
  progress, `detail::load_executor`, `load_claims::conflicts_with`, and
  `detail::producer_registry` are implemented. `manager::state`,
  `detail::asset_slot_set`, the manager-owned producer registry, and the
  coordinator are wired into manager. Producer execution, update/acquire plan
  building (`detail/load_plan_build`: `build_load_plan`/`build_acquire_plan`),
  claim admission, commit-time publication, and revision/generation advancement
  are implemented, including `asset_slot_set::publish`/`advance_generation`.
  Update commits merge the plan subgraph and advance the graph revision; acquire
  commits only publish values and do not change the revision.
  `build_sub_graph` and `merge_sub_graph` are implemented on the graph;
  only `erase_node` remains declaration-only. Reload requests are still
  rejected with `operation_not_supported`; reaping, recipe
  source/priority and stage, recipe payload/evaluation, and additional
  manager recipe query/edit APIs remain unimplemented. The current load plan is
  a single all-or-none failure domain; do not add partial-success or
  multi-closure APIs before the TODO design is resolved.

- Load execution concurrency is wavefront, not a general dynamic graph: waves
  are derived from the immutable plan's dependency depth, and a wave barrier
  separates consecutive waves. Do not add per-node dynamic `when_all`, bounded
  concurrency, incremental topology changes, or graph-as-sender composition
  without a new design; the executor deliberately keeps one atomic failure
  domain, waits for in-flight siblings, and never commits a partial plan.
  A strategy abstraction (sequential/wavefront/dag) is tracked in
  `docs/load-todo.md` L28; update this rule and `docs/load-design.md` before
  implementing it.
- URI registration errors use `errc` / `error_category()`; keep the enumerator
  values stable. Do not add load/update error enumerators; failures are reported
  through the execution handle or `update_result`.
- Tests and benchmarks must be built and run under `/tmp`, never inside the
  repository.
  `test/resource_model_test.cpp` covers the data model contract, including
  manager acquire tuples (single/bulk duplicate collapse), range get with and
  without the generation out-parameter, `manager::compute_updates` including a
  caller map passed directly (pointer-identity diff),
  `manager::asset_use_count`, multi-URI lease
  copy/move/merge/erase (including duplicate-URI copy and move merges), the
  asset_set acquire/update/pin behavior, graph-local revision stamping/advance
  and detached-subgraph reset, the `detail::recipe_graph` API (node dedupe,
  named edges, duplicate name/URI/self/cycle rejection, symmetric adjacency,
  name/URI removal, dependency-closure extraction, and self/candidate merging),
  the `desc::recipe` field/default/aggregate contract,
  `detail::recipe_definition` kind/named-dependency normalization, node definition attachment, valid/invalid
  `detail::load_plan` construction, the manager/asset_slot_set API shape,
  async spawn prebuild/graph-validation handles, async task completion/commit,
  valid dependent requests, claims conflict combinations, producer registry
  lookup/binding/decoding (including producer-returned error codes and the
  exception fallback), `desc::recipe` source/decoded params, and compile-time
  signatures for the
  coordinator/claims/request/job/producer API and erase/build/merge APIs;
  the RTTI-free probe is a compile-only OBJECT target, so it has no test
  executable and needs no `main`.
  `test/load_executor_test.cpp` covers the wavefront layout (chain, diamond,
  materialized inputs, empty plan), ordered results, real overlap of
  independent nodes, first-error sibling cancellation and skipped later waves,
  entry/running cancellation, null results, and a null plan. It also covers
  `build_acquire_plan` (missing closure, published dependency materialization,
  stale dependency subtree reload, published-target skip, no reverse-dependent
  expansion, unknown target, duplicate targets). `format_decoder_test.cpp`
  covers the Boost.Describe aggregate/scalar/container/optional/enum mappings,
  missing-field defaults, unknown-field/type/range errors, a custom
  `params_decoder<T>` specialization, source-state dispatch, and the
  JSON-disabled `unsupported_format` path using an in-memory reader.
  `recipe_json_test.cpp` covers valid string/stream/file imports, required and
  optional fields, structural decode/encode, unknown-field/duplicate-key
  behavior, type/schema errors, and file I/O errors; semantic URI/dependency
  validation is covered by the manager/model tests.
  `resource_flow_test.cpp` is the public-surface integration test: a real JSON
  configuration parsed by `recipe_json` and fake script/binary producers using
  `params_decoder<T>` drive config upsert, acquire reuse of published values,
  acquire-before-upsert (first fails, then succeeds), deferred acquire behind an
  in-flight update, asset_set tracking/pin, and param-decoding failure before
  queueing. `resource_model_test.cpp` additionally covers acquire no-op for
  published assets, unknown recipes, deferred acquire behind an in-flight
  update, acquire cancellation, handle progress, manager cancellation without
  commit/generation change, and manager destruction with an in-flight job.
  Runtime is resolved by
  `cmake/engine_dep_runtime.cmake`; set `CYBERVERSE_STDEXEC_DIR`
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
- Documentation is split by module under `docs/`: start at
  `docs/overall-design.md`, then use `<module>-design.md` (contracts/design),
  `<module>-module.md` (implemented status), and `<module>-todo.md` (remaining
  work) for `uri`, `asset`, `recipe`, `load`, and `manager`. Keep the affected
  module docs in sync when the API, locking, or lifetime semantics change; the
  old `resource_model.md`, `todo.md`, and `uri.md` are retired.
