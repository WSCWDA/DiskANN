# LMR-MB: Locality-aware Multi-query Reactor feasibility benchmark

This standalone C++17/Linux research benchmark is located in the DiskANN fork's `LMR-MB` branch, under `experiments/lmr_mb`. No DiskANN search code is imported or modified.

## Scope and limitations

- This is a **synthetic data-dependent graph-I/O probe**, not an ANN index, not PipeANN or CatapultDB, and not a recall benchmark. It cannot prove a 2x QPS improvement over those systems.
- The command line mode `--engine openmp` is a **thread-per-query execution proxy** implemented with persistent `std::thread` workers and one live query per worker; it does **not** call the OpenMP API.
- `--engine reactor` permits multiple Query Contexts per worker and worker-local exact in-flight read sharing. Each worker has an independent Linux AIO context, queue and `--io-credit`; there is **no global SSD credit cap**.
- Approach follows the next-node ID embedded in each completed record and issues extra speculative pages according to `--approach-width`. Extra reads are classified unused **by construction**. This is a controlled model of wasted speculative reads, not a measured DiskANN candidate failure rate.
- Converge fetches a configurable set of preplanned page IDs, with a controlled shared prefix and private suffix. `--converge-width` controls per-query outstanding requests.
- `--scheduler locality` matches the worker's most recently admitted region signature against the bounded pending queue. The default signature is **perfect**; `--region-accuracy` injects noise. No real query embedding or region predictor is used. `--group-capacity` and `--max-wait-us` are parsed but not enforced in this MVP.
- `--sharing 1` enables **worker-local in-flight sharing** only. No cross-worker sharing or READY retention; no shared graph-candidate propagation.
- `--io-delay-us > 0` adds blocking delay plus `pread` and is debugging-only, **not async I/O measurement**. For real NVMe measurement use `--io-delay-us 0 --direct 1`.
- Reported per-query latency starts at **worker admission** rather than original arrival. The benchmark does not measure queueing delay or a real serving-system P99.

## Build and functional test

Prerequisites: Linux, C++17 compiler, CMake >= 3.16, pthread, Linux kernel AIO syscall support. No libaio development package is required.

From the repository root:

    git switch LMR-MB
    cmake -S experiments/lmr_mb -B build-lmr -DCMAKE_BUILD_TYPE=Release
    cmake --build build-lmr -j
    ctest --test-dir build-lmr --output-on-failure
    ./build-lmr/lmr_bench --help

Selftest creates and removes a temporary 4 MiB graph, runs two engines, and checks integrity, completion counts, and logical/physical I/O accounting.

## Prepare a dedicated test file

**WARNING:** `generate` **truncates/overwrites** its `--graph` target. Use a regular file on a test filesystem. NEVER point it at `/dev/nvme*`, a mounted block-device node, or valuable existing data.

    mkdir -p /mnt/gds/lmr_mb
    ./build-lmr/lmr_bench generate \
      --graph /mnt/gds/lmr_mb/graph.bin \
      --regions 1024 --nodes-per-region 4096

The command creates a **16 GiB** file containing deterministic 4096-byte records. Supply the same `--regions` and `--nodes-per-region` on all benchmark commands. The code uses 4096-byte aligned offsets and buffers with `O_DIRECT`.

## Minimal comparison (Zipf, MQ, Uniform)

The following commands use a **per-worker** I/O credit of 32. For a device-level QD comparison, you must measure real device QD separately.

    COMMON="--graph /mnt/gds/lmr_mb/graph.bin --regions 1024 --nodes-per-region 4096 --queries 10000 --threads 16 --contexts 8 --approach-depth 8 --approach-width 2 --converge-nodes 64 --converge-width 16 --shared-ratio 0.5 --io-credit 32 --direct 1 --seed 42 --out /mnt/gds/lmr_mb/results.csv"

    # One-query-per-worker proxy; no sharing
    ./build-lmr/lmr_bench bench $COMMON --engine openmp --scheduler fifo --sharing 0 --workload zipf --zipf-alpha 0.8

    # Multi-query reactor without sharing
    ./build-lmr/lmr_bench bench $COMMON --engine reactor --scheduler fifo --sharing 0 --workload zipf --zipf-alpha 0.8

    # Only locality dispatch
    ./build-lmr/lmr_bench bench $COMMON --engine reactor --scheduler locality --sharing 0 --workload zipf --zipf-alpha 0.8

    # LMR: locality dispatch + in-flight sharing
    ./build-lmr/lmr_bench bench $COMMON --engine reactor --scheduler locality --sharing 1 --workload zipf --zipf-alpha 0.8

    # Synthetic MQ4
    ./build-lmr/lmr_bench bench $COMMON --engine reactor --scheduler locality --sharing 1 --workload mq --task-size 4 --correlated 0.8

    # Synthetic low-locality reference
    ./build-lmr/lmr_bench bench $COMMON --engine reactor --scheduler locality --sharing 1 --workload uniform

## Sensitivity and fairness

Sweep `--contexts 1,2,4,8,16`, `--approach-width 1,2,4,8`, `--converge-width 4,8,16,32`, `--shared-ratio 0,0.25,0.50,0.75`, `--zipf-alpha 0,0.4,0.8,1.2,1.6`, and `--region-accuracy 1,0.9,0.75,0.5`. For every run use the same graph, generated query inputs, seed, query count and CPU placement. Repeat in randomized order on a quiet NVMe device, capturing `iostat -x 1` and peak RSS with `/usr/bin/time -v`.

The benchmark records `qps`, `mean_us`, `p99_us`, `logical_io`, `physical_io`, `inflight_hits`, and `speculative_unused`. Invariants:

    logical_io == physical_io + inflight_hits
    logical_io == approach_useful + converge_useful + speculative_unused

These invariants are checked at runtime. Real device reads must be measured independently; `physical_io` denotes successfully submitted user-level requests.

**Go/no-go:** A significant gain for synthetic strong-locality workloads, no large regression for Uniform, and bounded context/buffer usage justify trace replay and actual DiskANN integration. This benchmark **does not establish recall, true search-node savings, query-arrival waiting time, or 2x gains over real PipeANN/CatapultDB**.
