# Offline Oracle Query Grouping for QShape

The tool groups queries using complete query-node access sets, minimizing the sum of within-group unique node counts. This is an **offline node-reuse potential** measurement, not a measured reduction in SSD commands.

## Files

- scripts/qshape/oracle_query_grouping.py: Python 3.10+ standalone grouping CLI.
- scripts/qshape/test_oracle_query_grouping.py: correctness tests.

No DiskANN binary or built index is needed for offline grouping. Optional exact CP-SAT requires `pip install ortools`.

## Input CSV

Required columns: query_id,node_count,node_ids.

```csv
query_id,node_count,node_ids
0,3,"1 2 3"
1,3,"4 5 6"
2,3,"1 2 7"
3,3,"4 5 8"
4,3,"1 3 7"
5,3,"4 6 8"
```

node_ids supports whitespace, semicolon or CSV-quoted comma separated numbers, or bracketed integer lists like "[1,2,3]". Nonnegative integers only.

By default node_count must equal either the raw parsed count or distinct node count. Choose --count-mode raw/unique for strict interpretation. Within-query duplicate node IDs are removed from the optimization input and counted in validation.json.

--sample-size N uses the *first* N CSV records, not random sampling. Query IDs may be non-contiguous for offline analysis. QShape-compatible order.txt requires IDs exactly 0..N-1; enforce with --require-dense-ids.

## Installation and smoke test

From the repository root:

```bash
python3 --version
python3 -m unittest scripts/qshape/test_oracle_query_grouping.py -v
```

Save the six-query CSV above to /tmp/query_nodes_example.csv and execute:

```bash
python3 scripts/qshape/oracle_query_grouping.py   --input /tmp/query_nodes_example.csv   --output-dir /tmp/oracle_example   --group-size 3   --algorithm all   --require-dense-ids
cat /tmp/oracle_example/summary.csv
```

Expected: original group-unique cost 14; greedy/Jaccard cost 8; analytic lower bound 8; optimized reuse ratio 55.56%.

## Full query run

```bash
python3 scripts/qshape/oracle_query_grouping.py   --input /absolute/path/to/query_nodes.csv   --output-dir /absolute/path/to/oracle_b64   --group-size 64   --algorithm all   --require-dense-ids   --seed 42   --ls-rounds 20   --max-time 300
```

For a single method, use --algorithm greedy-ls (or original/random/jaccard/greedy). The optional solver:

```bash
python3 -m pip install ortools
python3 scripts/qshape/oracle_query_grouping.py   --input /absolute/path/to/query_nodes.csv   --sample-size 32 --group-size 8 --algorithm exact   --output-dir /absolute/path/to/oracle_exact_32
```

Exact limits to 64 queries. Status FEASIBLE does NOT prove global optimality; OPTIMAL does.

## Outputs

Root:
- summary.csv: algorithm, objective, ideal reuse rate, improvement versus original, lower bound, elapsed time.
- config.json: arguments.
- validation.json: input duplicates, global unique node count, analytical bound, best known cost.

Each algorithm:
- query_groups.csv: query ID, original CSV position, group ID, position within group.
- grouped_query_order.csv: dispatch position, query ID and group fields.
- group_stats.csv: per-group unique node and redundancy counts.
- optimization_trace.csv: local search objective history (empty for other algorithms).
- summary.json.
- order.txt: one query ID per line, when --require-dense-ids is provided.

Best-known grouping is the run with minimum group_unique_nodes, not necessarily the first heuristic. To compare multiple runs use a common input and group-size.

## QShape search integration

Existing scripts/qshape/grouping_characterization.py uses runtime flags --qshape-grouping oracle and --qshape-oracle-file. Run grouping on **all** queries and enable --require-dense-ids. Add these to the otherwise working search_disk_index invocation:

```bash
--qshape-grouping oracle --qshape-oracle-file /absolute/path/to/oracle_b64/greedy-ls/order.txt --qshape-group-size 64
```

Use the same query vectors, query IDs, index and search parameters as the original trace. Full-trace Oracle grouping is NOT an online deployable scheduler. Confirm Recall@K and result IDs are unchanged before interpreting I/O and QPS.

## What to upload

For offline optimization review, compress:
- oracle_b64/config.json
- oracle_b64/validation.json
- oracle_b64/summary.csv
- oracle_b64/original/group_stats.csv
- oracle_b64/greedy/group_stats.csv
- oracle_b64/greedy-ls/group_stats.csv
- oracle_b64/greedy-ls/grouped_query_order.csv
- oracle_b64/greedy-ls/optimization_trace.csv

For independent recomputation or alternative algorithms also upload query_nodes.csv (can be compressed; it may be large).

For end-to-end QShape review also upload both original and Oracle search logs, per-query summary CSVs, Recall@K and SSD-read statistics, and the order.txt actually used. No need to upload full built indexes or giant query/groundtruth binaries for routine analysis.

```bash
tar -czf oracle_b64_results.tar.gz -C /absolute/path/to oracle_b64
```

## Scope and limitations

Implemented: Original, Random, seed-Jaccard, marginal-overlap Greedy, swap Local Search, optional exact CP-SAT. Hypergraph partitioning and region-level optimization are not implemented yet. These methods operate on distinct node IDs and do not model access time, cache residency, same-sector accesses, or physical SSD I/O. Greedy/Jaccard can become quadratic in query count; benchmark runtime before wide sweeps.
