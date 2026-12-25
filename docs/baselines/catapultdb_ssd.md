# CatapultDB-SSD (C++ reproduction)

Status: **source integrated; build, recall, and SSD performance are NOT yet verified**.

This implementation ports the publicly released C++ Catapult entry-routing
mechanism from `sacs-epfl/catapulted-diskann` (`cpp_main`,
commit `c1dbaecce5e7e02d02ad1493660c8048d965005d`) into the true
SSD-resident `PQFlashIndex::cached_beam_search()` path of this fork.
Original algorithm and code are attributed to their authors. The derived
`hash_start` sources retain the MIT license context.

## Scope

- Gaussian random-hyperplane LSH (fixed seed, default 42).
- A bounded **per-signature LRU** history, shared across search threads,
  with readers/writers protected by `std::shared_mutex`.
- Multistart beam search: original DiskANN medoid **plus** the historical
  Top-1 nodes in the matching LSH bucket; invalid/frozen IDs are rejected.
- Initial distances are evaluated against **DRAM-resident PQ codes**.
  This is an SSD-specific adaptation of the authors' C++ `Index::search()`
  implementation (which uses its own in-memory distance store).
- After an unfiltered query finishes, its actual returned Top-1 node is
  inserted into the shared bucket; repeated node IDs refresh LRU recency.
- Graph/vectors remain on SSD. No index rebuild or index-layout change.
  Existing Linux `AlignedFileReader` and asynchronous request pipeline
  remain unchanged.
- `medoid`, `nearest_pq`, and `catapult` modes coexist in the same
  binary. Filtered SSD searches retain their existing behavior; the
  Catapult bucket is deliberately bypassed when a filter is active.
- History is cleared and LSH reseeded between distinct search-list `L`
  experiments to prevent leakage.

## Build

The build is expected to follow the current fork's existing CMake setup:

```bash
git fetch origin
git switch feat/catapult
cmake -S . -B build-catapult -DCMAKE_BUILD_TYPE=Release
cmake --build build-catapult --parallel 16
ctest --test-dir build-catapult --output-on-failure
```

The tests are in `tests/catapult_store_tests.cpp`; test support depends
on how the project's `tests` subdirectory is enabled. A successful
compile, a test report, and real device I/O measurements are required
before the reproduction should be claimed as validated.

## SSD benchmark examples

Provide prebuilt DiskANN SSD index and actual query files. The commands
below match `apps/search_disk_index.cpp` in this branch.

```bash
export SEARCH_BIN=./build-catapult/apps/search_disk_index
export INDEX_PREFIX=/path/to/prebuilt/index_prefix
export QUERY_FILE=/path/to/queries.bin
export GT_FILE=/path/to/truth.bin
mkdir -p /tmp/catapultdb-ssd

# Baseline: original fixed DiskANN entry.
"$SEARCH_BIN" --data_type float --dist_fn l2 \
  --index_path_prefix "$INDEX_PREFIX" \
  --query_file "$QUERY_FILE" --gt_file "$GT_FILE" \
  --result_path /tmp/catapultdb-ssd/medoid \
  --recall_at 10 --search_list 100 --beamwidth 64 \
  --num_threads 64 --num_nodes_to_cache 0 \
  --entry_mode medoid

# Catapult: same index, query sequence and I/O configuration.
"$SEARCH_BIN" --data_type float --dist_fn l2 \
  --index_path_prefix "$INDEX_PREFIX" \
  --query_file "$QUERY_FILE" --gt_file "$GT_FILE" \
  --result_path /tmp/catapultdb-ssd/catapult \
  --recall_at 10 --search_list 100 --beamwidth 64 \
  --num_threads 64 --num_nodes_to_cache 0 \
  --entry_mode catapult \
  --catapult_planes 8 --catapult_bucket_capacity 40 --catapult_seed 42 \
  --entry_selection_csv /tmp/catapultdb-ssd/catapult_entries.csv
```

For **strict chronological query replay**, use `--num_threads 1
--catapult_ordered`. With multiple OpenMP workers, queries are assigned
dynamically; history is thread-safe but the exact online update order
is intentionally **not deterministic**. `--catapult_ordered` rejects
multi-threaded runs; it does not force an asynchronous online service
to execute in source-file order.

## Critical evaluation controls

1. Keep the Vamana graph, PQ codes, full-precision data, SSD and OS I/O
   path, cache budget, `K/L/W/T`, and index layout identical.
2. Report **Recall@K, QPS, P99/P99.9 latency, I/O requests/query,
   I/O bytes/query**, and the history candidate count.
3. Run original chronological TripClick, a shuffled control, and
   MQ-RAG independently. Each run must start with an empty bucket
   history; never feed test labels/ground truth into the history.
4. The LSH distribution uses the upstream C++ RNG; the chosen
   `--catapult_planes`/`--catapult_bucket_capacity` defaults are
   experimental parameters, not a claim that all published experiments
   used these values.
5. For fair `T>1` tests, historical entries are determined by actual
   completion order, not necessarily original query-file order.
6. **This is a research reproduction of the published C++ mechanism
   adapted to SSD**, not a bit-identical reproduction of the paper's
   Rust benchmark or its memory-based timings.

## Core code map

- `include/hash_start/`, `src/hash_start/`: adapted upstream LSH,
  LRU buckets, and lock-protected concurrent history.
- `include/pq_flash_index.h`: `configure_catapult()` and runtime state.
- `src/pq_flash_index.cpp`: hash/query lookup, medoid+history seeds,
  and post-search Top-1 update.
- `apps/search_disk_index.cpp`: `--entry_mode catapult` and parameters.
- `tests/catapult_store_tests.cpp`: LSH determinism and bucket tests.

## Required validation

- Build full C++ binaries and run unit tests with ASan/TSan where possible.
- Verify that Catapult entry seeds use existing PQ codes without extra
  SSD reads and that result IDs are valid.
- Compare single-thread chronological behavior with a known upstream
  C++ or Rust reference on the **same** small graph and RNG hyperplanes.
- Check equal-recall throughput and actual NVMe I/O metrics on SIFT1M
  and TripClick, then scale to larger datasets. No performance gain is
  claimed by this implementation alone.
