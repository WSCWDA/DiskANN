# LMR V2 MB-I prototype

Build independently: cmake -S experiments/lmr_mb/v2 -B build-lmr-v2 -DCMAKE_BUILD_TYPE=Release
Then cmake --build build-lmr-v2 -j and ctest --test-dir build-lmr-v2 --output-on-failure.

Stages: 0 singleton greedy/no sharing; 1 rolling multi-context greedy/no sharing; 2 rotating fair admission of I/O and share-before-credit; 3 bounded group dispatch; 4 explicit simultaneous-head consumer attachment; 5 demand/critical-path priority with periodic fair pass; 6 group-lifetime bounded LRU retention. Stages are cumulative. Stage 1 is a controlled proxy, not the original V1 binary. All stages use identical useful logical work and Approach width 1. V1 is unchanged.

Use existing V1 graph (matching regions/nodes-per-region). Example:
GRAPH=/mnt/gds/lmr_mb/graph.bin OUT=/mnt/gds/lmr_mb/v2_run bash experiments/lmr_mb/v2/run_matrix.sh

CREDIT is GLOBAL and statically partitioned among workers, not a dynamic shared credit pool. Default 512 matches V1's 16*32 nominal cap. READY is global payload MiB, partitioned among workers; allocator overhead and metadata are not included. RSS includes workload vectors and latency samples. Group admission is offline bounded-window, no arrival timestamps or hard waiting deadline; group waves may introduce tail idle time. batch_p99_us is time since batch start, not online request latency. mean_us/p99_us are admission-to-completion. Stage 5 priority is a heuristic, not a hard fairness guarantee. Stage 6 retains while group members remain, not a predictive admission policy. Group unique pages includes intra-query overlap; oracle is an unbounded group-local ideal, only meaningful for stages 3-6 and matched group assignments. Frontier hits are a subset of inflight hits, never add them twice. Logical = physical + inflight + READY. Group membership uses region signature and MQ task ID. No real ANN, candidate transfer, recall or PipeANN/CatapultDB comparison. Uniform uses shared ratio zero in matrix but accidental overlap remains possible. Accuracy sweeps in V1 generator can alter underlying workload RNG; use fixed accuracy for controlled comparisons.

Use iostat -x 1 and perf stat separately for device and CPU diagnosis. Do not interpret submission count as device NAND operations. No 2x claim until measured.
