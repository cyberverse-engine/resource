# resource

Resource identity and data model for Cyberverse Engine.

The identity layer is complete: `resource::uri` is an exact, interned handle
backed by a private process-wide registry, `uri_literal`/`_uri` validate URIs
at compile time, `kind` is the append-only resource-kind catalog, and `errc`
carries URI registration errors.

The data model is a **design-stage API skeleton**: `asset_data` and
`make_asset_data`, `asset_lease`, `asset_set`, `recipe_graph` / `recipe_node`,
`manager`, and `asset_set::snapshot` define ownership, recipe hash/generation, demand
leasing, and publication semantics. `detail::asset_slot` is an internal
implementation type and is not part of the public surface. Only the pure
data-structure mechanics are implemented; resource loading, recipe evaluation,
asset-data publication, generation bumps, reaping, and asynchronous scheduling
are placeholders. See
[`docs/resource_model.md`](docs/resource_model.md) for the design review, open
gaps, and next-stage decisions. The URI identity architecture, benchmark
results, and TODO list live in [`docs/uri.md`](docs/uri.md).

The library depends on the C++ standard library, `Threads::Threads`, and
`cyberverse::runtime` for `execution::handle`. It does not reference stdexec
tasks directly, and does not depend on render-core, Diligent, platform, UI, or
GLM.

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
- Data model API (design stage):
  - `asset_data` is final, non-polymorphic, and not inheritable; it stores one
    immutable `asset_data_impl_type_t<K>` value behind private type-erased
    storage and is created only by
    `make_asset_data<K>(create_kind, int recipe_hash, asset_data_impl_type_t<K>)`.
    `cast<K>()` is the only data access path; there is no `void*` API. It
    records kind, creation origin, and a placeholder `int` recipe hash, and
    deliberately stores no publication generation.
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
  - `recipe_graph` / `recipe_node` assign graph-wide, monotonic
    `revision_type` values starting at 1; `0` is the unassigned node revision.
    Nodes form an explicit DAG of unlabeled dependency edges:
    `add_dependency(dependent, dependency)` rejects duplicates, self-edges, and
    cycles; a successful insertion/removal bumps the dependent plus all
    transitive dependents. `update(node)` bumps the node plus its transitive
    dependents too, so a dependency change invalidates values built from
    dependent recipes. Nodes expose read-only `dependencies()` / `dependents()`
    views, and `edge_count()` reports the directed edge count.
  - `generation_type` is the manager's publication epoch: a future publication
    pass increments it when it replaces published asset data. It is not stored
    on the data; `compute_updates` compares `shared_ptr<asset_data>` identity.
  - `manager` is the top-level facade behind a read-write lock:
    - acquire: `acquire(uri)` and `acquire(span)` return
      `std::tuple<asset_lease, runtime::execution::handle>`. They register demand
      synchronously (shared lock on the hit path, unique lock only to create a
      missing slot) and start the load that will produce the asset data. The
      load pass is a placeholder, so the handle is currently unattached. A bulk
      lease holds one demand reference per distinct URI; duplicates in the
      input collapse;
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
    - observers: `contains`, `generation`, `asset_count`, and `use_count` (the
      current demand count of one asset).
  - `asset_set` tracks acquired URIs and publishes snapshots. It privately holds
    an `asset_lease`, a `URI -> std::shared_ptr<asset_data>` map (`data_`), and
    the last update generation. `acquire(uri)` / `acquire(span)` call the
    manager, merge the returned lease, insert every not-yet-tracked URI with a
    null value, and return the manager's load handle. `update()` hands the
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
#include "cyberverse/resource/recipe.hpp"
#include "cyberverse/resource/uno.hpp"
#include "cyberverse/resource/uri.hpp"
#include "cyberverse/resource/uri_literal.hpp"
#include "cyberverse/resource/version.hpp"
```

`cyberverse/resource/detail/asset_slot.hpp` is internal and deliberately omitted from
the umbrella and from this list.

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

## Data model example (design stage)

The following sketch shows the intended API shape. The load, update, and apply
steps are placeholders in this stage; see `docs/resource_model.md`.

```cpp
#include <memory>
#include <span>
#include <tuple>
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

// The recipe hash is an explicit placeholder for now: 0 means "no recipe".
auto mesh = res::make_asset_data<res::kind::mesh>(
    res::create_kind::manual,
    0,
    my_mesh_data{ .vertex_count = 24 });
const my_mesh_data* typed = mesh->cast<res::kind::mesh>();
const int recipe_hash = mesh->recipe_hash();

res::manager manager;
const res::uri module_uri = res::must_make_uri("@mesh/cyberverse-engine/module");

// Acquire registers demand and starts the (placeholder) load. The tuple holds
// the demand lease and a non-owning load observer.
auto [lease, load] = manager.acquire(module_uri);
const std::size_t demand_count = manager.use_count(module_uri);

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
members are split by complexity: very simple members (defaulted special
members, trivial constructors, one-line accessors/observers) are inline in the
headers, while non-trivial operations live in the matching `.cpp`
(`manager.cpp` for the manager acquire/observation entry points,
`asset_lease.cpp` for the multi-URI lease bookkeeping, `asset_set.cpp` for the
demand tracking and snapshot publisher, and `recipe.cpp` for the dependency
edges and transitive revision propagation). The remaining data-model types are
still header-inline in this stage:

- `error` / `uno`
- `kind` (header-only catalog)
- `version` (header-only; `revision_type` / `generation_type`)
- `uri` / `uri_literal` (with the private registry and `detail::uri_parts` in
  `uri.cpp`; stream insertion lives in `io.cpp`)
- data model headers: `asset_data` (including `asset_data_impl_type`),
  `asset_lease`, `asset_set` (including the nested `asset_set::snapshot`),
  `recipe`, `manager`
- `manager.cpp` / `asset_lease.cpp` / `asset_set.cpp` / `recipe.cpp` (the
  manager, multi-URI lease, asset-set publisher, and recipe edge propagation)
- internal support: `detail::asset_slot`, `detail::uri_syntax`

Implemented today: constructors/accessors (kind, create_kind, recipe hash),
`make_asset_data` and `cast`, the multi-URI `asset_lease`
demand bookkeeping (`contains` / `erase` / `merge` / copy / move), `manager`
synchronous `acquire` returning a lease plus an unattached load handle,
`manager::get` (single and range with optional generation), `manager::use_count`,
`manager::compute_updates`, the `asset_set` tracking/publisher
(`acquire`, `update`, `get`, `pin`), and the recipe DAG topology
(dependency edges, cycle rejection, transitive revision invalidation).
Placeholders (documented in every header): the background load task and its
handle, asset-data publication, recipe payload/evaluation and manager recipe
registration, generation bumps, and reaping. The manager does not publish asset
data yet, so `asset_set::update` currently applies no changes and every tracked
URI stays null.

`runtime` is a real dependency for `runtime::execution::handle` only; resource
no longer references `stdexec::task` or `scope_handle` directly.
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
