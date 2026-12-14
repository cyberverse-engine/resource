# resource

Resource identity and data model for Cyberverse Engine.

The identity layer is complete: `resource::uri` is an exact, interned handle
backed by a private process-wide registry, `uri_literal`/`_uri` validate URIs
at compile time, `kind` is the append-only resource-kind catalog, and `errc`
carries URI registration errors.

The data model is implemented for the current stage. Public types are
`asset_data`/`make_asset_data`, `asset_lease`, `asset_set`,
`asset_set::snapshot`, `desc::recipe`, `producer_base`, and `manager`. Recipe topology, definitions, load plans, the slot storage, and the
load coordinator live under `detail/` and are not part of the public surface.
The manager privately holds a nested `manager::state` that couples the recipe
graph and asset slots under one state mutex, owns a `detail::load_coordinator`,
and submits recipe updates through it. The coordinator queue/validation,
claim-based admission, wavefront producer execution (`detail::load_executor`),
cancellation, progress, and success-gated graph commit with publication and
generation bumps are implemented. `acquire` submits an acquire request for
targets without published data and returns a typed load handle; reaping remains
a placeholder.

The documentation is split by module: start at
[`docs/overall-design.md`](docs/overall-design.md) for the architecture and
module index, then use `<module>-design.md`, `<module>-module.md`, and
`<module>-todo.md` for the current design, implementation status, and remaining
work. The URI identity architecture and benchmark results are in
[`docs/uri-design.md`](docs/uri-design.md) and
[`docs/uri-module.md`](docs/uri-module.md).

The core library depends on the C++ standard library, `Threads::Threads`, and
`cyberverse::runtime` for `execution::handle`; it does not depend on
render-core, Diligent, platform, UI, GLM, or Boost. Optional description-format
targets add Boost only for consumers that opt in:
`CYBERVERSE_RESOURCE_WITH_FORMAT_DECODER` (default ON) builds the
header-only typed decoder (`cyberverse::resource::format_decoder`) from
Boost.Describe, and `CYBERVERSE_RESOURCE_WITH_JSON` (default ON) builds the
Boost.JSON reader (`format_json`) and the `recipe_json` importer. A core-only consumer can set both options off.

## Features

- `resource::uri`: a lightweight handle to one URI interned in a private,
  process-wide registry. It exposes `uno()`, `kind()`, `org()`, `path()`,
  `text()`, `hash()`, and exact registered components. The hash is the `uno`.
  The registry is internally sharded across per-shard read-write locks selected
  by the exact text hash, so different URI texts register and look up in
  parallel; `uno` values are unique but not necessarily contiguous or ordered by
  registration time, so treat them as opaque keys. `uri` is a 16-byte trivially
  copyable handle: prefer passing it by value in function parameters.
- Exact URI syntax: `@kind/org/path`, where
  - `kind` must exactly equal a lower-case name from the `resource::kind`
    catalog;
  - `org` and every `path` segment use only `[a-z0-9_-]`;
  - matching is exact and case-sensitive; there is no lower-casing, aliasing, or
    other canonicalization.
- `resource::make_uri(std::string_view)` returns
  `std::expected<uri, std::error_code>`; `resource::must_make_uri` returns `uri`
  and throws `std::system_error` on failure. `resource::uri_registry_size()`
  reports how many URIs are interned in the process-wide registry.
- `operator<<(std::ostream&, uri)` writes the exact URI text, and
  `operator<<(std::ostream&, kind)` writes the canonical kind name.
- `resource::uri_literal<"...">` and `cyberverse::resource::literals` provide
  compile-time validated URI literals. `"@texture/org/path"_uri` is the same
  type as `uri_literal<"@texture/org/path">`, and an invalid literal fails to
  compile.
- `resource::kind`: the canonical, append-only resource-kind catalog. Kind
  names are exact lower-case strings; the legacy names `binding` and `buffer`
  are no longer accepted.
