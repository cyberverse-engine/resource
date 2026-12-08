/**
 * @file uri_benchmark.cpp
 * @author simon2077s (simon2077s@gmail.com)
 * @brief Resource URI identity read and write benchmarks
 * @version 0.1
 * @date 2026-12-07
 *
 * @copyright Copyright (c) 2026
 *
 */
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <benchmark/benchmark.h>

#include "cyberverse/resource.hpp"

namespace {

using cyberverse::resource::make_uri;
using cyberverse::resource::must_make_uri;
using cyberverse::resource::uri;

/**
 * @brief Number of distinct URI identities interned by the read fixture.
 *
 * The set is large enough that a full scan does not fit in L1 and that
 * uri-keyed hash lookups cannot be answered from a handful of cache lines,
 * yet small enough that building the fixture stays negligible next to the
 * timed loops.
 */
constexpr std::size_t k_read_uri_count = 4096;

/**
 * @brief Timed iterations of every new-text write benchmark.
 *
 * Registering new text is a one-way operation: the process-wide registry
 * interns each distinct URI for the lifetime of the process and exposes no
 * erase API. Write benchmarks therefore pin an explicit iteration count
 * instead of letting Google Benchmark auto-scale to its minimum time; the
 * bound keeps the number of entries a regression run adds predictable. Each
 * thread runs @c k_write_iterations iterations, and every iteration registers
 * a pre-generated, never-seen text, so the exclusive registry path is always
 * exercised.
 */
constexpr std::size_t k_write_iterations = 2048;

/**
 * @brief Highest thread count of the thread-scaling sweeps.
 *
 * `ThreadRange(1, k_max_threads)` runs the multithreaded benchmarks with 1, 2,
 * 4, and 8 threads, which shows the read path scaling and the serialized
 * write path in one run.
 */
constexpr int k_max_threads = 8;

/** @brief Text of the @p index-th identity used by the read benchmarks. */
std::string make_read_text(std::size_t index) { return "@texture/bench/read-" + std::to_string(index); }

/** @brief Text of one never-registered identity used by the write benchmarks. */
std::string make_write_text(std::uint64_t id) { return "@texture/bench/write-" + std::to_string(id); }

/**
 * @brief Reserve a contiguous block of identifiers for never-registered text.
 *
 * Every timed run, including every repetition and every thread of a
 * multithreaded benchmark, must use text the registry has never seen;
 * otherwise registration degenerates into the existing-entry fast path. A
 * process-wide atomic counter hands each caller a disjoint block outside the
 * timing loop.
 *
 * @param count Number of identifiers to reserve
 * @return First identifier of the reserved block
 */
std::uint64_t reserve_write_ids(std::size_t count) {
  static std::atomic<std::uint64_t> next_id{ 0 };
  return next_id.fetch_add(count, std::memory_order_relaxed);
}

/**
 * @brief Build one writer's block of distinct, never-registered URI texts.
 *
 * The pool is built before the timing loop so the benchmark measures
 * registration rather than `std::to_string`. The caller sizes @p count from the
 * state's maximum iteration count: the measured run uses
 * `->Iterations(k_write_iterations)`, while an opt-in warmup phase may ask for
 * more iterations, and every iteration consumes one distinct text.
 *
 * @param count Number of distinct text entries to generate
 * @return Owning text pool of exactly @p count entries
 */
std::vector<std::string> make_write_pool(std::size_t count) {
  const std::uint64_t base = reserve_write_ids(count);
  std::vector<std::string> pool;
  pool.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    pool.push_back(make_write_text(base + index));
  }
  return pool;
}

/**
 * @brief Immutable URI data set shared by every read benchmark.
 *
 * The constructor interns @c k_read_uri_count distinct URIs once per process
 * and builds the owning lookup-text array, the handle array, and a uri-keyed
 * map. Nothing is mutated afterwards, so concurrent read benchmarks may share
 * the fixture without synchronization.
 */
struct read_fixture {
  std::vector<std::string> texts;             // owning text for make_uri lookups
  std::vector<uri> handles;                   // resolved identity handles
  std::unordered_map<uri, std::size_t> table; // uri-keyed consumer table

  read_fixture() {
    texts.reserve(k_read_uri_count);
    handles.reserve(k_read_uri_count);
    table.reserve(k_read_uri_count);
    for (std::size_t index = 0; index < k_read_uri_count; ++index) {
      texts.push_back(make_read_text(index));
      const uri handle = must_make_uri(texts.back());
      handles.push_back(handle);
      table.emplace(handle, index);
    }
  }
};

