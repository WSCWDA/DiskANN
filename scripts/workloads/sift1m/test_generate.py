#!/usr/bin/env python3
"""Synthetic fixture tests for SIFT1M workload generation; real SIFT data not required."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
from generate import allocate, load_matrix, load_truthset, verify, write_matrix, write_truthset


class Tests(unittest.TestCase):
    def test_capped_allocation(self):
        self.assertEqual(allocate(17,[.9,.1],[7,30]).tolist(),[7,10])
        self.assertEqual(int(allocate(8,[1,1,1],[3,3,3]).sum()),8)
        with self.assertRaises(ValueError):
            allocate(10,[1,1],[2,2])

    def test_five_workloads_and_truthset(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d)
            rng=np.random.default_rng(12)
            x=np.vstack([rng.normal(10*i,.1,(2500,8)) for i in range(4)]).astype('<f4')
            ids=np.arange(len(x)*10,dtype='<u4').reshape(len(x),10)
            distances=np.arange(len(x)*10,dtype='<f4').reshape(len(x),10)/10
            qp=root/'query.bin'
            gp=root/'gt.bin'
            out=root/'out'
            write_matrix(qp,x)
            write_truthset(gp,ids,distances)
            cmd=[sys.executable,str(Path(__file__).with_name('generate.py')),
                 '--query-file',str(qp),'--gt-file',str(gp),'--output-dir',str(out),
                 '--num-clusters','4','--num-queries','10000',
                 '--burst-size','64','--seed','42']
            subprocess.run(cmd,check=True,capture_output=True,text=True)
            self.assertEqual(list(verify(out,qp,gp).values()),[10000]*5)
            for name in ("W1_original","W2_random_shuffled","W3_clustered_burst","W5_phase_shifting"):
                self.assertEqual(len(np.unique(np.load(out/name/"query_ids.npy"))),10000)
            self.assertLess(len(np.unique(np.load(out/"W4_zipfian/query_ids.npy"))),10000)
            a=np.load(out/'W2_random_shuffled/query_ids.npy')
            b=np.load(out/'W3_clustered_burst/query_ids.npy')
            self.assertTrue(np.array_equal(np.sort(a),np.sort(b)))
            self.assertFalse(np.array_equal(a,b))
            self.assertEqual(len(np.load(out/'W5_phase_shifting/query_ids.npy')),10000)
            self.assertEqual(load_matrix(out/'W1_original/query.bin').shape,(10000,8))
            self.assertEqual(load_truthset(out/'W1_original/groundtruth.bin',10000)[0].shape,(10000,10))
            subprocess.run(cmd+['--verify-only'],check=True,capture_output=True,text=True)
            with gp.open('ab') as f:
                f.write(b'!')
            with self.assertRaises(ValueError):
                load_truthset(gp,10000)


if __name__=='__main__':
    unittest.main()
