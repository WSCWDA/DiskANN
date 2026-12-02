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
  --active-clusters 8 \
  --per-cluster 128 \
  --burst-size 64 \
  --zipf-theta 0.8 \
  --phase-length 128 \
  --hot-ratio 0.8 \
  --seed 42

python3 scripts/workloads/sift1m/generate.py \
  --query-file "$SIFT_QUERY" \
  --gt-file "$SIFT_GT" \
  --output-dir "$WORKLOAD_DIR" --verify-only

python3 -m unittest discover -s scripts/workloads/sift1m -p 'test_*.py' -v
```

**Important:** The generator selects the 8 largest of the 32 query clusters. If any cluster contains fewer than 128 distinct queries, the generator refuses the configuration. Lower `--per-cluster` or change the number of clusters; it does not silently repeat queries. W5 also refuses a phase length that exceeds the combined unique-query capacity.

## Five workloads

| Workload | Construction | Isolates |
| --- | --- | --- |
| W1_original | Entire original SIFT1M query set, unchanged order | Standard benchmark |
| W2_clustered_random | 8 selected query clusters × 128 distinct queries, then random shuffle | Spatial concentration without temporal grouping |
| W3_clustered_burst | **The exact same query IDs as W2**, round-robin bursts by cluster | Temporal query ordering |
| W4_zipfian | Same active clusters; 1024 distinct queries selected with Zipf rank weights, shuffled | Frequency-skewed topic distribution |
| W5_phase_shifting | 5 × 128 distinct queries; rotate the two dominant clusters, return to the first hot pair | Nonstationary hot-set |

W4 performs **capacity-capped proportional allocation**: if a hot cluster lacks enough distinct query vectors, its unsatisfied share is redistributed. Actual cluster counts appear in `manifest.json`; they can differ from ideal Zipf counts. W5 samples unique query IDs across **all** phases, not merely within each phase.

Clustering is performed **offline to construct a controlled benchmark**. It is not counted as a free optimization available to an online query dispatcher.

## Files

```text
qshape_workloads/
  manifest.json
  cluster_labels.npy
  cluster_centroids.npy
  W1_original/
  W2_clustered_random/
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

The generator also saves `manifest.json` with source hashes and actual Zipf allocation. It validates every output query row, every GT ID/distance row, no duplicate query IDs, and W2/W3 equal ID sets.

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
- W1 has the full original query count; W2–W5 have controlled smaller counts. Compare W2 versus W3 directly, but avoid comparing W1 total throughput against W2 as if they were equivalent query sets.
- The synthetic unit tests validate file structure and mapping. Real SIFT1M index execution and I/O measurements must be performed on your benchmark machine.
