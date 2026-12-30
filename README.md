# resource

Resource identity, shared ownership, anchors, and recipe loading for Cyberverse
Engine.

The URI layer is complete: `resource::uri` is an exact, interned handle backed
by a private process-wide registry, `uri_literal`/`_uri` validate URIs at compile
time, `kind` is the numeric-stable resource-kind catalog, and `errc` carries URI
registration errors.

## Current architecture

Public identity and reference types:

- `uri`, `uri_literal`, `kind`, `uno`, and `errc`;
- `shared_owner`, typed owning `shared_handle<T>`, and non-owning `view<T>`;
- `anchor_handle`, `anchor_state`/`anchor_status`, independent `snapshot`,
  `anchor_set`, and `prefetch_set`;
- `anchor_statistics` for anchor resource statistics, plus `load_handle_type`
  for one submitted load request;
- `desc::recipe`, `producer_base`, and `manager`.

`asset_data`, `make_asset_data`, `create_kind`, `asset_slot`, and
`asset_slot_set` are retired. Producers exchange
`std::shared_ptr<const shared_owner>` values; a recipe URI/definition supplies
the resource kind separately. The manager has no second legacy value table.

One `manager` owns a `detail::slot_table`, the committed recipe graph, the
producer registry, and the load coordinator. URI-bound and bindless resources
share the same slot table and owner-count model. Terminal recipe commits publish
`shared_owner` versions into URI slots; intermediate results stay transient in
the load plan. Releasing the last owning anchor queues a URI slot for deferred
release, and `pin()`/`reap_pending()` drain that queue.

### Manager API

- `make_anchor()` creates an unbound bindless anchor; `adopt()`, `publish()`, and
  `query()` operate on the resulting anchors.
- `make_anchor(uri)` accepts any valid URI, creates or reuses the stable URI
  slot, and establishes demand. It never starts a load. Unknown or intermediate
  URIs stay bound but unbound; a later terminal commit publishes into the same
  slot and the existing anchor observes the value. An invalid URI throws
  `std::invalid_argument`; both overloads return `anchor_handle`.
- `spawn_load(uri)` and `spawn_load(span<const uri>)` are the explicit loading
  triggers. They return a `load_handle_type`, validate and deduplicate URIs,
  create no anchors or demand, and do not record anything on slots. Empty
  batches complete successfully; invalid URIs complete with `invalid_argument`;
  unknown or intermediate targets are reported through the handle.
- `pin(span<const anchor_handle>)` returns an independent fixed-version
  snapshot; `reap_pending()` is the explicit release maintenance point.
- `stats(span<const anchor_handle>)` returns an `anchor_statistics` snapshot of
  how many distinct supported anchors currently have a resource version.
  `anchor_set` and `prefetch_set` expose `stats()` for their members.
- `get<T>(uri)` returns the current published owner as
  `shared_handle<const T>`, or an empty handle when absent, unloaded, or
  type-mismatched. It does not create demand, pin a version, or create a slot.
- `use_count(uri)` reports the slot's current anchor owner count.
- `recipe_revision()` reports the graph-local committed revision.
- `spawn_upsert_recipe(span<const desc::recipe>)` converts descriptions into
  definitions and queues one update request.

There is no public per-URI `acquire`, generic `get(uri)`, range `get`,
`compute_updates`, `asset_count`, `asset_contains`, or `asset_generation`. The
typed `get<T>` is the only manager asset read; load observation uses
`load_handle_type`, while `stats()` supplies anchor statistics.

### Anchor statistics

`manager::stats(anchors)` returns an `anchor_statistics` value snapshot:

- `total`: distinct non-empty anchors owned by the manager;
- `ready`: anchors whose slot has a current resource version;
- `missing`: anchors whose slot has no current version.

Bindless anchors participate. Empty and foreign anchors are ignored, and duplicate
anchors collapse by stable slot. The call adds no owners and observes no load
execution: counts reflect the slot table at the call only. Call `stats()` again
after publication or release. In-flight progress, completion, cancellation, and
errors are exposed only by the `load_handle_type` returned from `spawn_load()` or
`spawn_upsert_recipe()`.

### Load pipeline

The coordinator plans update and load-only requests, derives claims, admits
non-conflicting jobs, executes dependency-depth waves, and commits only after
success. `load_plan`, `load_result`, and the executor are owner-only:

- materialized inputs and produced values are
  `std::shared_ptr<const shared_owner>`;
- producer inputs carry the dependency URI's kind separately from the owner;
- the expected/published lookup reads the current owner from the slot table;
- failed or cancelled work never publishes values; an update merges its graph
  only after validation and successful execution.

Reload, multiple failure domains, a shared intermediate cache, prepared frame
state publication, and recipe query/edit APIs remain future work.

## Build and test

Build and run tests under `/tmp`, never inside the repository:

```bash
cmake -S . -B /tmp/cyberverse-resource-test \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=OFF
cmake --build /tmp/cyberverse-resource-test -j 8
ctest --test-dir /tmp/cyberverse-resource-test --output-on-failure
```

Core-only configuration:

```bash
cmake -S . -B /tmp/cyberverse-resource-core-test \
  -DCYBERVERSE_RESOURCE_WITH_FORMAT_DECODER=OFF \
  -DCYBERVERSE_RESOURCE_WITH_JSON=OFF
cmake --build /tmp/cyberverse-resource-core-test -j 8
ctest --test-dir /tmp/cyberverse-resource-core-test --output-on-failure
```

The core library depends on the C++ standard library, `Threads::Threads`, and
`cyberverse::runtime` for `execution::handle` and stdexec. It does not depend on
render-core, Diligent, platform, UI, GLM, or Boost. Optional description-format
targets add Boost only for consumers that opt in:
`CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER` (default ON) builds the header-only
typed decoder, and `CYBERVERSE_RESOURCE_WITH_JSON` (default ON) builds the
Boost.JSON reader/importer.

Runtime execution uses the caller-initialized
`runtime::execution::default_scheduler()`. A manager can be constructed before
the scheduler; loads that need producer work then report the submission error
through their load handle. Manager destruction may run concurrently with
`scheduler::close()`: both drain the coordinator's shared task scope and its
joins are serialized.

## Documentation

Start at [docs/overall-design.md](docs/overall-design.md), then use the
`<module>-design.md`, `<module>-module.md`, and `<module>-todo.md` documents for
contracts, implementation status, and remaining work. Anchor and consumer-set
designs are in [docs/anchor-design.md](docs/anchor-design.md) and
[docs/resource-set-design.md](docs/resource-set-design.md).
