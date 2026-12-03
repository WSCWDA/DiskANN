# Beam-Prefix Locality Grouping (BPLG): development and evaluation guide

Status: experimental research implementation on branch QShape. **No production performance,
compilation or Recall result is asserted by this document.** The algorithm changes dispatch
order and optionally the graph-search entry; the existing reader-level I/O coordinator,
READY retention, graph index layout and graph construction are unchanged.

## 1. Design and source map

BPLG approximates search-path locality from the nearest PQ-ranked neighbors of a
candidate entry. Only candidate IDs and their actual aligned file regions are used:
no full-path I/O cost model or query-to-query distance matrix.

* Online grouping: include/qshape/beam_prefix_grouping.h
* Entry-neighborhood preload and DRAM-only PQ probe:
  include/pq_flash_index.h, src/pq_flash_index.cpp
* CLI and execution-order/entry binding: apps/search_disk_index.cpp
* Diagnostic first-hop beam / all node-read collection:
  include/qshape/baseline.h, src/pq_flash_index.cpp
* Offline leak-free permutations: scripts/qshape/beam_prefix_group.py
* Offline evaluation-only region replay: scripts/qshape/analyze_beam_prefix.py
* Unit tests: tests/qshape/test_beam_prefix_grouping.cpp and
  tests/qshape/test_beam_prefix.py

The online probe loads each candidate entry's actual adjacency list from the on-disk
Vamana graph **once per search process before timing the search loop**. Those I/Os
are counted as grouping preparation and are not repeated per query. The probe uses
existing in-memory PQ codes and aligned node-to-region mapping; it does not run a
separate disk traversal for every query. If the entry file is omitted, BPLG selects
among the index's original medoids. For a typical single-medoid index that means
all groups still start from the same original medoid. An optional entry file changes
the entry-selection behavior and MUST be evaluated at matched Recall separately.

BPLG splits queries by selected entry ID and, when an entry bucket is larger than
group_size, computes region appearance frequency over its short prefix signatures.
Each query chooses its most frequent present region as primary anchor; oversized
primary-anchor buckets may be split by secondary anchor. The resulting permutation is deterministic. BPLG also emits explicit group
boundaries, so its variable-length entry/anchor groups are kept intact by the
existing scheduler extension and group-level diagnostics. Each group has at most
group_size queries; there is no group completion barrier. Report actual hit and I/O statistics, not only region-overlap estimates.

## 2. Source and build (Ubuntu 20.04)

git clone --recursive https://github.com/WSCWDA/DiskANN.git
cd DiskANN
git checkout QShape
git submodule update --init --recursive

sudo apt-get update
sudo apt-get install -y cmake g++ make libaio-dev libboost-all-dev \
  libgoogle-perftools-dev libmkl-full-dev

cmake -S . -B build-qshape -DCMAKE_BUILD_TYPE=Release
cmake --build build-qshape --target search_disk_index -j 16

# Header-only grouping regression:
g++ -std=c++17 -O2 -pthread -Iinclude tests/qshape/test_beam_prefix_grouping.cpp \
  -o /tmp/test_beam_prefix_grouping
/tmp/test_beam_prefix_grouping

# No external Python packages required:
python3 -m unittest discover -s tests/qshape -p 'test_beam_prefix.py' -v

If your existing toolchain already builds search_disk_index, keep it: do not
unnecessarily replace the MKL/OpenMP configuration. CMake compilation and full
test-bench execution must be confirmed locally before reporting a completed result.

## 3. Dataset environment

Use the existing SIFT1M DiskANN index and its 10K ORIGINAL query set. Keep a
separate output directory for each run. Example:

export BIN=./build-qshape/apps/search_disk_index
export INDEX=/mnt/gds/datasets/ANN/sift_1M/index
export QUERIES=/mnt/gds/datasets/ANN/sift_1M/query.fbin
export GT=/mnt/gds/datasets/ANN/sift_1M/groundtruth.bin
export OUT=/mnt/gds/cwd_test/beam_prefix
mkdir -p "$OUT/trace" "$OUT/actual" "$OUT/online"

These INDEX/QUERIES/GT are placeholders: replace them with real verified files.
INDEX must be the index *prefix*, not necessarily the _disk.index filename.
Check the query count and alignment against the index before running.

Standard experiment settings: data_type=float, metric=l2, 10K queries,
L=100, W=64, K=10, num_nodes_to_cache=0, 64 query threads, 16 MiB READY budget.
For the initial diagnostic trace use a single query thread and no sharing or
retention. Use exactly one L per trace run.

## 4. A. Collect first-hop and actual node-read traces

