#!/usr/bin/env python3
"""Analyze beam-prefix predictability and replay grouped queries.

Full search traces are used for EVALUATION ONLY, not by the grouping generator.
The round-robin replay is a scheduling approximation, not a device-timing model.
"""
import argparse
import csv
import random
import statistics
from collections import OrderedDict, defaultdict
from pathlib import Path

from beam_prefix_group import load_trace


def load_reads(path, n):
    reads = [[] for _ in range(n)]
    with path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            q, off, length = int(row["query_id"]), int(row["offset"]), int(row["length"])
            if q < 0 or q >= n or length <= 0:
                raise ValueError(f"invalid read row for query {q}")
            reads[q].append((off, length))
    return reads


def jaccard(a, b):
    union = len(a | b)
    return len(a & b) / union if union else 0.0


def group_potential(order, regions, size):
    total, unique = 0, 0
    for start in range(0, len(order), size):
        chunk = order[start:start + size]
        sets = [set(regions[q]) for q in chunk]
        total += sum(len(s) for s in sets)
        unique += len(set().union(*sets))
    return total, unique, (1 - unique / total if total else 0.0)


def lru_interleaved_replay(order, reads, slots, budget):
    """Round-robin reads with at most slots active queries; no timestamp prediction."""
    if slots < 1 or budget < 1:
        raise ValueError("slots and budget must be positive")
    from collections import deque
    pending = iter(order)
    active = deque()
    def add_query():
        try:
            active.append((next(pending), 0))
            return True
        except StopIteration:
            return False
    for _ in range(slots):
        if not add_query():
            break
    lru = OrderedDict()
    bytes_used = hits = cross_query_hits = misses = 0
    while active:
        q, idx = active.popleft()
        if idx >= len(reads[q]):
            add_query()
            continue
        region = reads[q][idx]
        size = region[1]
        if region in lru:
            hits += 1
            previous_query = lru.pop(region)
            cross_query_hits += previous_query != q
            lru[region] = q
        else:
            misses += 1
            if size <= budget:
                while bytes_used + size > budget:
                    old, _ = lru.popitem(last=False)
                    bytes_used -= old[1]
                lru[region] = q
                bytes_used += size
        active.append((q, idx + 1))
    return {"simulated_misses": misses, "simulated_hits": hits,
            "simulated_cross_query_hits": cross_query_hits,
            "simulated_hit_rate": hits / (hits + misses) if hits + misses else 0}


def read_order(path, n):
    with path.open() as fh:
        order = [int(line.strip()) for line in fh if line.strip()]
    if len(order) != n or set(order) != set(range(n)):
        raise ValueError(f"invalid permutation: {path}")
    return order


def rank(values):
    idx = sorted(range(len(values)), key=values.__getitem__)
    result = [0.0] * len(values)
    j = 0
    while j < len(idx):
        k = j + 1
        while k < len(idx) and values[idx[k]] == values[idx[j]]:
            k += 1
        avg = (j + k - 1) / 2
        for t in range(j, k):
            result[idx[t]] = avg
        j = k
    return result


def pearson(x, y):
    if len(x) < 2:
        return 0.0
    mean_x, mean_y = statistics.fmean(x), statistics.fmean(y)
    num = sum((a - mean_x) * (b - mean_y) for a, b in zip(x, y))
    den_x = sum((a - mean_x)**2 for a in x)
    den_y = sum((b - mean_y)**2 for b in y)
    return num / (den_x * den_y)**0.5 if den_x > 0 and den_y > 0 else 0.0


def correlation(meta, reads, pairs, seed):
    n = len(meta)
    rng = random.Random(seed)
    by_entry = defaultdict(list)
    for q in range(n):
        by_entry[meta[q]["entry"]].append(q)
    entry_pools = [items for items in by_entry.values() if len(items) >= 2]
    prefix = [set(meta[q]["regions"]) for q in range(n)]
    actual = [set(reads[q]) for q in range(n)]
    xs, ys = [], []
    if not entry_pools:
        return {"samples": 0, "spearman_prefix_tail": 0.0, "mean_tail_overlap": 0.0}
    for _ in range(pairs):
        pool = rng.choice(entry_pools)
        a, b = rng.sample(pool, 2)
        if not prefix[a] and not prefix[b]:
            continue
        # Exclude signature regions from BOTH tails to prevent circular validation.
        excluded = prefix[a] | prefix[b]
        xs.append(jaccard(prefix[a], prefix[b]))
        ys.append(jaccard(actual[a] - excluded, actual[b] - excluded))
    return {"samples": len(xs),
            "spearman_prefix_tail": pearson(rank(xs), rank(ys)) if xs else 0.0,
            "mean_tail_overlap": statistics.fmean(ys) if ys else 0.0}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--meta", required=True, type=Path)
    ap.add_argument("--prefix", required=True, type=Path)
    ap.add_argument("--reads", required=True, type=Path)
    ap.add_argument("--orders", required=True, type=Path, help="Directory from beam_prefix_group.py")
    ap.add_argument("--width", type=int, default=4)
    ap.add_argument("--group-size", type=int, default=256)
    ap.add_argument("--window", type=int, default=64)
    ap.add_argument("--ready-mib", type=int, default=16)
    ap.add_argument("--pairs", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()
    meta = load_trace(args.meta, args.prefix, args.width)
    reads = load_reads(args.reads, len(meta))
    pred = correlation(meta, reads, args.pairs, args.seed)
    query_sets = [set(items) for items in reads]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    policies = sorted(args.orders.glob("*/order.txt"))
    if not policies:
        raise ValueError("no policy order.txt files")
    rows = []
    for p in policies:
        order = read_order(p, len(meta))
        total, unique, ideal = group_potential(order, query_sets, args.group_size)
        _, _, window = group_potential(order, query_sets, args.window)
        sim = lru_interleaved_replay(order, reads, args.window, args.ready_mib * 1024**2)
        row = {"policy": p.parent.name, "queries": len(meta),
               "group_size": args.group_size, "window": args.window,
               "group_potential_reuse": ideal,
               "window_potential_reuse": window,
               "sum_per_query_unique": total, "sum_group_unique": unique,
               **sim}
        rows.append(row)
        print(f"{row['policy']:16s} group={ideal:.4f} window={window:.4f} "
              f"sim_misses={sim['simulated_misses']}")
    with args.out.open("w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    corr_path = args.out.with_name(args.out.stem + "_correlation.csv")
    with corr_path.open("w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=list(pred))
        writer.writeheader()
        writer.writerow(pred)
    print(f"Prefix/tail Spearman (within-entry samples): {pred['spearman_prefix_tail']:.4f}"
          f" (n={pred['samples']})")


if __name__ == "__main__":
    main()
