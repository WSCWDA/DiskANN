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
            x=np.vstack([rng.normal(10*i,.1,(50,8)) for i in range(4)]).astype('<f4')
            ids=np.arange(len(x)*10,dtype='<u4').reshape(len(x),10)
            distances=np.arange(len(x)*10,dtype='<f4').reshape(len(x),10)/10
            qp=root/'query.bin'
            gp=root/'gt.bin'
            out=root/'out'
            write_matrix(qp,x)
            write_truthset(gp,ids,distances)
            cmd=[sys.executable,str(Path(__file__).with_name('generate.py')),
                 '--query-file',str(qp),'--gt-file',str(gp),'--output-dir',str(out),
                 '--num-clusters','4','--active-clusters','4','--per-cluster','16',
                 '--phase-length','12','--burst-size','8','--seed','42']
            subprocess.run(cmd,check=True,capture_output=True,text=True)
            self.assertEqual(len(verify(out,qp,gp)),5)
            a=np.load(out/'W2_clustered_random/query_ids.npy')
            b=np.load(out/'W3_clustered_burst/query_ids.npy')
            self.assertTrue(np.array_equal(np.sort(a),np.sort(b)))
            self.assertFalse(np.array_equal(a,b))
            self.assertEqual(len(np.load(out/'W5_phase_shifting/query_ids.npy')),60)
            self.assertEqual(load_matrix(out/'W1_original/query.bin').shape,(200,8))
            self.assertEqual(load_truthset(out/'W1_original/groundtruth.bin',200)[0].shape,(200,10))
            subprocess.run(cmd+['--verify-only'],check=True,capture_output=True,text=True)
            with gp.open('ab') as f:
                f.write(b'!')
            with self.assertRaises(ValueError):
                load_truthset(gp,200)


if __name__=='__main__':
    unittest.main()
