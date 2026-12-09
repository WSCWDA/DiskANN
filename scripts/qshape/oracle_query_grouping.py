#!/usr/bin/env python3
"""Offline oracle node-set grouping for DiskANN/QShape.

The objective is sum of unique node IDs per dispatch group. This measures
ideal node-level reuse potential, not physical SSD read reduction.
"""
import argparse
import ast
import csv
import json
import random
import re
import time
from collections import Counter, defaultdict
from pathlib import Path


def parse_nodes(value):
    value = value.strip()
    if not value:
        return []
    if value.startswith("[") and value.endswith("]"):
        values = ast.literal_eval(value)
        if not isinstance(values, (tuple, list)):
            raise ValueError("node_ids must be a list")
        if any(type(v) is not int or v < 0 for v in values):
            raise ValueError("node_ids must contain nonnegative integers")
        return values
    parts = re.split(r"[,;\s]+", value)
    if any(not re.fullmatch(r"\d+", v) for v in parts):
        raise ValueError("invalid node ID in node_ids")
    return [int(v) for v in parts]


def load(path, count_mode="auto", sample_size=0, dense=False):
    records, seen = [], set()
    raw_total = duplicate_total = 0
    with path.open(newline="", encoding="utf-8-sig") as fh:
        reader = csv.DictReader(fh)
        if not reader.fieldnames or not {"query_id", "node_count", "node_ids"}.issubset(reader.fieldnames):
            raise ValueError("required columns: query_id,node_count,node_ids")
        for line, row in enumerate(reader, 2):
            if not row["query_id"] or not re.fullmatch(r"\d+", row["query_id"].strip()):
                raise ValueError(f"line {line}: invalid query_id")
            q = int(row["query_id"])
            if q in seen:
                raise ValueError(f"line {line}: duplicate query ID {q}")
            seen.add(q)
            nodes = parse_nodes(row["node_ids"])
            unique = frozenset(nodes)
            if not nodes:
                raise ValueError(f"line {line}: empty node_ids")
            if not row["node_count"] or not re.fullmatch(r"\d+", row["node_count"].strip()):
                raise ValueError(f"line {line}: invalid node_count")
            count = int(row["node_count"])
            expected = {"raw": (len(nodes),), "unique": (len(unique),),
                        "auto": (len(nodes), len(unique))}[count_mode]
            if count not in expected:
                raise ValueError(f"line {line}: node_count={count}, expected {expected}")
            raw_total += len(nodes)
            duplicate_total += len(nodes) - len(unique)
            records.append((q, unique))
            if sample_size and len(records) >= sample_size:
                break
    if not records:
        raise ValueError("no queries")
    if dense and {q for q, _ in records} != set(range(len(records))):
        raise ValueError("QShape oracle order requires query IDs 0..N-1")
    return records, raw_total, duplicate_total


def objective(groups, nodes):
    return sum(len(set().union(*(nodes[q] for q in group))) for group in groups)