- `resource::asset_data_impl_type<K>` / `asset_data_impl_type_t<K>` (defined
  in `asset_data.hpp`): the concrete data type stored by asset data of kind `K`.
  The primary template has no default `type`, so a kind becomes castable only
  after its owning module provides an explicit specialization.
  `asset_data::cast<K>()` is a kind-tag check, never a `dynamic_cast`; the
  public headers compile with RTTI disabled.
- Data model API:
  - `asset_data` is final, non-polymorphic, and not inheritable; it stores one
    immutable `asset_data_impl_type_t<K>` value behind private type-erased
    storage and is created only by
    `make_asset_data<K>(create_kind, asset_data_impl_type_t<K>)`.
    `cast<K>()` is the only data access path; there is no `void*` API. It
    records kind and creation origin, and deliberately stores no revision or
    publication generation. Recipe revision belongs to `detail::recipe_node`.
  - `detail::asset_slot` (internal, `detail/asset_slot.hpp`, not included by the
    umbrella) is the URI-keyed logical slot created by `manager`. It holds the
    currently published `shared_ptr<asset_data>` and an atomic demand count; the
    manager shares ownership with `asset_lease` through `std::shared_ptr`.
  - `asset_lease` is a multi-URI RAII demand set. It holds one demand reference
    per distinct URI and exposes `is_attached()`, `size()`, `contains(uri)`,
    `erase(uri)`, `erase(span)`, `merge(const asset_lease&)`, and
    `merge(asset_lease&&)`. It never exposes asset pointers. Copying adds one
    demand reference per URI, and a copying merge adds only URIs the destination
    lacks. Moving transfers the source's entries; a moving merge consumes the
    source completely, releasing and removing duplicate URIs so the source ends
    up empty. All operations are non-thread-safe; the demand counters
    themselves are atomic.
  - `detail::recipe_graph` / `detail::recipe_node` form an internal DAG of
    named dependency edges. One graph type represents both the committed graph
    and an owned candidate snapshot; `detail::load_plan` stores the snapshot as
    a `unique_ptr<const recipe_graph>`. The graph provides `add_node(uri)`,
    `add_node(uri, definition)`, `contains`, `find`,
    `add_dependency(dependent, name, dependency)` and
    `remove_dependency(dependent, name)`/`remove_dependency(dependent,
    dependency)` (duplicate names/edges, self-edges, and cycles rejected),
    `size`, `edge_count`, and read-only `for_each_node`. Nodes expose read-only
    name→node `dependencies()`, a `dependency(name)` lookup, `dependents()`, and
    an optional immutable definition. Each node carries a graph-local
    `revision()`; `merge_sub_graph` stamps the nodes it writes and the update
    commit advances the graph revision. Revisions are meaningful only inside
    their owning graph. The graph is non-copyable and non-movable; node erasure
    with transitive-dependent cascading is **declared but not implemented yet**.
    Dependency-closure `build_sub_graph` returns a new owned graph through
    `unique_ptr`, and overwrite-with-cycle-check `merge_sub_graph` prevalidates
    the complete post-merge adjacency before mutating; merging a graph into
    itself is a no-op.
    The types live in `detail/recipe_node.hpp` and `detail/recipe_graph.hpp`.
  - `desc/recipe.hpp` is the public description layer in
    `cyberverse::resource::desc`. `desc::recipe` carries `uri`,
    `desc::recipe_role`, optional name-keyed
    `std::optional<std::unordered_map<std::string, desc::recipe_dependency>>`
    dependencies, and `desc::producer`; `desc::recipe_dependency` stores only
    the dependency URI, and `desc::producer` carries `id`, required `version`,
    and optional `desc::producer_params`. The output kind is derived from `uri`
    during definition conversion. The nested types were intentionally released
    to namespace scope now that the namespace is dedicated to descriptions.
    `desc::producer_params` is a no-RTTI type-erased holder with `empty`,
    `decoded`, and `source` states. Source format/text are private; only
    `state()` is public, adapters create source values with
    `from_source(desc::recipe_format, text)`, and typed decoding goes through
    `desc::params_decoder<T>` in the optional `desc/format_decoder.hpp`.
    Source values are bound through the producer's `load_params()` during
    definition conversion, so wire adapters never resolve producers.
    `manager::spawn_upsert_recipe()` accepts `desc::recipe` batches; graph
    validation and commit are deferred to the coordinator.
  - `desc/format.hpp` owns the append-only `desc::recipe_format` enum
    (`json`, reserved `yaml`/`xml`). `desc/format_error.hpp` owns
    `desc::format_errc` for typed parameter decoding.
  - `desc/format_decoder.hpp` (optional header, separate target) provides
    `desc::params_decoder<T>{}.decode(params, value)`. The primary template
    maps public Boost.Describe aggregates and rejects unknown fields; library
    specializations cover bool, signed/unsigned integers, float/double,
    `std::string`, `std::vector<T>`, `std::map<std::string,T>`,
    `std::optional<T>`, and described enums. Missing fields keep `T{}`
    defaults; type/range/enum/unknown-field failures return
    `desc::format_errc`, and a globally disabled format returns
    `unsupported_format`. Producers may fully specialize
    `desc::params_decoder<T>` for custom strategies. JSON uses
    `desc/format/json/json_reader.hpp`.
  - `recipe_json` (optional target) parses a JSON configuration from string,
    stream, or file into `std::vector<desc::recipe>`, using
    `desc/format/json/described_recipe.hpp` Boost.Describe metadata and the
    `desc/format/json/described_json.hpp` `producer_params` tag_invoke codec, with
    `desc::recipe_errc`/`desc::recipe_diagnostic` in
    `desc/format/recipe_import.hpp`; entry points are
    `desc::parse_recipe_json(...)` and `desc::parse_recipe_json_file(...)`.
    The adapter reuses Boost.JSON described-class decoding: `schema`,
    `recipes`, each recipe's `uri`/`role`/`producer`, each producer's
    `id`/`version`, and each dependency `uri` are required; recipe
    `dependencies` and producer `params` decode to `nullopt` when absent.
    URI validity, empty dependency names, duplicate dependency URIs,
    self-dependencies, duplicate recipe URIs, producer lookup, and parameter
    decoding are validated by `manager::make_recipe_definition()` /
    `spawn_upsert_recipe()`. Limits are 16 MiB, 4096 recipes, and JSON depth
    64. Unknown fields are ignored and Boost.JSON collapses duplicate object
    keys to the last value (duplicate-key rejection is a TODO).
  - `detail::recipe_definition` (in `detail/recipe_definition.hpp`) is the
    immutable internal content of one recipe: `uri`, explicit output `kind`,
    `role`, named dependency `uri`s normalized by exact text order, a
    non-owning resolved `producer_base*`, and the nested producer descriptor.
    `producer()` returns the implementation pointer and `producer_desc()`
    returns its id/version/params. The producer owner must outlive every
    definition and load plan holding it. Names and dependency URIs are unique;
    the definition is copyable because params share immutable storage. It has
    no source, priority, or fingerprint; `manager::spawn_upsert_recipe`
    converts `desc::recipe` into it before submitting the update request.
  - `detail::load_plan` (in `detail/load_plan.hpp`) is an immutable, move-only
    snapshot for one update/reload: it owns a `detail::recipe_graph`
    closure whose nodes all carry definitions, pins read-only dependency
    `shared_ptr<asset_data>` inputs, and stores dirty/load URI sets plus the
    dependency-first load order. The whole plan is one failure domain in this
    stage: any load-node failure fails the plan and nothing is published. The
    plan is detailed enough for commit to apply its whole subgraph directly.
  - `generation_type` is the manager's publication epoch: a successful commit
    increments it when it replaces published asset data. It is not stored
    on the data; `compute_updates` compares `shared_ptr<asset_data>` identity.
  - `detail::load_request`, `detail::load_claims`, `detail::load_job`,
    `detail::load_coordinator`, and `detail::load_executor` are internal
    loading types. `load_coordinator` implements queueing (`spawn_load`), graph
    validation and claim-based admission (`pump`), wavefront execution, and
    success-gated graph commit (`on_job_finished`). Each admitted request is one
    `detail::load_job` holding the shared immutable plan, claims, terminal
    result, completion state, and lifecycle state. Jobs are submitted to a
    coordinator-owned `runtime::execution::task_scope` (created lazily through
    `default_scheduler().make_scope()`) and run
    `detail::load_executor::async_evaluate_plan` on that pool; the coordinator
    destructor requests stop, closes the scope, and joins every in-flight job. `load_executor` groups load nodes by
    dependency depth, runs each wave with `execution::async_when_all`, keeps
    results in `load_order()`-indexed slots, and reports progress per wave; the
    first producer failure stops the wave, waits for siblings, skips later
    waves, and never commits. The observer's stop token drives cooperative
    cancellation. `load_claims::conflicts_with()` is wired into admission.
    `resource::producer_base` (public header `producer_base.hpp`) is the
    URI-agnostic producer interface: it validates declared `{name, kind}`
    inputs, executes with `{name, asset_data}` inputs as a stdexec task, and
    decodes source parameters through `params_decoder<T>`. `load_params(version,
    const params_type&)` returns
    `std::expected<std::shared_ptr<const void>, std::error_code>`: expected
    decoding failures carry the producer's error code to the loading handle,
    while a thrown exception is converted to `std::errc::invalid_argument`.
    `detail::producer_registry` is the implemented manager-owned lookup table;
    its `bind_params()` decodes a source `desc::recipe` through the
    already-resolved producer. The scheduler must be initialized
    by the caller. `scheduler::close()` cancels and joins every child scope
    before releasing the pool, so the manager may outlive the scheduler object;
    destroying the manager concurrently with `close()` is not allowed.
  - `manager` is the top-level facade. It owns an immutable
    `detail::producer_registry`, a `detail::load_coordinator`, and a private
    nested `state` holding the recipe
    graph, `detail::asset_slot_set`, and one `shared_mutex`; that mutex protects
    both the graph and the slots. `asset_slot_set` owns the slot map and the
    atomic asset-data generation. Public operations:
    - recipe import: `spawn_upsert_recipe(std::span<const desc::recipe>)` converts
      descriptions into definitions, submits them to the coordinator, and
      returns `runtime::execution::handle<std::expected<void, std::error_code>>`.
      Conversion resolves each producer once and decodes source params through
      its `load_params()`; producer error codes are forwarded unchanged.
      Prebuild errors complete the handle with `unexpected(error_code)`; graph
      validation and commit happen through the coordinator. Definition
      construction and producer `validate()` exceptions propagate;
    - acquire: `acquire(uri)` and `acquire(span)` return
      `std::tuple<asset_lease, manager::load_handle_type>` where the handle is
      `runtime::execution::handle<std::expected<void, std::error_code>>`. They
      register demand synchronously (shared lock on the hit path, unique lock
      only to create a missing slot) and submit one acquire request for the
      targets that have no published data. Already-loaded targets complete
      immediately without running a producer. A bulk lease holds one demand
      reference per distinct URI and duplicates in the input collapse; an empty
      batch returns an unattached handle. The handle reports producer/plan
      errors and cancellation through its `expected` value;
    - single get: `get(uri) -> std::shared_ptr<asset_data>` returns the current
      published value (null when missing or unloaded);
    - range get: `get(URI range, generation_type* out_generation = nullptr)
      -> std::unordered_map<uri, std::shared_ptr<asset_data>>` takes one shared
      lock, returns one value per unique URI, and optionally writes the
      generation it observed;
    - diff: `compute_updates(range)` takes an iterable of
      `(uri, held std::shared_ptr<asset_data>)` pairs and compares each held
      pointer with the manager's current value by identity, returning
      `manager::updates_diff` (`generation` + only the changed entries). A null
      value in the diff means the URI currently has no data. The input range is
      traversed once and never copied, so an `asset_set` can pass its tracked
      map directly;
    - observers: `asset_contains`, `asset_generation`, `recipe_revision`,
      `asset_count`, and `asset_use_count` (the current demand count of one
      asset). `recipe_revision` is the graph-local revision advanced by update
      commits.
  - `asset_set` tracks acquired URIs and publishes snapshots. It privately holds
    an `asset_lease`, a `URI -> std::shared_ptr<asset_data>` map (`data_`), and
    the last update generation. `acquire(uri)` / `acquire(span)` call the
    manager, merge the returned lease, insert every not-yet-tracked URI with a
    null value, and return the manager's typed load handle. `update()` hands the
    tracked map to `manager::compute_updates` and applies the diff in place;
    `get(uri)` reads the tracked map; `pin()` returns a
    fresh immutable `asset_set::snapshot` and copies the map once per call.
    `update_result`
    reports `updated`, `generation`, `acquired_count`, `loaded_count`,
    `updated_count`, and `missing_count`. The set is move-only and not
    thread-safe; the manager must outlive it.
