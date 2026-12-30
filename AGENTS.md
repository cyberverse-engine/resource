# resource repository rules

- `resource` depends on the C++ standard library, `Threads::Threads`, and
  `cyberverse::runtime::static_lib` for typed `runtime::execution::handle`
  values and the public `stdexec::task` producer interface. It does not reference
  `scope_handle` and must not depend on render-core, Diligent, platform, UI, or
  GLM.
- The core `cyberverse::resource::static_lib` remains Boost-free. Optional
  `CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER` and
  `CYBERVERSE_RESOURCE_WITH_JSON` targets add Boost only for consumers that opt
  in. A core-only consumer can set both options off.
- Public headers live under `src/cyberverse/resource/` and use
  `cyberverse/resource/<name>.hpp`; `src/cyberverse/resource.hpp` is the
  umbrella. Add new public headers and sources to `HEADER_FILES` /
  `SOURCE_FILES` in `src/CMakeLists.txt`.
- Build, benchmark, and test artifacts go under `/tmp`, never inside the repo.
- Keep trivial constructors, simple accessors, and simple forwarders inline in
  headers whenever their definitions do not depend on hidden implementation
  details. Reserve `.cpp` for allocation, multi-step state, locking sequences,
  async work, parsing, and validation. There is no requirement to hide simple
  code behind an out-of-line implementation.

## URI and kind

- `uri` is a 16-byte trivially copyable handle into a private process-wide,
  sharded registry. Pass URI parameters by value; `const uri&` is allowed only
  for language-required copy operations and views/iterators. Use `uno()` as the
  preferred data key; `hash()` returns the uno.
- URI text is exact and case-sensitive: `@kind/org/path`. The kind must match a
  lower-case canonical name; org and path segments use only `[a-z0-9_-]`. There
  is no aliasing or normalization. `make_uri` reports errors; `must_make_uri`
  throws; `uri_literal`/`_uri` validate at compile time.
- `kind` has no reserved numeric gap: `undefined = 0`, `shader_binding_layout =
  1`, and subsequent enumerators are contiguous in catalog order. The retired
  name `pso` is still rejected by `kind_from_string`. From this point forward new
  kinds append to the enum and `all_kinds`; do not introduce explicit value
  skips. `kind_from_string` is constexpr and exact.
- Do not expose registry lookup, erase, or freeze APIs.

## Shared references and anchors

- `shared_owner` is an immutable, non-polymorphic, type-erased shared owner. It
  stores the concrete owner, a process-local type token, and an optional mutable
  pointer. `shared_handle<T>` is the owning typed facade; `view<T>` is a
  non-owning borrow. These must use no RTTI and no kind-to-type dispatch.
- Neither handles nor views carry `resource::kind`. `owner->cast<T>()` checks the
  type token; `kind` belongs to the URI/recipe and manager slot source metadata.
- One `manager` owns exactly one `detail::slot_table`. URI-bound and bindless
  slots share that table. Anchor copies increment an atomic logical owner count;
  the last owner release only queues the slot. `reap_pending()` releases queued
  slots outside the table lock. URI slots retain stable identity while their
  current version is cleared; unowned bindless slots are removed.
- `anchor_handle` is opaque, owning, non-template, and never exposes a version.
  `snapshot` holds fixed `shared_owner` versions and owns no demand.
  `anchor_set` holds an explicit owning batch and pins snapshots. `prefetch_set`
  owns internal URI anchors and no content cache.
- `manager::make_anchor()` creates an unbound bindless anchor;
  `manager::make_anchor(uri)` creates or reuses the stable URI slot and
  establishes demand. Both return `anchor_handle`; an invalid URI throws
  `std::invalid_argument`. URI anchors never start a load. Unknown or
  intermediate URIs stay bound but unbound; a later terminal commit publishes
  into the same slot without recreating the anchor.
- Loading is explicit through `manager::spawn_load(uri)` and
  `manager::spawn_load(span<const uri>)`. They return `load_handle_type` and
  submit one request; they do not create anchors/demand and do not record
  anything on slots. There is no anchor-aware load helper; callers choose the
  URIs to submit to `spawn_load()`.
- Commit publishes only terminal values into URI slots. Intermediate result
  values remain in the load plan and are never published; a URI slot may still
  exist unbound for live anchors. A terminal-to-intermediate change is rejected
  while the slot has live owners; an unowned slot is retired.
- A URI-bound slot may exist while it has no committed recipe (or is currently
  intermediate) solely as the stable identity of live anchors. It holds no
  current version and is never loaded until its recipe becomes terminal.