/**
 * @brief Process-wide read fixture, constructed on first use.
 *
 * @return Immutable fixture reference that stays valid for the process lifetime
 */
const read_fixture& fixture() {
  static const read_fixture instance;
  return instance;
}

/**
 * @brief Time every public accessor over the resolved handle array.
 *
 * This is the per-handle read cost a consumer pays once it already holds a
 * uri: uno, kind, org, path, text, and validity are read without touching the
 * registry, so no lock is taken.
 *
 * @param state Google Benchmark state
 */
void read_accessors(benchmark::State& state) {
  const read_fixture& data = fixture();
  for (auto _ : state) {
    std::size_t checksum = 0;
    for (const uri handle : data.handles) {
      checksum += handle.uno();
      checksum += static_cast<std::size_t>(handle.kind());
      checksum += handle.org().size();
      checksum += handle.path().size();
      checksum += handle.text().size();
      checksum += handle.is_valid() ? 1U : 0U;
    }
    benchmark::DoNotOptimize(checksum);
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                          static_cast<std::int64_t>(data.handles.size()));
}

/**
 * @brief Time materializing the owning text of every handle.
 *
 * Unlike the accessors, `uri::to_string()` allocates one string per call, so
 * this captures the cost of reading URI text out of the identity layer when
 * the caller needs an owned copy.
 *
 * @param state Google Benchmark state
 */
void read_to_string(benchmark::State& state) {
  const read_fixture& data = fixture();
  for (auto _ : state) {
    std::size_t bytes = 0;
    for (const uri handle : data.handles) {
      std::string text = handle.to_string();
      benchmark::DoNotOptimize(text);
      bytes += text.size();
    }
    benchmark::DoNotOptimize(bytes);
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                          static_cast<std::int64_t>(data.handles.size()));
}

/**
 * @brief Time the registry lookup path for already-interned text.
 *
 * Each call parses the text, takes the owning shard's shared lock, finds
 * the existing entry, and returns the same handle. This is how a consumer that has
 * URI text in hand resolves it to an identity, and it is the registry read
 * path that dominates typical resource-table access.
 *
 * @param state Google Benchmark state
 */
void read_intern_lookup(benchmark::State& state) {
  const read_fixture& data = fixture();
  for (auto _ : state) {
    std::size_t checksum = 0;
    for (const std::string& text : data.texts) {
      const auto result = make_uri(text);
      checksum += result.has_value() ? static_cast<std::size_t>(result->uno()) : 0U;
    }
    benchmark::DoNotOptimize(checksum);
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * static_cast<std::int64_t>(data.texts.size()));
}

/**
 * @brief Time uri-keyed table lookup over an already-built map.
 *
 * The hash is the uno, so this measures the intended consumer pattern for
 * resource tables (`unordered_map<uri, ...>`) with no registry lock involved.
 *
 * @param state Google Benchmark state
 */
void read_hash_map(benchmark::State& state) {
  const read_fixture& data = fixture();
  for (auto _ : state) {
    std::size_t checksum = 0;
    for (const uri handle : data.handles) {
      const auto found = data.table.find(handle);
      checksum += found != data.table.end() ? found->second : 0U;
    }
    benchmark::DoNotOptimize(checksum);
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                          static_cast<std::int64_t>(data.handles.size()));
}

/**
 * @brief Time registration of a never-seen URI.
 *
 * The shared benchmark body is used for both the single-threaded and the
 * multithreaded benchmark. Each timed iteration misses the registry fast path,
 * takes the owning shard's exclusive lock, copies the parsed components, and inserts
 * the new entry, so this measures the true write path. The per-thread pool is
 * pre-generated, and each thread reserves its own identifier block, so no two
 * threads (or repetitions) ever register the same text.
 *
 * @param state Google Benchmark state with a fixed iteration count
 */
void write_register_new(benchmark::State& state) {
  // Size the pool from the state rather than the configured constant: an
  // opt-in warmup phase may request more iterations than the measured run.
  const std::vector<std::string> pool = make_write_pool(static_cast<std::size_t>(state.max_iterations));
  std::size_t index = 0;
  for (auto _ : state) {
    uri registered = must_make_uri(pool[index]);
    benchmark::DoNotOptimize(registered);
    ++index;
  }
}

/**
 * @brief Single-threaded accessor read.
 *
 * @param state Google Benchmark state
 */
void BM_uri_accessors(benchmark::State& state) { read_accessors(state); }

/**
 * @brief Single-threaded owning-text read.
 *
 * @param state Google Benchmark state
 */