"$BIN" \
  --data_type float --dist_fn l2 --index_path_prefix "$INDEX" \
  --result_path "$OUT/trace/results" \
  --query_file "$QUERIES" --gt_file "$GT" \
  --recall_at 10 --search_list 100 --beamwidth 64 \
  --num_threads 1 --num_nodes_to_cache 0 \
  --qshape-enable 1 \
  --qshape-grouping original \
  --qshape-sharing off --qshape-retention none \
  --qshape-beam-trace 1 --qshape-beam-prefix-limit 16 \
  --qshape-output-prefix "$OUT/trace/diagnostic"

New files for L100 (run0):
  diagnostic_L100_run0_beam_meta.csv
    query_id,entry_id,prefix_captured,prefix_count,read_count
  diagnostic_L100_run0_beam_prefix.csv
    query_id,entry_id,rank,node_id,offset,length,pq_distance
  diagnostic_L100_run0_beam_reads.csv
    query_id,round_id,rank,node_id,offset,length

The candidate prefix is captured **after the first beam iteration has finished**,
and contains the nearest *unexpanded* queue items in PQ distance order. The first
iteration may already have generated a disk read. This trace is for RESEARCH
DIAGNOSTICS ONLY, not a free online predictor. The online BPLG feature uses its
independently preloaded entry neighborhood instead; the two definitions are not
identical and should be compared experimentally.

Node-read records correspond to graph-node AlignedRead requests assembled by the
search layer (before reader-level sharing). They are not NVMe device command traces,
do not include separate full-precision reorder reads, and do not imply that all
recorded reads physically reached the SSD. Disable full-precision reordering for
this baseline, or extend the trace separately.

## 5. B. Build offline orders without future-access leakage

python3 scripts/qshape/beam_prefix_group.py \
  --meta "$OUT/trace/diagnostic_L100_run0_beam_meta.csv" \
  --prefix "$OUT/trace/diagnostic_L100_run0_beam_prefix.csv" \
  --out "$OUT/offline" \
  --width 4 --group-size 256 --two-anchors

The order generator reads ONLY the first-hop prefix and entry metadata.
It MUST NOT load beam_reads.csv or any completed-search data, including for the
region-anchor frequency calculation.

Generated files:
  offline/original/order.txt
  offline/random/order.txt
  offline/entry/order.txt
  offline/node-prefix/order.txt
  offline/region-prefix/order.txt
  offline/region-anchor/order.txt
  offline/summary.csv

Each order.txt contains one original query ID per line, exactly once. It can be
supplied directly to the existing QShape oracle-permutation mode.

WARNING: this is an **offline profile-guided feasibility experiment**. It assumes
all queries have already been traced in an earlier run. Its preparation cost and
profiling I/O cannot be ignored when comparing with a deployed online algorithm.

## 6. C. Analyze overlap and approximate bounded caching

python3 scripts/qshape/analyze_beam_prefix.py \
  --meta "$OUT/trace/diagnostic_L100_run0_beam_meta.csv" \
  --prefix "$OUT/trace/diagnostic_L100_run0_beam_prefix.csv" \
  --reads "$OUT/trace/diagnostic_L100_run0_beam_reads.csv" \
  --orders "$OUT/offline" \
  --width 4 --group-size 256 --window 64 --ready-mib 16 \
  --pairs 20000 --seed 42 \
  --out "$OUT/beam_analysis.csv"

Outputs:
  beam_analysis.csv: ideal group/window set-union potential, simulated LRU hit/miss
  beam_analysis_correlation.csv: within-entry prefix vs subsequent tail overlap

The tail-overlap analysis excludes both queries' signature regions to prevent
a trivial circular correlation. The simulation interleaves one request from each
of up to 64 active queries in round-robin order and uses a byte-bounded LRU:
this is NOT an in-flight-sharing simulator and does NOT predict physical timings,
READY TTL, frequency-gated admission, or exact search throughput.

A stronger baseline for publication uses a held-out workload to construct
signatures, a separate workload for evaluation, and bootstrapped confidence
intervals rather than treating all correlated query pairs as independent.

## 7. D. Actual SSD I/O and performance: reorder-only comparison

First run ORIGINAL, then repeat with a generated permutation; keep identical
index, query vectors, original ground truth, L, W, cache and thread count.
Example for the region-anchor order:

"$BIN" \
  --data_type float --dist_fn l2 --index_path_prefix "$INDEX" \
  --result_path "$OUT/actual/results" \
  --query_file "$QUERIES" --gt_file "$GT" \
  --recall_at 10 --search_list 100 --beamwidth 64 \
  --num_threads 64 --num_nodes_to_cache 0 \
  --qshape-enable 1 --qshape-grouping oracle \
  --qshape-oracle-file "$OUT/offline/region-anchor/order.txt" \
  --qshape-group-size 256 --qshape-scheduler reorder \
  --qshape-sharing inflight --qshape-inflight-budget 67108864 \
  --qshape-retention frequency --qshape-frequency-mode cms \
  --qshape-frequency-budget 524288 --qshape-ready-budget 16777216 \
  --qshape-output-prefix "$OUT/actual/region_anchor"

