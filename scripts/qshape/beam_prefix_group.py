#!/usr/bin/env python3
"""Construct leak-free, fixed-size QShape query permutations from first-hop beam prefixes.

Input CSVs are emitted by search_disk_index --qshape-beam-trace 1.
Only beam_meta and beam_prefix are used to make ordering decisions.
Full beam_reads is intentionally NOT consumed by this generator.
"""
import argparse
import csv
import json
import random
from collections import Counter, defaultdict
from pathlib import Path

from typing import Tuple

Region = Tuple[int, int]


def load_trace(meta_path: Path, prefix_path: Path, width: int):
    if width < 1:
        raise ValueError("prefix width must be positive")
    entries = {}
    with meta_path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            q = int(row["query_id"])
            if q in entries:
                raise ValueError(f"duplicate query_id in meta: {q}")
            entries[q] = {"entry": int(row["entry_id"]),
                          "captured": bool(int(row["prefix_captured"])),
                          "regions": [], "nodes": []}
    if not entries or set(entries) != set(range(len(entries))):
        raise ValueError("meta query IDs must be exactly 0..N-1")
    seen = set()
    with prefix_path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            q, rank = int(row["query_id"]), int(row["rank"])
            if q not in entries:
                raise ValueError(f"unknown query ID in prefix: {q}")
            if int(row["entry_id"]) != entries[q]["entry"]:
                raise ValueError(f"entry mismatch for query {q}")
            if (q, rank) in seen:
                raise ValueError(f"duplicate candidate rank for query {q}")
            seen.add((q, rank))
            if rank >= width:
                continue
            if not entries[q]["captured"]:
                raise ValueError(f"candidate for uncaptured query {q}")
            offset, length = int(row["offset"]), int(row["length"])
            if offset < 0 or length <= 0:
                raise ValueError("invalid aligned read region")
            entries[q]["regions"].append((offset, length))
            entries[q]["nodes"].append(int(row["node_id"]))
    for q, item in entries.items():
        if len(item["nodes"]) > width:
            raise ValueError(f"too many prefix candidates for {q}")
        item["regions"] = tuple(sorted(set(item["regions"])))
        item["nodes"] = tuple(sorted(set(item["nodes"])))
    return entries


def split_bounded(items, group_size):
    if group_size < 1:
        raise ValueError("group size must be positive")
    return [items[i:i + group_size] for i in range(0, len(items), group_size)]


def anchor_order(ids, meta, group_size, two_anchors):
    """Group by entry and popular first/second region, without pairwise joins."""
    entry_buckets = defaultdict(list)
    for q in ids:
        entry_buckets[meta[q]["entry"]].append(q)
    output = []
    for entry in sorted(entry_buckets):
        bucket = entry_buckets[entry]
        # Demand-driven: do not calculate frequency for already-small entry buckets.
        if len(bucket) <= group_size:
            output.extend(bucket)
            continue
        frequency = Counter(region for q in bucket for region in meta[q]["regions"])
        anchor_buckets = defaultdict(list)
        for q in bucket:
            regions = meta[q]["regions"]
            if regions:
                first = min(regions, key=lambda r: (-frequency[r], r))
                anchor = first
            else:
                anchor = None
            anchor_buckets[anchor].append(q)
        for anchor in sorted(anchor_buckets, key=lambda x: (x is None, x or (0, 0))):
            subset = anchor_buckets[anchor]
            if two_anchors and len(subset) > group_size:
                second_buckets = defaultdict(list)
                for q in subset:
                    remaining = [r for r in meta[q]["regions"] if r != anchor]
                    second = min(remaining, key=lambda r: (-frequency[r], r)) if remaining else None
                    second_buckets[second].append(q)
                for second in sorted(second_buckets, key=lambda x: (x is None, x or (0, 0))):
                    output.extend(second_buckets[second])
            else:
                output.extend(subset)
    return output


def generate_order(meta, policy, group_size, seed, two_anchors):
    ids = sorted(meta)
    if policy == "original":
        return ids
    if policy == "random":
        random.Random(seed).shuffle(ids)
        return ids
    if policy == "entry":
        return sorted(ids, key=lambda q: (meta[q]["entry"], q))
    if policy == "node-prefix":
        return sorted(ids, key=lambda q: (meta[q]["entry"], meta[q]["nodes"], q))
    if policy == "region-prefix":
        return sorted(ids, key=lambda q: (meta[q]["entry"], meta[q]["regions"], q))
    if policy == "region-anchor":
        return anchor_order(ids, meta, group_size, two_anchors)
    raise ValueError(f"unknown policy {policy}")


def validate_order(order, n):
    if len(order) != n or set(order) != set(range(n)):
        raise ValueError("generated order is not a permutation")


def group_overlap(order, meta, group_size):
    """Upper bound: prefix-only within fixed-size dispatch groups."""
    total = 0
    unique = 0
    for chunk in split_bounded(order, group_size):
        regs = [r for q in chunk for r in meta[q]["regions"]]
        total += len(regs)
        unique += len(set(regs))
    return 0.0 if total == 0 else 1 - unique / total


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--meta", type=Path, required=True, help="*_beam_meta.csv")
    ap.add_argument("--prefix", type=Path, required=True, help="*_beam_prefix.csv")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--width", type=int, default=4)
    ap.add_argument("--group-size", type=int, default=256)
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--two-anchors", action="store_true")
    ap.add_argument("--policies", nargs="+", default=[
        "original", "random", "entry", "node-prefix", "region-prefix", "region-anchor"
    ], choices=["original", "random", "entry", "node-prefix",
                "region-prefix", "region-anchor"])
    args = ap.parse_args()
    meta = load_trace(args.meta, args.prefix, args.width)
    args.out.mkdir(parents=True, exist_ok=True)
    rows = []
    for policy in dict.fromkeys(args.policies):
        order = generate_order(meta, policy, args.group_size, args.seed, args.two_anchors)
        validate_order(order, len(meta))
        p = args.out / policy / "order.txt"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("".join(f"{q}\n" for q in order))
        rows.append({"policy": policy, "queries": len(order),
                     "width": args.width, "group_size": args.group_size,
                     "prefix_group_reuse_upper_bound":
                         group_overlap(order, meta, args.group_size),
                     "order_file": str(p)})
    with (args.out / "summary.csv").open("w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    (args.out / "config.json").write_text(json.dumps(
        {"meta": str(args.meta), "prefix": str(args.prefix), "width": args.width,
         "group_size": args.group_size, "seed": args.seed,
         "two_anchors": args.two_anchors, "policies": args.policies}, indent=2))
    for row in rows:
        print(f"{row['policy']:16s} prefix_group_reuse_upper_bound="
              f"{row['prefix_group_reuse_upper_bound']:.4f}  {row['order_file']}")


if __name__ == "__main__":
    main()
