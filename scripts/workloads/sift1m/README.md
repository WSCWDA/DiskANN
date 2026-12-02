# QShape / SIFT1M: five controlled query workloads

This module builds **five executable DiskANN query files** without altering the base vectors or graph index. It is a workload preparation tool, not a change to the search algorithm.

## Inputs and format

- `--query-file`: SIFT1M float32 binary matrix, little-endian `uint32 num_queries, uint32 dim, float32[num_queries,dim]`.
- `--gt-file`: DiskANN truthset, little-endian `uint32 num_queries, uint32 K, uint32 ids[num_queries,K], float32 distances[num_queries,K]`.
- Truthsets containing only IDs (or separate distance files) are **not supported**. Convert them to the combined DiskANN format first.
- Use existing index files unchanged. All generated query rows retain their **original vector values**; GT rows are permuted in exactly the same order. Do **not** remap base vector IDs.
- Dependencies: `numpy`, `scikit-learn`.

## Generate on SIFT1M

Set the actual dataset paths on your machine; the names below are examples, not discovered server paths.

```bash
python3 -m pip install numpy scikit-learn
export SIFT_QUERY=/mnt/gds/datasets/ANN/sift_1M/sift_query.fbin
export SIFT_GT=/mnt/gds/datasets/ANN/sift_1M/sift_groundtruth.bin
export WORKLOAD_DIR=/mnt/gds/datasets/ANN/sift_1M/qshape_workloads

python3 scripts/workloads/sift1m/generate.py \
  --query-file "$SIFT_QUERY" \
  --gt-file "$SIFT_GT" \
  --output-dir "$WORKLOAD_DIR" \
  --num-clusters 32 \
  --num-queries 10000 \
  --burst-size 64 \
  --zipf-theta 0.8 \
  --hot-ratio 0.7 \
  --seed 42

python3 scripts/workloads/sift1m/generate.py \
  --query-file "$SIFT_QUERY" \
  --gt-file "$SIFT_GT" \
  --output-dir "$WORKLOAD_DIR" --verify-only

python3 -m unittest discover -s scripts/workloads/sift1m -p 'test_*.py' -v
```

**Important:** Full-pool mode requires exactly 10,000 source rows by default. All five outputs contain exactly 10,000 requests. Use a fresh output directory (or explicitly use --overwrite on a dedicated directory).

| Workload | Construction |
| --- | --- |
| W1_original | Original full query set |
| W2_random_shuffled | Random permutation of all queries |
| W3_clustered_burst | Same IDs as W2, cluster bursts |
| W4_zipfian | Zipf quotas over all nonempty clusters, unique-first with balanced repeats only when capacity is exceeded |
| W5_phase_shifting | Four approximately balanced topic groups, each contributing 70% of its IDs to its own phase and distributing the remainder across other phases |

W5 phase lengths and realized hot fractions depend on cluster sizes; no IDs are repeated. W4 ranks are seeded random assignments; metadata records actual quotas, repeat ratio and maximum multiplicity. W4 is a controlled repeated-request workload, not a distinct-query-only benchmark.

Clustering is performed **offline to construct a controlled benchmark**. It is not counted as a free optimization available to an online query dispatcher.

## Files

```text
qshape_workloads/
  manifest.json
  cluster_labels.npy
  cluster_centroids.npy
  W1_original/
  W2_random_shuffled/
  W3_clustered_burst/
  W4_zipfian/
  W5_phase_shifting/
```

Each `W*` folder contains:

- `query.bin`: directly readable by `search_disk_index` with `--data_type float`.
- `groundtruth.bin`: directly readable DiskANN combined GT, in the identical new query order.
- `query_ids.npy`: mapping from each output row to its original query ID.
- `query_trace.csv`: dispatch position, original query ID, original cluster ID, phase ID.
- `metadata.json`: construction parameters.

The generator also saves `manifest.json` with source hashes and actual Zipf allocation. It validates every output query row, every GT ID/distance row, no duplicate query IDs except W4, and W2/W3 equal ID sets.

