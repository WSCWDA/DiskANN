#!/usr/bin/env python3
"""Run with: python3 -m unittest scripts/qshape/test_oracle_query_grouping.py -v"""
import csv
import importlib.util
import tempfile
import unittest
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("oracle_query_grouping", HERE / "oracle_query_grouping.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


class OracleTests(unittest.TestCase):
    def setUp(self):
        self.nodes = {
            0: frozenset((1, 2, 3)), 1: frozenset((4, 5, 6)),
            2: frozenset((1, 2, 7)), 3: frozenset((4, 5, 8)),
            4: frozenset((1, 3, 7)), 5: frozenset((4, 6, 8)),
        }
        self.inv = defaultdict(list)
        for q, nodes in self.nodes.items():
            for v in nodes:
                self.inv[v].append(q)

    def test_oracle_fixture(self):
        ids = list(self.nodes)
        original = [ids[:3], ids[3:]]
        self.assertEqual(m.objective(original, self.nodes), 14)
        groups = m.greedy(ids, self.nodes, self.inv, 3)
        m.validate(groups, ids, 3)
        self.assertEqual(m.objective(groups, self.nodes), 8)
        groups, trace = m.local_search(groups, self.nodes, self.inv, 5, 3, 42)
        self.assertEqual(m.objective(groups, self.nodes), 8)

    def test_swap_delta_matches_full_recomputation(self):
        groups = [[0, 1, 2], [3, 4, 5]]
        counts = [Counter(v for q in group for v in self.nodes[q]) for group in groups]
        before = m.objective(groups, self.nodes)
        for a in groups[0]:
            for b in groups[1]:
                delta = m.swap_delta(0, 1, a, b, self.nodes, counts)
                after = [[b if x == a else x for x in groups[0]],
                         [a if x == b else x for x in groups[1]]]
                self.assertEqual(delta, m.objective(after, self.nodes) - before)

    def test_csv_parser_and_deduplication(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "query_nodes.csv"
            p.write_text('query_id,node_count,node_ids\n'
                         '0,4,"1 2 2 3"\n1,2,"[4, 5]"\n')
            records, raw, duplicates = m.load(p, dense=True)
            self.assertEqual((len(records), raw, duplicates), (2, 6, 1))
            self.assertEqual(records[0][1], frozenset((1, 2, 3)))

    def test_dense_id_validation(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "query_nodes.csv"
            p.write_text("query_id,node_count,node_ids\n2,1,3\n")
            with self.assertRaises(ValueError):
                m.load(p, dense=True)

    def test_nondivisible_group_size(self):
        ids = list(self.nodes)[:5]
        groups = m.greedy(ids, self.nodes, self.inv, 3)
        m.validate(groups, ids, 3)
        self.assertEqual(sorted(map(len, groups)), [2, 3])


if __name__ == "__main__":
    unittest.main()
