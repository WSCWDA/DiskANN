#!/usr/bin/env python3
"""Small deterministic tests for the standalone multi-entry pool generator."""
import struct
import tempfile
import unittest
from pathlib import Path

from generate_multi_entry_pool import build_pool


class PoolTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.file = Path(self.tmp.name) / "pq.bin"
        self.file.write_bytes(
            struct.pack("<II", 12, 4) +
            bytes(x for i in range(12)
                  for x in (i // 3, i % 3, (i * 7) % 11, 0))
        )

    def test_random_unique(self):
        a, n, chunks = build_pool(self.file, 5, 9, 42, "random")
        b, _, _ = build_pool(self.file, 5, 9, 42, "random")
        self.assertEqual(a, b)
        self.assertEqual((n, chunks), (12, 4))
        self.assertEqual(len(set(a)), 5)

    def test_diverse_unique_and_included(self):
        a, _, _ = build_pool(self.file, 6, 10, 42, "diverse", [2])
        b, _, _ = build_pool(self.file, 6, 10, 42, "diverse", [2])
        self.assertEqual(a, b)
        self.assertEqual(a[0], 2)
        self.assertEqual(len(set(a)), 6)

    def test_bad_header_and_capacity(self):
        with self.assertRaises(ValueError):
            build_pool(self.file, 13, 13, 42, "random")
        self.file.write_bytes(b"garbled")
        with self.assertRaises(ValueError):
            build_pool(self.file, 2, 4, 42, "diverse")


if __name__ == "__main__":
    unittest.main()