void BM_uri_to_string(benchmark::State& state) { read_to_string(state); }

/**
 * @brief Single-threaded registry lookup read.
 *
 * @param state Google Benchmark state
 */
void BM_uri_intern_lookup(benchmark::State& state) { read_intern_lookup(state); }

/**
 * @brief Single-threaded uri-keyed table lookup read.
 *
 * @param state Google Benchmark state
 */
void BM_uri_hash_map(benchmark::State& state) { read_hash_map(state); }

/**
 * @brief Single-threaded new-text registration write.
 *
 * @param state Google Benchmark state
 */
void BM_uri_register_new(benchmark::State& state) { write_register_new(state); }

/**
 * @brief Multithreaded accessor read.
 *
 * @param state Google Benchmark state
 */
void BM_uri_accessors_mt(benchmark::State& state) { read_accessors(state); }

/**
 * @brief Multithreaded registry lookup read.
 *
 * All threads take their shard's shared lock for the fixture entries, so the
 * result shows how the per-shard read-write locks scale shared reads.
 *
 * @param state Google Benchmark state
 */
void BM_uri_intern_lookup_mt(benchmark::State& state) { read_intern_lookup(state); }

/**
 * @brief Multithreaded uri-keyed table lookup read.
 *
 * The map is immutable while threads run, so concurrent finds are safe and the
 * benchmark shows the lock-free read ceiling of the consumer table pattern.
 *
 * @param state Google Benchmark state
 */
void BM_uri_hash_map_mt(benchmark::State& state) { read_hash_map(state); }

/**
 * @brief Multithreaded new-text registration write.
 *
 * Each thread registers its own never-seen text block, which forces the
 * owning shard's exclusive lock; the reported time shows how insertion
 * serializes when texts collide on a shard.
 *
 * @param state Google Benchmark state
 */
void BM_uri_register_new_mt(benchmark::State& state) { write_register_new(state); }

/**
 * @brief Multithreaded mixed read and write.
 *
 * Every iteration performs one registry lookup of already-interned text
 * followed by one new-text registration, so readers contend on the shared lock
 * while writers hold the exclusive lock. The ratio is one read and one write
 * per iteration, and `items_processed` counts both operations.
 *
 * @param state Google Benchmark state
 */
void BM_uri_mixed_read_write_mt(benchmark::State& state) {
  const read_fixture& data = fixture();
  const std::vector<std::string> pool = make_write_pool(static_cast<std::size_t>(state.max_iterations));
  std::size_t read_index = static_cast<std::size_t>(state.thread_index()) % data.texts.size();
  std::size_t write_index = 0;
  for (auto _ : state) {
    uri read_handle = must_make_uri(data.texts[read_index]);
    uri write_handle = must_make_uri(pool[write_index]);
    benchmark::DoNotOptimize(read_handle);
    benchmark::DoNotOptimize(write_handle);
    read_index = (read_index + 1) % data.texts.size();
    ++write_index;
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * 2);
}

} // namespace

// Single-threaded URI read paths and new-text registration. Reading an
// already-interned text exercises the owning shard's shared-lock fast path; writing
// new text exercises the exclusive registration path.
BENCHMARK(BM_uri_accessors);
BENCHMARK(BM_uri_to_string);
BENCHMARK(BM_uri_intern_lookup);
BENCHMARK(BM_uri_hash_map);
BENCHMARK(BM_uri_register_new)->Iterations(static_cast<benchmark::IterationCount>(k_write_iterations));

// Multithreaded sweeps with 1, 2, 4, and 8 threads. The read benchmarks show
// how the per-shard shared locks and the lock-free consumer table scale; the
// write and mixed benchmarks show how exclusive registration serializes.
BENCHMARK(BM_uri_accessors_mt)->ThreadRange(1, k_max_threads)->UseRealTime();
BENCHMARK(BM_uri_intern_lookup_mt)->ThreadRange(1, k_max_threads)->UseRealTime();
BENCHMARK(BM_uri_hash_map_mt)->ThreadRange(1, k_max_threads)->UseRealTime();
BENCHMARK(BM_uri_register_new_mt)
    ->Iterations(static_cast<benchmark::IterationCount>(k_write_iterations))
    ->ThreadRange(1, k_max_threads)
    ->UseRealTime();
BENCHMARK(BM_uri_mixed_read_write_mt)
    ->Iterations(static_cast<benchmark::IterationCount>(k_write_iterations))
    ->ThreadRange(1, k_max_threads)
    ->UseRealTime();

BENCHMARK_MAIN();