def validate(groups, ids, group_size):
    order = [q for g in groups for q in g]
    if len(order) != len(ids) or set(order) != set(ids) or len(set(order)) != len(ids):
        raise ValueError("grouping is not a query permutation")
    sizes = [group_size] * (len(ids) // group_size)
    if len(ids) % group_size:
        sizes.append(len(ids) % group_size)
    if sorted(map(len, groups)) != sorted(sizes):
        raise ValueError("invalid group capacities")


def greedy(ids, nodes, inverted, group_size, seed_policy="original", rng=None):
    rng = rng or random.Random(42)
    remaining = set(ids)
    positions = {q: i for i, q in enumerate(ids)}
    frequency = Counter(v for q in ids for v in nodes[q])
    groups = []
    while remaining:
        if seed_policy == "random":
            seed = rng.choice(sorted(remaining))
        elif seed_policy == "largest":
            seed = min(remaining, key=lambda q: (-len(nodes[q]), positions[q]))
        elif seed_policy == "rare-first":
            seed = min(remaining, key=lambda q: (-sum(1 / frequency[v] for v in nodes[q]), positions[q]))
        else:
            seed = min(remaining, key=positions.get)
        remaining.remove(seed)
        group = [seed]
        union = set(nodes[seed])
        gain = Counter()
        for v in union:
            for q in inverted[v]:
                if q in remaining:
                    gain[q] += 1
        while remaining and len(group) < group_size:
            q = min(remaining, key=lambda x: (-gain.get(x, 0), positions[x]))
            remaining.remove(q)
            group.append(q)
            new_nodes = nodes[q] - union
            for v in new_nodes:
                for other in inverted[v]:
                    if other in remaining:
                        gain[other] += 1
            union.update(new_nodes)
        groups.append(group)
    return groups


def jaccard(ids, nodes, inverted, group_size):
    remaining = set(ids)
    positions = {q: i for i, q in enumerate(ids)}
    groups = []
    while remaining:
        seed = min(remaining, key=positions.get)
        remaining.remove(seed)
        overlap = Counter()
        for v in nodes[seed]:
            for q in inverted[v]:
                if q in remaining:
                    overlap[q] += 1
        candidates = sorted(
            remaining,
            key=lambda q: (-overlap.get(q, 0) /
                            (len(nodes[seed]) + len(nodes[q]) - overlap.get(q, 0)),
                           positions[q]),
        )
        group = [seed]
        for q in candidates[:group_size - 1]:
            remaining.remove(q)
            group.append(q)
        groups.append(group)
    return groups


def swap_delta(a, b, qa, qb, nodes, counters):
    ca, cb = counters[a], counters[b]
    delta = 0
    for v in nodes[qa] | nodes[qb]:
        newa = ca.get(v, 0) - (v in nodes[qa]) + (v in nodes[qb])
        newb = cb.get(v, 0) - (v in nodes[qb]) + (v in nodes[qa])
        delta += (newa > 0) - (ca.get(v, 0) > 0)
        delta += (newb > 0) - (cb.get(v, 0) > 0)
    return delta


def local_search(groups, nodes, inverted, rounds, max_time, seed):
    groups = [list(g) for g in groups]
    counts = [Counter(v for q in group for v in nodes[q]) for group in groups]
    membership = {q: i for i, group in enumerate(groups) for q in group}
    rng = random.Random(seed)
    current = sum(len(c) for c in counts)
    accepted = 0
    trace = []
    start = time.perf_counter()
    for iteration in range(1, rounds + 1):
        changed = 0
        query_order = list(membership)
        rng.shuffle(query_order)
        for qa in query_order:
            if time.perf_counter() - start >= max_time:
                trace.append((time.perf_counter() - start, iteration, current, accepted))
                return groups, trace
            a = membership[qa]
            neighbor = Counter()
            for v in nodes[qa]:
                for qb in inverted[v]:
                    b = membership.get(qb)
                    if b is not None and a != b and len(groups[a]) == len(groups[b]):
                        neighbor[b] += 1
            for b, _ in neighbor.most_common(8):
                choices = sorted(groups[b], key=lambda q: (-len(nodes[q] & nodes[qa]), q))[:16]
                best = None
                for qb in choices:
                    d = swap_delta(a, b, qa, qb, nodes, counts)
                    if d < 0 and (best is None or d < best[0]):
                        best = (d, qb)
                if best is None:
                    continue
                d, qb = best
                ia, ib = groups[a].index(qa), groups[b].index(qb)
                groups[a][ia], groups[b][ib] = qb, qa
                membership[qa], membership[qb] = b, a
                for v in nodes[qa]:
                    counts[a][v] -= 1
                    if not counts[a][v]:
                        del counts[a][v]
                    counts[b][v] += 1
                for v in nodes[qb]:
                    counts[b][v] -= 1
                    if not counts[b][v]:
                        del counts[b][v]
                    counts[a][v] += 1
                current += d
                changed += 1
                accepted += 1
                break
        trace.append((time.perf_counter() - start, iteration, current, accepted))
        if changed == 0:
            break
    return groups, trace


def exact_cp_sat(ids, nodes, group_size, max_time, seed):
    try:
        from ortools.sat.python import cp_model
    except ImportError as exc:
        raise RuntimeError("exact solver requires: pip install ortools") from exc
    n = len(ids)
    if n > 64:
        raise ValueError("exact solver limited to at most 64 queries by default")
    k = (n + group_size - 1) // group_size
    capacities = [group_size] * (n // group_size)
    if n % group_size:
        capacities.append(n % group_size)
    all_nodes = sorted(set().union(*(nodes[q] for q in ids)))
    model = cp_model.CpModel()
    x = {(i, g): model.NewBoolVar(f"x_{i}_{g}") for i in range(n) for g in range(k)}
    y = {(v, g): model.NewBoolVar(f"y_{v}_{g}") for v in all_nodes for g in range(k)}
    for i in range(n):
        model.Add(sum(x[i, g] for g in range(k)) == 1)
    for g in range(k):
        model.Add(sum(x[i, g] for i in range(n)) == capacities[g])
    inverted = defaultdict(list)
    for i, q in enumerate(ids):
        for v in nodes[q]:
            inverted[v].append(i)
    for v in all_nodes:
        for g in range(k):
            for i in inverted[v]:
                model.Add(y[v, g] >= x[i, g])
    model.Minimize(sum(y.values()))
    solver = cp_model.CpSolver()
    solver.parameters.max_time_in_seconds = max_time
    solver.parameters.random_seed = seed
    solver.parameters.num_search_workers = 1
    status = solver.Solve(model)
    if status not in (cp_model.OPTIMAL, cp_model.FEASIBLE):
        raise RuntimeError(f"CP-SAT could not find a feasible solution: {solver.StatusName(status)}")
    groups = [[ids[i] for i in range(n) if solver.Value(x[i, g])] for g in range(k)]
    return groups, dict(solver_status=solver.StatusName(status),
                        solver_lower_bound=solver.BestObjectiveBound(),
                        is_optimal=(status == cp_model.OPTIMAL))


def write_csv(path, fields, rows):
    with path.open("w", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--input", type=Path, required=True)
    ap.add_argument("--output-dir", type=Path, required=True)
    ap.add_argument("--group-size", type=int, default=64)
    ap.add_argument("--algorithm", default="all",
                    choices=["all", "original", "random", "jaccard", "greedy", "greedy-ls", "exact"])
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--sample-size", type=int, default=0, help="first N CSV records, 0=all")
    ap.add_argument("--count-mode", choices=["auto", "raw", "unique"], default="auto")
    ap.add_argument("--require-dense-ids", action="store_true",
                    help="require IDs 0..N-1 to export a QShape-compatible order.txt")
    ap.add_argument("--ls-rounds", type=int, default=20)
    ap.add_argument("--max-time", type=float, default=300.0)
    ap.add_argument("--seed-policy", choices=["original", "random", "largest", "rare-first"],
                    default="original")
    args = ap.parse_args()
    if args.group_size < 1 or args.max_time <= 0 or args.sample_size < 0:
        ap.error("invalid group size, sample size, or max time")
    records, raw_total, duplicates = load(
        args.input, args.count_mode, args.sample_size, args.require_dense_ids)
    ids = [q for q, _ in records]
    positions = {q: i for i, q in enumerate(ids)}
    nodes = dict(records)
    inverted = defaultdict(list)
    for q, accessed in records:
        for v in accessed:
            inverted[v].append(q)
    total = sum(len(s) for s in nodes.values())
    lower_bound = sum((len(qs) + args.group_size - 1) // args.group_size
                      for qs in inverted.values())
    original = [ids[i:i + args.group_size] for i in range(0, len(ids), args.group_size)]
    original_cost = objective(original, nodes)
    algorithms = (["original", "random", "jaccard", "greedy", "greedy-ls"]
                  if args.algorithm == "all" else [args.algorithm])
    args.output_dir.mkdir(parents=True, exist_ok=True)
    summary, best = [], None
    for algorithm in algorithms:
        started = time.perf_counter()
        rng = random.Random(args.seed)
        trace, solver_info = [], {}
        if algorithm == "original":
            groups = [list(g) for g in original]
        elif algorithm == "random":
            order = list(ids)
            rng.shuffle(order)
            groups = [order[i:i + args.group_size] for i in range(0, len(order), args.group_size)]
        elif algorithm == "jaccard":
            groups = jaccard(ids, nodes, inverted, args.group_size)
        elif algorithm == "exact":
            groups, solver_info = exact_cp_sat(ids, nodes, args.group_size, args.max_time, args.seed)
        else:
            groups = greedy(ids, nodes, inverted, args.group_size, args.seed_policy, rng)
            if algorithm == "greedy-ls":
                groups, trace = local_search(
                    groups, nodes, inverted, args.ls_rounds, args.max_time, args.seed)
        validate(groups, ids, args.group_size)
        cost = objective(groups, nodes)
        if trace and cost != trace[-1][2]:
            raise AssertionError("local-search incremental objective differs from recomputation")
        out = args.output_dir / algorithm
        out.mkdir(parents=True, exist_ok=True)
        mappings, ordering, group_stats = [], [], []
        for gid, group in enumerate(groups):
            unique = set().union(*(nodes[q] for q in group))
            accesses = sum(len(nodes[q]) for q in group)
            group_stats.append(dict(group_id=gid, query_count=len(group),
                                    total_accesses=accesses, unique_nodes=len(unique),
                                    redundant_accesses=accesses-len(unique),
                                    reuse_ratio=1-len(unique)/accesses))
            for rank, q in enumerate(group):
                m = dict(query_id=q, original_position=positions[q], group_id=gid,
                         position_in_group=rank, node_count=len(nodes[q]))
                mappings.append(m)
                ordering.append(dict(dispatch_position=len(ordering), **m))
        write_csv(out / "query_groups.csv", list(mappings[0]), mappings)
        write_csv(out / "grouped_query_order.csv", list(ordering[0]), ordering)
        write_csv(out / "group_stats.csv", list(group_stats[0]), group_stats)
        write_csv(out / "optimization_trace.csv",
                  ["elapsed_sec", "iteration", "objective", "accepted_swaps"],
                  [dict(zip(["elapsed_sec", "iteration", "objective", "accepted_swaps"], t))
                   for t in trace])
        if args.require_dense_ids:
            (out / "order.txt").write_text(
                "".join(f"{q}\n" for group in groups for q in group))
        row = dict(algorithm=algorithm, status=solver_info.get("solver_status", "FEASIBLE"),
                   num_queries=len(ids), group_size=args.group_size, total_accesses=total,
                   group_unique_nodes=cost, redundant_accesses=total-cost,
                   reuse_ratio=1-cost/total,
                   improvement_over_original=1-cost/original_cost,
                   analytical_lower_bound=lower_bound,
                   relative_gap_upper=(cost-lower_bound)/lower_bound,
                   grouping_time_sec=time.perf_counter()-started, **solver_info)
        summary.append(row)
        (out / "summary.json").write_text(json.dumps(row, indent=2))
        if best is None or cost < best[0]:
            best = (cost, algorithm)
        print(f"{algorithm:12} cost={cost:,} reuse={row['reuse_ratio']:.4%} "
              f"vs_original={row['improvement_over_original']:.4%}", flush=True)
    fields = list(dict.fromkeys(key for row in summary for key in row))
    write_csv(args.output_dir / "summary.csv", fields, summary)
    (args.output_dir / "validation.json").write_text(json.dumps(
        dict(input=str(args.input), query_count=len(ids), raw_node_accesses=raw_total,
             intra_query_duplicates=duplicates, total_unique_query_node_accesses=total,
             global_unique_nodes=len(inverted), analytical_lower_bound=lower_bound,
             original_cost=original_cost, best_known_cost=best[0], best_algorithm=best[1]),
        indent=2))
    (args.output_dir / "config.json").write_text(json.dumps(vars(args), default=str, indent=2))
    print(f"best_known={best[1]} cost={best[0]:,}; lower_bound={lower_bound:,}")


if __name__ == "__main__":
    main()