- `resource::errc` / `resource::error_category()`: URI parsing and registration
  errors.

## Headers

```cpp
#include "cyberverse/resource.hpp"
#include "cyberverse/resource/asset_lease.hpp"
#include "cyberverse/resource/asset_set.hpp"
#include "cyberverse/resource/error.hpp"
#include "cyberverse/resource/asset_data.hpp"
#include "cyberverse/resource/kind.hpp"
#include "cyberverse/resource/manager.hpp"
#include "cyberverse/resource/desc/recipe.hpp"
#include "cyberverse/resource/uno.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/uri_literal.hpp"
#include "cyberverse/resource/version.hpp"
```

Recipe graph/node/definition/load types, `detail::asset_slot_set`, and the
load coordinator are internal and deliberately omitted from the
umbrella. `manager.hpp` transitively includes `detail/producer_registry.hpp`,
`detail/asset_slot_set.hpp`, and `detail/recipe_graph.hpp` because the private
registry and nested `manager::state` hold them by value. The two public-header
detail include exceptions are `manager.hpp` (these three headers) and
`uri_literal.hpp` (which includes `detail/uri_syntax.hpp` for the shared
constexpr parser); consumers must not name those detail types.

## URI example

```cpp
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include "cyberverse/resource.hpp"

namespace res = cyberverse::resource;
using namespace cyberverse::resource::literals;

// Compile-time validation; an invalid literal fails the build.
constexpr auto cube = "@mesh/cyberverse-engine/cube"_uri;

const res::uri cube_uri = res::make_uri(cube);

std::ostringstream stream;
stream << cube_uri << ' ' << cube_uri.kind();

// Runtime text can be registered with explicit error handling.
auto parsed = res::make_uri("@texture/cyberverse-engine/albedo");
if (!parsed) {
  // parsed.error() carries a resource::errc.
}

res::uri target = res::must_make_uri("@texture/cyberverse-engine/albedo");
```