- The production reaping path is `anchor_set::pin()` (through `manager::pin`);
  `manager::reap_pending()` is the public explicit maintenance point.

## Anchor statistics and load observation

- `slot` stores identity, binding, owner count, current version, and release
  bookkeeping only. It must not gain load handles, progress, load outcomes, or
  any other loading-related state.
- `manager::stats(anchors)` and container `stats()` return an
  `anchor_statistics` value snapshot with total, ready, and missing counts.
  Bindless anchors participate; empty/foreign anchors are ignored; duplicates
  collapse by stable slot. The call does not add owners or trigger work. Counts
  reflect resource versions at the call only and never inspect load progress,
  failures, or in-flight requests.
- In-flight progress, completion, cancellation, and errors exist only on the
  load request handle returned by `spawn_load` or `spawn_upsert_recipe`.

## Retired types and APIs

- `asset_data`, `make_asset_data`, `create_kind`, `asset_slot`, and
  `asset_slot_set` are deleted. Do not reintroduce an asset-record wrapper at the
  producer, slot, or generic runtime boundary.
- Retired manager APIs: generic `get(uri)`, range `get`, `compute_updates`,
  `asset_count`, `asset_contains`, `asset_generation`, and public `acquire`
  overloads. Do not add aliases for them. `use_count` is the owner-count
  observer, and typed `get<T>(uri)` returns `shared_handle<const T>`.
- `asset_set`/`asset_set::snapshot` and `asset_lease` are retired. Consumers use
  `anchor_set`, independent `snapshot`, and `prefetch_set`.

## Manager and load pipeline

- `manager::state` is private and holds only the committed recipe graph plus one
  `std::shared_mutex`; the slot table has its own lock. Coordinator/nesting order
  is always state lock -> slot-table lock. No slot-table operation takes the
  state lock.
- `manager` owns the producer registry first, then the slot table, private
  state, and coordinator. The coordinator is held through a unique pointer to
  break the header cycle and joins every job during destruction.
- `recipe_revision()` is graph-local and advances once on a successful update
  merge; load-only commits do not change it.
- Producers use `producer_input{name, kind, shared_ptr<const shared_owner>}` and
  return `stdexec::task<std::shared_ptr<const shared_owner>>`. `kind` comes from
  the dependency URI; producers do not return a kind or manager record. Output
  type contract checks, if added later, must not reintroduce `asset_data`.
- `load_plan`, `load_result`, and the executor use owner-only maps and vectors.
  `load_plan_build`'s published lookup returns `shared_ptr<const shared_owner>`
  from the manager slot table.
- The coordinator owns update and load-only planning, claims admission,
  dependency-depth wave execution, success-gated commit, cancellation, and
  progress. It is one all-or-none failure domain. Do not add partial-success or
  multi-closure APIs without a design decision.
- Manager destruction may run concurrently with `scheduler::close()`: both drain
  the coordinator's shared `task_scope`, whose scope state serializes join calls
  and keeps the live scope referenced while the scheduler closes. Do not
  reintroduce a contract forbidding concurrent manager destruction and
  scheduler shutdown.
- Reload remains rejected and is intentionally the last-priority feature;
  intermediate caching is absent. Commit atomicity is deferred to the future
  multi-version data/graph storage rewrite rather than a standalone rollback
  patch. Recipe query/edit APIs are not implemented.

## Tests and docs

- `test/resource_model_test.cpp` covers the data-model/API contract, graph and
  plan structures, coordinator scheduling/commit/cancellation, anchor/bindless
  flows, role changes, prefetch/use_count, load-handle completion/error
  reporting, and anchor statistics.
- `test/resource_flow_test.cpp` is the end-to-end public-surface suite: typed
  reads, anchor/prefetch load handles and statistics, snapshots, parameter
  binding, and non-publication of intermediates.
- `test/anchor_test.cpp`, `test/shared_owner_test.cpp`, and
  `test/load_executor_test.cpp` cover the anchor table, shared references, and
  owner-only wavefront execution. `test/rtti_free_compile.cpp` is the
  compile-only no-RTTI probe.
- `test/manager_lifecycle_test.cpp` runs in its own executable because it closes
  the process-wide scheduler; it covers manager destruction racing
  `scheduler::close()` and manager use after scheduler shutdown.
- Keep `README.md`, `docs/overall-design.md`, module design/status/todo docs,
  `docs/anchor-design.md`, and `docs/resource-set-design.md` aligned with API and
  lifecycle changes. Design/status notes may be Chinese; API docs and code
  comments are English.
- The URI benchmark is built and run under `/tmp` in Release configuration.
  `CYBERVERSE_RESOURCE_BUILD_BENCHMARKS=ON` enables it.
