#!/usr/bin/env python3
"""Deterministic DiskANN nearest-PQ entry pool generation without rebuilding the index.

Reads <index_prefix>_pq_compressed.bin (uint32 rows, uint32 chunks, then uint8
codes). Output: newline-delimited uint32 node IDs for --entry_pool_file.
The 'diverse' strategy maximizes minimum PQ-code Hamming distance within a
fixed random sample; this is a diversity heuristic, NOT nearest-neighbor search.
"""
import argparse
import json
import random
import struct
from pathlib import Path

import numpy as np


def build_pool(pq_file, count, sample_size, seed, strategy, included=()):
    pq_file = Path(pq_file)
    with pq_file.open("rb") as handle:
        header = handle.read(8)
    if len(header) != 8:
        raise ValueError("PQ file is missing the 8-byte DiskANN header")
    n, chunks = struct.unpack("<II", header)
    if not n or not chunks or chunks > 256:
        raise ValueError(f"Invalid PQ dimensions: n={n} chunks={chunks}")
    if pq_file.stat().st_size != 8 + n * chunks:
        raise ValueError("PQ file size differs from 8 + n * chunks")
    if not 1 <= count <= min(sample_size, n, 65536):
        raise ValueError("Require 1 <= count <= sample_size <= n, count <= 65536")
    if not 1 <= sample_size <= n:
        raise ValueError("Invalid sample_size")
    if len(set(included)) != len(included) or len(included) > count:
        raise ValueError("Included IDs must be unique and fit in count")
    if any(v < 0 or v >= n for v in included):
        raise ValueError("Included ID is out of range")

    rng = random.Random(seed)
    candidates = list(dict.fromkeys(list(included) + rng.sample(range(n), sample_size)))
    if len(candidates) < count:
        raise ValueError("Insufficient distinct sampled candidates")

    if strategy == "random":
        return candidates[:count], n, chunks

    data = np.memmap(str(pq_file), dtype=np.uint8, mode="r",
                     offset=8, shape=(n, chunks))
    sample = np.asarray(data[candidates])
    chosen = list(range(len(included))) if included else [0]
    selected = np.zeros(len(candidates), dtype=bool)
    selected[chosen] = True
    best_dist = np.full(len(candidates), chunks + 1, dtype=np.int32)
    for idx in chosen:
        best_dist = np.minimum(
            best_dist, np.count_nonzero(sample != sample[idx], axis=1))
    best_dist[selected] = -1
    while len(chosen) < count:
        next_idx = int(np.argmax(best_dist))
        chosen.append(next_idx)
        selected[next_idx] = True
        best_dist = np.minimum(
            best_dist, np.count_nonzero(sample != sample[next_idx], axis=1))
        best_dist[selected] = -1
    return [candidates[i] for i in chosen], n, chunks


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--index-prefix", required=True,
                   help="DiskANN index prefix, not the _disk.index filename")
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--count", type=int, default=256)
    p.add_argument("--sample-size", type=int, default=8192)
    p.add_argument("--seed", type=int, default=42)
    p.add_argument("--strategy", choices=("random", "diverse"),
                   default="diverse")
    p.add_argument("--include-node", type=int, action="append", default=[])
    a = p.parse_args()
    pq_file = Path(a.index_prefix + "_pq_compressed.bin")
    ids, n, chunks = build_pool(pq_file, a.count, a.sample_size,
                                a.seed, a.strategy, a.include_node)
    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_text("".join(str(node) + "\n" for node in ids))
    meta = {
        "source_pq_file": str(pq_file),
        "pq_file_size_bytes": pq_file.stat().st_size,
        "num_points": n,
        "pq_chunks": chunks,
        "strategy": a.strategy,
        "count": len(ids),
        "sample_size": a.sample_size,
        "seed": a.seed,
        "include_node": a.include_node,
        "pool_file": str(a.output)
    }
    Path(str(a.output) + ".json").write_text(
        json.dumps(meta, indent=2) + "\n")
    print(json.dumps(meta, indent=2))


if __name__ == "__main__":
    main()