## Data model example

The following sketch shows the intended API shape. Recipe upserts and acquire
loads execute asynchronously through the coordinator. See
[`docs/overall-design.md`](docs/overall-design.md) for the cross-module flow and
[`docs/manager-design.md`](docs/manager-design.md) for the facade contract.

```cpp
#include <expected>
#include <memory>
#include <span>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cyberverse/resource.hpp"

namespace res = cyberverse::resource;

// The module that owns a data type registers it for one kind.
struct my_mesh_data {
  int vertex_count = 0;
};

namespace cyberverse::resource {
template <>
struct asset_data_impl_type<kind::mesh> {
  using type = my_mesh_data;
};
} // namespace cyberverse::resource

auto mesh = res::make_asset_data<res::kind::mesh>(
    res::create_kind::manual,
    my_mesh_data{ .vertex_count = 24 });
const my_mesh_data* typed = mesh->cast<res::kind::mesh>();

res::manager manager;
const res::uri module_uri = res::must_make_uri("@mesh/cyberverse-engine/module");

// Acquire registers demand and starts the load when the target is not
// published yet. The tuple holds the demand lease and a non-owning load
// observer; an unknown recipe is reported through the handle's expected value.
auto [lease, load] = manager.acquire(module_uri);
const std::size_t demand_count = manager.asset_use_count(module_uri);
if (load.wait()) {
  const std::expected<void, std::error_code>& outcome = load.value();
}

// A bulk lease holds one demand reference per distinct URI.
const res::uri more_uris[] = { module_uri };
auto [more, more_load] = manager.acquire(std::span<const res::uri>{ more_uris });
lease.merge(std::move(more));

// Range get returns one asset data value per unique URI and optionally the
// manager generation.
res::generation_type observed = res::initial_generation;
std::unordered_map<res::uri, std::shared_ptr<res::asset_data>> current =
    manager.get(std::span<const res::uri>{ more_uris }, &observed);

// compute_updates returns entries whose held asset data pointer is stale.
const std::vector<std::pair<res::uri, std::shared_ptr<res::asset_data>>> held{
  { module_uri, nullptr },
};
const res::manager::updates_diff diff = manager.compute_updates(held);

// asset_set tracks acquired URIs and publishes a fresh snapshot per pin().
res::asset_set assets{ manager };
const res::uri demands_list[] = { module_uri };
const auto load_handle = assets.acquire(std::span<const res::uri>{ demands_list });
const res::asset_set::update_result update = assets.update();
const res::asset_set::snapshot frame = assets.pin();
std::shared_ptr<res::asset_data> pinned = frame.get(module_uri);
```