Run original and similarity baselines with the SAME reader configuration.
Run five paired repetitions, alternating policies, collecting Recall,
submitted_reads, logical_node_reads, READY hits, cross-query hits, QPS and
P99. The offline prefix collection must NOT be charged as zero runtime cost
when claiming an online system speedup.

## 8. E. Online BPLG (no prior query traces)

The online policy uses the current query set and resident PQ codes. A candidate
entry's neighborhood is preloaded once, not fetched for every query. For single
index medoid:

"$BIN" \
  --data_type float --dist_fn l2 --index_path_prefix "$INDEX" \
  --result_path "$OUT/online/results" \
  --query_file "$QUERIES" --gt_file "$GT" \
  --recall_at 10 --search_list 100 --beamwidth 64 \
  --num_threads 64 --num_nodes_to_cache 0 \
  --qshape-enable 1 --qshape-grouping bplg \
  --qshape-prefix-width 4 --qshape-group-size 256 \
  --qshape-second-anchor 1 \
  --qshape-sharing inflight --qshape-inflight-budget 67108864 \
  --qshape-retention frequency --qshape-frequency-mode cms \
  --qshape-frequency-budget 524288 --qshape-ready-budget 16777216 \
  --qshape-output-prefix "$OUT/online/bplg"

The online BPLG run also writes *_beam_entries.csv (query ID, chosen entry ID,\nexecution position and group ID) and *_beam_options.csv. These are the evidence\nneeded to separate entry re-selection from pure query reordering.\n\nThe existing grouping CSV includes the ENTIRE preparation phase (entry-neighborhood
preload, PQ probes, anchor grouping). Compare e2e_qps, not just search-loop QPS.

Optional multi-entry experiment:
  --qshape-entry-file /path/to/verified_vamana_entry_ids.txt

The entry file is whitespace-separated uint32 Vamana graph node IDs, one per line.
Valid IDs are [0, num_points); maximum 4096 unique entries. The query picks
the closest candidate using in-memory PQ approximations and starts the original
Beam Search from that node. **This changes the actual search path and may alter
Recall.** Do not use raw dataset row IDs as index node IDs unless you have
validated their correspondence in the built index. Do not compare a multi-entry
policy with a default-medoid policy at unequal Recall. Filtered search is
deliberately unsupported with the new BPLG entry override.

For a default single-medoid index, omitting entry-file produces ONE entry
bucket, though region-anchor grouping can create multiple query groups.
Multiple group entry points are not guaranteed by the algorithm or input.

## 9. Mandatory validation / ablation matrix

A0: original order, default index entry, sharing OFF, retention NONE.
A1: similarity order, default entry, sharing OFF, retention NONE.
A2: BPLG without entry file, sharing OFF, retention NONE.
A3: same three policies with sharing ON, retention NONE.
A4: same three policies with sharing OFF, retention ON.
A5: same three policies with sharing ON, retention ON.
A6: optional entry-file BPLG versus same entry choices without grouping,
    at matched Recall, holding entry table and extra memory fixed.

Run prefix width b={1,2,4,8,16}; group size={32,64,128,256};
threads={16,64}; READY={4,16,64} MiB. Start SIFT1M before 100M/1B.

RQ1: Does prefix similarity predict *future* region overlap, after
     excluding the prefix itself?
RQ2: Do grouped queries actually reduce submitted reads, not merely logical
     set cardinality? Does READY/In-flight accounting explain the gain?
RQ3: Is net e2e_qps improved after preparation, including extra one-time
     entry I/O and memory?
RQ4: Does changing entry reduce search hops but degrade recall/reuse?

Report prefetch/setup bytes, CPU preprocessing, full peak extra memory,
logical reads, submitted reads, Recall, search-QPS, end-to-end-QPS, P99,
and per-query tail overlap. Disable diagnostics for timing runs.

## 10. Go / no-go criteria

* C++ and Python tests compile/run successfully.
* The generated permutation is bijective over [0,N).
* For no entry file and unchanged medoid selection, per-query IDs/distance
  outputs and Recall agree with original DiskANN (within floating tolerance).
* With new entries, measure and preserve equal Recall rather than asserting it.
* Prefix overlap has positive predictive power for **subsequent** reads.
* BPLG beats original and similarity grouping in submitted reads AND e2e
  performance; otherwise keep existing QShape grouping and drop BPLG.
* There must be no new SSD I/O per QUERY solely for BPLG preparation.
* Memory includes auxiliary metadata/PQ scratch, not only READY payload.

The first-hop trace is an evaluation oracle for discovering patterns; it is
NOT the same as the online one-hop PQ-neighborhood predictor. This distinction
must be made explicit in the paper.
