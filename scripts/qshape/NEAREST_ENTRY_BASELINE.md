# Nearest-PQ multi-entry baseline (DiskANN)

This change adds an **opt-in nearest-entry baseline**. It does not rebuild the
Vamana graph, change on-disk data, use query history, or perform group-aware
entry selection. The normal --entry_mode medoid path is unchanged.

Implementation:
- scripts/qshape/generate_multi_entry_pool.py: random or PQ-code
  Hamming-diverse candidate IDs from a bounded sampled set.
- include/pq_flash_index.h and src/pq_flash_index.cpp: validated immutable
  candidate pool, per-query nearest candidate by in-memory PQ-LUT distance.
- include/percentile_stats.h: routing time, selected entry, candidate count.
- apps/search_disk_index.cpp: --entry_mode, --entry_pool_file and
  --entry_selection_csv.
- scripts/qshape/test_multi_entry_pool.py: generator unit tests.

The candidate pool contains at most 65536 distinct node IDs. It is read only
once, after loading the index. The entry scorer performs
O(pool_size * pq_chunks) float LUT additions per query and no additional
SSD I/O merely to select the entry. ID payload is 4*pool_size bytes. The
Hamming diversity generator is a heuristic, NOT K-means or a guarantee of good
nearest entry quality. nearest_pq deliberately rejects filtered searches.

## Build and test

Run in the existing DiskANN checkout:

~~~bash
git fetch origin feat/real-io-path-benchmark
git switch feat/real-io-path-benchmark
git pull --ff-only origin feat/real-io-path-benchmark
python3 -m pip install numpy
python3 scripts/qshape/test_multi_entry_pool.py
cmake -S . -B build-entry -DCMAKE_BUILD_TYPE=Release \
  -DDISKANN_IO_BENCH=ON -DDISKANN_ENABLE_GDS=OFF
cmake --build build-entry --target search_disk_index -j 16
./build-entry/apps/search_disk_index --help | grep -E 'entry_mode|entry_pool_file'
~~~

Normal repo build dependencies are required. The connected GitHub change
was not compiled on the user's SSD/GPU test host; run this first.

## Environment and entry pool generation

Replace the three absolute paths below with paths from your working previous
DiskANN search command; INDEX_PREFIX is a prefix, not the disk.index filename.

~~~bash
export INDEX_PREFIX=/absolute/path/to/index_prefix
export QUERY_FILE=/absolute/path/to/query.bin
export GT_FILE=/absolute/path/to/gt.bin
export OUT_DIR=/mnt/gds/cwd_test/entry_baseline
export BIN=./build-entry/apps/search_disk_index
mkdir -p "$OUT_DIR"
test -s "$INDEX_PREFIX"_pq_compressed.bin
test -s "$INDEX_PREFIX"_disk.index
test -s "$QUERY_FILE"
test -s "$GT_FILE"

python3 scripts/qshape/generate_multi_entry_pool.py \
  --index-prefix "$INDEX_PREFIX" --strategy random \
  --count 256 --sample-size 8192 --seed 42 \
  --output "$OUT_DIR/entry_pool_random256.txt"

python3 scripts/qshape/generate_multi_entry_pool.py \
  --index-prefix "$INDEX_PREFIX" --strategy diverse \
  --count 256 --sample-size 8192 --seed 42 \
  --output "$OUT_DIR/entry_pool_diverse256.txt"

wc -l "$OUT_DIR"/entry_pool_*.txt
~~~

Pool files are text files with one uint32 ID per line. Adjacent JSON files
capture source, random seed, pool size and sampling configuration. Both
strategies are deterministic for identical inputs and seeds.

## Three-mode benchmark and fresh node trace

Run the same query file, ground truth, index, search L, beam width W, cache,
thread count and backend for all three modes:

~~~bash
export DATA_TYPE=float DIST_FN=l2
export T=64 L=100 W=64 K=10 CACHE=100000

run_entry() {
  local tag="$1"; shift
  env DISKANN_NODE_TRACE_PATH="$OUT_DIR/$tag"_nodes.csv \
  "$BIN" --data_type "$DATA_TYPE" --dist_fn "$DIST_FN" \
    --index_path_prefix "$INDEX_PREFIX" --query_file "$QUERY_FILE" \
    --gt_file "$GT_FILE" --result_path "$OUT_DIR/$tag" \
    --num_threads "$T" --search_list "$L" --beamwidth "$W" \
    --recall_at "$K" --num_nodes_to_cache "$CACHE" \
    --io_backend libaio \
    --entry_selection_csv "$OUT_DIR/$tag"_entries.csv \
    --metrics_output "$OUT_DIR/$tag"_metrics.csv "$@" \
    > "$OUT_DIR/$tag".log 2>&1
}

run_entry medoid --entry_mode medoid
run_entry nearest_random256 --entry_mode nearest_pq \
  --entry_pool_file "$OUT_DIR/entry_pool_random256.txt"
run_entry nearest_diverse256 --entry_mode nearest_pq \
  --entry_pool_file "$OUT_DIR/entry_pool_diverse256.txt"

head "$OUT_DIR/nearest_diverse256_entries.csv"
grep -E 'QPS|Recall@|Nearest-PQ' "$OUT_DIR"/*.log
~~~

Initially smoke test with a small *matching* query/GT pair and T=1; then
run all 10K queries. Expect different top-K sets because the entry changes.
Compare recall at matched search parameters and preferably equal recall
by sweeping L/W.

CSV:
query_id,L,entry_id,entry_candidates,entry_selection_us,io_requests,
cache_hits,latency_us

Here io_requests is the QueryStats.n_ios *logical* node-read count, NOT
the number of distinct physical SSD commands. Selection timing measures
the candidate scoring loop, and excludes the shared PQ-LUT construction
and subsequent selected-entry distance recomputation.

## Must trace collection be rerun?

Yes for **nearest_random256** and **nearest_diverse256**, because entry selection
changes beam-search paths. The original medoid trace remains valid as a
reference if it used exactly the same index, cache, query set and L/W,
though a fresh medoid run with this build is recommended.

For path overlap, enable DISKANN_NODE_TRACE_PATH when using
DISKANN_IO_BENCH=ON. Original node events include ENTRY, EXPAND, CACHE_HIT,
IO_SUBMIT, and NEIGHBORS. Derive one new query_io_nodes.csv from IO_SUBMIT
for each entry scheme, preserving query_id; re-run Hypergraph Oracle on each.
Do NOT reuse the medoid per-query node sets as nearest-entry node sets.

Suggested uploads: three logs, entries.csv, metrics.csv, compressed
nodes.csv, entry pool text and JSON, environment/commit manifest. No index or
full PQ data need uploading.

Limitations: one starting node per query (not multi-start beam search),
unfiltered mode only; diversity selection is PQ-code-space heuristic and has
no guarantee of reduced SSD reads, recall, or latency.