## Evaluate with QShape

```bash
WORKLOAD="$WORKLOAD_DIR/W3_clustered_burst"
./build-qshape/apps/search_disk_index \
  --data_type float --dist_fn l2 \
  --index_path_prefix "$INDEX_PREFIX" \
  --query_file "$WORKLOAD/query.bin" \
  --gt_file "$WORKLOAD/groundtruth.bin" \
  --result_path /tmp/qshape_sift1m_w3 \
  -K 10 -L 100 -T 64 -W 64 --num_nodes_to_cache 0 \
  --qshape-enable 1 --qshape-grouping original \
  --qshape-output-prefix /tmp/qshape_sift1m_w3
```

Use `--qshape-grouping original` to preserve the generated order when comparing W2 versus W3. Enabling QShape internal similarity grouping would confound that controlled comparison. Run the same workloads with sharing/retention enabled and disabled to measure actual incremental savings.

## Scope and caveats

- This creates **offline query sequences**. It does not simulate real arrival timestamps, queueing, or online burst arrivals.
- `--overwrite` is required for an already populated directory and recreates only workload subdirectories named `W*`; use a dedicated output directory.
- W1/W2/W3/W5 use identical query sets; W4 changes the request multiset. Report W4 separately with its repeat statistics.
- The synthetic unit tests validate file structure and mapping. Real SIFT1M index execution and I/O measurements must be performed on your benchmark machine.

## Visualize 10K workloads

```bash
python3 -m pip install matplotlib
python3 scripts/workloads/sift1m/visualize_workloads.py \
  --workload-dir "$WORKLOAD_DIR" \
  --window 64 \
  --out-dir "$WORKLOAD_DIR/figures"
```

Outputs PNG, PDF and SVG for workload_overview, temporal_locality,
same_cluster_probability, cluster_popularity and unique_query_ratio,
plus workload_statistics.csv. The script checks 10,000 rows per workload
and trace/ID alignment. Query position is not measured I/O arrival time.
Unique IDs do not imply distinct vector values. The visualization does not
measure page overlap or physical I/O savings.

## Two-level evaluation suite (recommended for paper)

The legacy five-workload generator remains unchanged. Use generate_two_level.py for the new suite:

```bash
python3 -m pip install numpy scikit-learn faiss-cpu
python3 scripts/workloads/sift1m/generate_two_level.py \
  --base-file "$SIFT_BASE" --query-file "$SIFT_QUERY" --gt-file "$SIFT_GT" \
  --output-dir "$WORKLOAD_DIR/two_level" --num-queries 10000 \
  --prototypes 2000 --alpha 0.05 --zipf-theta 0.8 --threads 16
```

Use the exact float32 base matrix in the original index ID order. The output directory must not exist. Standard/W1 is original; controlled/W2, W3, W5 preserve the original query multiset; W6_variant_uniform and W7_variant_zipf use the same 2000 randomly ranked prototypes, normalized Gaussian perturbations and shuffled order. Uniform uses five variants per prototype; Zipf reserves one per prototype and distributes remaining requests by Zipf quotas. Each variant workload checks vector uniqueness and computes exhaustive squared L2 GT using FAISS IndexFlatL2, with the original truthset K. No ANN index rebuild is needed. Exact search can be expensive and requires memory for the base matrix in FAISS. Synthetic perturbations are not claimed to be real semantic queries.

Add --include-repeat-control to emit legacy W4 as an auxiliary repeated-request control. Every workload has 10000 requests by default. parent_query_ids.npy identifies source prototypes; query_ids.npy identifies rows for variants, not original query IDs. request_cluster_ids.npy stores actual variant cluster predictions. The existing visualize_workloads.py is for the legacy flat five-workload layout only; do not use it on the new nested suite without adaptation. Manifest and metadata record vector uniqueness and parent multiplicity separately. GT roundtrip checks are not an independent validation of base/index identity; users must ensure that mapping.