## Current build scope

The CMake target compiles the URI layer and the data model API. Data-model
members are split by complexity: very simple members are inline in the headers,
while non-trivial operations live in the matching `.cpp` (`manager.cpp` for the
manager acquire/observation entry points, `detail/asset_slot_set.cpp` for slot
storage, `asset_lease.cpp` for lease bookkeeping, `asset_set.cpp` for the
publisher, `detail/recipe_graph.cpp` for graph node/edge maintenance,
`detail/recipe_definition.cpp` for recipe-definition normalization, and
`detail/load_plan.cpp` for load-plan validation).

- Public data model headers: `asset_data`, `asset_lease`, `asset_set`
  (including `asset_set::snapshot`), `desc::recipe`, `producer_base`, and `manager`.
- Internal detail headers: `asset_slot`, `asset_slot_set`,
  `recipe_node`, `recipe_definition`, `recipe_graph`, `load_plan`,
  `load_request`, `load_claims`, `load_job`,
  `load_coordinator`, `producer`, `producer_registry`, and `uri_syntax`.
- `manager.hpp` includes `detail/producer_registry.hpp`,
  `detail/asset_slot_set.hpp`, and `detail/recipe_graph.hpp` because the private
  registry and nested `manager::state` hold them by value; this is one of the
  two public-header detail exceptions (the other is `uri_literal.hpp` including
  `detail/uri_syntax.hpp` for the shared constexpr parser).
