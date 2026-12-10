# Strict-capacity Hypergraph Oracle

Run on the offline analysis branch only. No index build or C++ changes required.
Install the Mt-KaHyPar Python binding in a supported Python environment:

    python -m pip install mtkahypar
    python scripts/qshape/test_oracle_hypergraph.py -v
    python scripts/qshape/test_oracle_query_grouping.py -v

The backend integration test must pass (not skip) before full experiments.
Record the installed version; the adapter uses the Context/Hypergraph Python API.
Use one thread for more reproducible results; parallel execution and time-limited
refinement can vary. The solver itself has no enforced wall-clock timeout.

    python -u scripts/qshape/run_hypergraph_oracle.py --input /mnt/gds/cwd_test/node_trace/group/cache/query_io_nodes.csv --output-dir /mnt/gds/cwd_test/node_trace/group/cache/hypergraph_b64 --group-size 64 --num-restarts 5 --seed 42 --threads 1 --ls-rounds 5 --ls-seconds 60 --require-dense-ids

Output directory must not already exist. Start with one restart and the fixture
scripts/qshape/testdata/oracle_query_nodes_example.csv (group size 3).
The original CSV loader requires nonempty node sets and dense IDs for runtime
export. Do not silently drop zero-I/O queries; extend the loader before using
traces containing them.

Each query is a unit-weight vertex. Each distinct node defines a hyperedge.
Singletons are removed; identical edges are merged with multiplicity weights.
KM1 plus the original unique node count equals the group-union objective.
The backend uses 3% balance tolerance, followed by minimum-delta moves to
exact capacities (full groups and one remainder). Repair may increase cost.
Refinement accepts only strictly improving swaps, including unequal-size groups.
Original, greedy, greedy-refined, repaired hypergraph and refined hypergraph
candidates compete on the same independently recomputed objective.
The best candidate is copied to best_known. No global optimality claim.

summary.csv records candidate costs, KM1, reuse, reduction, analytical bound,
elapsed stage time, raw hypergraph cost, repair moves and refinement stop reason.
config.json records input SHA256, solver version, seeds and graph statistics.
Each candidate exports query_groups.csv and, with dense IDs, order.txt.
Upload the entire output directory and original compressed CSV for analysis.
Node-level reuse is not measured physical SSD read reduction.
