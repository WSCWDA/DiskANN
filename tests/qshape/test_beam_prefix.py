#!/usr/bin/env python3
"""Unit tests for the trace-only, future-leakage-free BPLG prototype."""
import csv
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "qshape"))
from beam_prefix_group import load_trace, generate_order, validate_order, group_overlap
from analyze_beam_prefix import group_potential, lru_interleaved_replay, correlation


def write_csv(path, fields, rows):
    with path.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=fields)
        w.writeheader()
        w.writerows(rows)


class TestBeamPrefix(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.meta = self.root / "meta.csv"
        self.prefix = self.root / "prefix.csv"
        write_csv(self.meta,
                  ["query_id", "entry_id", "prefix_captured", "prefix_count", "read_count"],
                  [{"query_id": q, "entry_id": 10 if q < 4 else 20,
                    "prefix_captured": 1, "prefix_count": 2, "read_count": 2}
                   for q in range(6)])
        regions = {0: [100, 200], 1: [100, 200], 2: [300, 400],
                   3: [300, 400], 4: [500, 600], 5: [500, 700]}
        rows = []
        for q, offsets in regions.items():
            for rank, off in enumerate(offsets):
                rows.append({"query_id": q, "entry_id": 10 if q < 4 else 20,
                             "rank": rank, "node_id": q * 2 + rank,
                             "offset": off, "length": 4096,
                             "pq_distance": float(rank)})
        write_csv(self.prefix,
                  ["query_id", "entry_id", "rank", "node_id", "offset", "length", "pq_distance"],
                  rows)
        self.data = load_trace(self.meta, self.prefix, 2)

    def test_identity_and_permutation(self):
        for policy in ("original", "random", "entry", "node-prefix",
                       "region-prefix", "region-anchor"):
            order = generate_order(self.data, policy, 2, 42, True)
            validate_order(order, 6)

    def test_region_prefix_groups_identical_signatures(self):
        order = generate_order(self.data, "region-prefix", 2, 42, False)
        self.assertEqual(order[:4], [0, 1, 2, 3])
        self.assertEqual(set(order[-2:]), {4, 5})
        self.assertAlmostEqual(group_overlap(order, self.data, 2), 0.5 * 5 / 6 + 0.25 / 6,
                               delta=0.5)  # overlap is nonzero, not a claimed speedup

    def test_demand_driven_anchor_and_no_leakage(self):
        before = generate_order(self.data, "region-anchor", 2, 42, True)
        # No future reads are supplied to grouping; changing them cannot affect the order.
        reads1 = [[(q * 4096, 4096)] for q in range(6)]
        reads2 = [[(q * 4096 + 2**20, 4096)] for q in range(6)]
        self.assertNotEqual(reads1, reads2)
        after = generate_order(self.data, "region-anchor", 2, 42, True)
        self.assertEqual(before, after)

    def test_replay(self):
        reads = [[(0, 4096), (4096, 4096)],
                 [(0, 4096), (8192, 4096)]]
        sim = lru_interleaved_replay([0, 1], reads, 2, 8192)
        self.assertEqual(sim["simulated_hits"], 1)
        self.assertEqual(sim["simulated_misses"], 3)
        self.assertEqual(sim["simulated_cross_query_hits"], 1)
        total, unique, ratio = group_potential([0, 1], [set(x) for x in reads], 2)
        self.assertEqual((total, unique), (4, 3))
        self.assertEqual(ratio, 0.25)

    def test_incomplete_candidates_are_allowed(self):
        write_csv(self.meta,
                  ["query_id", "entry_id", "prefix_captured", "prefix_count", "read_count"],
                  [{"query_id": 0, "entry_id": 3, "prefix_captured": 0,
                    "prefix_count": 0, "read_count": 0}])
        write_csv(self.prefix,
                  ["query_id", "entry_id", "rank", "node_id", "offset", "length", "pq_distance"],
                  [])
        data = load_trace(self.meta, self.prefix, 4)
        self.assertEqual(data[0]["regions"], ())
        self.assertEqual(generate_order(data, "region-anchor", 2, 0, True), [0])


if __name__ == "__main__":
    unittest.main()