- Remaining header-inline types: `error` / `uno`, `kind`, `version`,
  `uri` / `uri_literal`, and the asset/lease/set/manager wrappers.

Implemented today: asset data construction and casting, the multi-URI
`asset_lease`, manager synchronous `acquire` with acquire-driven loading, range
`get`, `compute_updates`, `asset_contains`, `asset_generation`, `recipe_revision`,
`asset_count`, `asset_use_count`, and `spawn_upsert_recipe`, the public `producer_base`
interface and manager-owned `producer_registry`, coordinator
queue/plan-validation/claims admission/asynchronous submission for update and
acquire requests, `load_claims::conflicts_with`, the `asset_set`
tracking/publisher, the detail recipe graph/definition/load plan, and the
internal `asset_slot_set` forwarding. The manager state couples the recipe graph
and slots under one mutex, with the registry owning producer implementations.
Successful update and acquire commits publish produced values and advance the
generation; `asset_set::update` sees them.

Declared but not implemented: `erase_node`. `reload` requests complete with
`operation_not_supported`. Remaining placeholders: recipe
source/priority and stage, recipe payload evaluation, and asset-data
reaping. A load plan is one atomic failure domain; multi-closure refinement is
tracked in [`docs/load-todo.md`](docs/load-todo.md).

`runtime` is a real dependency for the typed `runtime::execution::handle<R, E>`
used by acquire and recipe updates; the producer interface also names
`stdexec::task` directly. Resource does not use `scope_handle`.
`benchmark/uri_benchmark.cpp` measures the URI identity layer; see
[Benchmarks](#benchmarks).

## Build and test

`cyberverse::runtime::static_lib` is resolved from an existing target, an
installed package, `CYBERVERSE_RUNTIME_DIR`, the sibling `../runtime` tree, or a
FetchContent clone. Runtime resolves stdexec itself; set
`CYBERVERSE_STDEXEC_DIR` when the stdexec source tree is already available, and
`FETCHCONTENT_SOURCE_DIR_RAPIDS-CMAKE` when stdexec's CMake tooling is already
cached:

```bash
cmake -S . -B /tmp/cyberverse-resource-test \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=OFF
cmake --build /tmp/cyberverse-resource-test
ctest --test-dir /tmp/cyberverse-resource-test --output-on-failure
```

The default build resolves Boost (headers for Boost.Describe and `Boost::json`)
through `find_package(Boost CONFIG COMPONENTS json)`; point
`CMAKE_PREFIX_PATH`/`Boost_ROOT` at the installation when it is not on the
default search path. Set `-DCYBERVERSE_RESOURCE_WITH_JSON=OFF` to build without
Boost.JSON; set both `-DCYBERVERSE_RESOURCE_WITH_JSON=OFF
-DCYBERVERSE_RESOURCE_WITH_FORMAT_DECODER=OFF` for a core-only build.
Tests and benchmarks must be built and run under `/tmp`, never inside the
repository. The `cyberverse_resource_rtti_free_probe` OBJECT target additionally
compiles the public headers with RTTI disabled, which pins the "no RTTI"
requirement of `asset_data::cast`.

## Benchmarks

`benchmark/uri_benchmark.cpp` measures the URI identity layer with Google
Benchmark. It covers:

- single-threaded reads: every `uri` accessor, `to_string()`, `make_uri()` on
  already-interned text (the registry shared-lock path), and
  `unordered_map<uri, ...>` lookup;
- single-threaded writes: `must_make_uri()` on never-seen text (the registry
  exclusive-lock path: parse, allocate, insert);
- multithreaded reads: accessor, registry-lookup, and uri-keyed table-lookup
  sweeps with `ThreadRange(1, 8)`;
- multithreaded writes: new-text registration with `ThreadRange(1, 8)`;
- mixed multithreaded: one existing-text lookup plus one new-text registration
  per iteration, with `ThreadRange(1, 8)`.

The process-wide registry never releases interned URIs, so new-text
registration is a one-way operation. The write benchmarks therefore pin
`->Iterations(2048)` on a pre-generated, per-thread pool instead of letting
Google Benchmark auto-scale the iteration count. A fixed count keeps the number
of added registry entries bounded, and every timed iteration registers text
that was never interned before; otherwise registration would silently degrade
into the existing-entry read fast path. Benchmark repetitions multiply the
number of permanently interned URIs for the same reason, so use
`--benchmark_filter` when measuring the write benchmarks repeatedly.

Build and run the benchmark executable under `/tmp`, in a Release
configuration:

```bash
cmake -S . -B /tmp/cyberverse-resource-benchmark \
  -DCMAKE_BUILD_TYPE=Release \
  -DCYBERVERSE_RESOURCE_BUILD_TESTS=OFF \
  -DCYBERVERSE_RESOURCE_BUILD_BENCHMARKS=ON
cmake --build /tmp/cyberverse-resource-benchmark -j 8
/tmp/cyberverse-resource-benchmark/benchmark/cyberverse_resource_benchmarks
```

`--benchmark_filter` selects a subset: for example
`--benchmark_filter='BM_uri_accessors'` for the accessor read path, or
`--benchmark_filter='register_new|mixed'` for the write paths.
