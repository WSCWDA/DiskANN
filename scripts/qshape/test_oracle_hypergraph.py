import unittest
from collections import defaultdict
from oracle_hypergraph import build, km1, repair, refine, partition
from oracle_query_grouping import objective, validate

class HypergraphTests(unittest.TestCase):
    def setUp(self):
        self.ids=[10,20,30,40,50]
        self.nodes={10:{1,2,3},20:{1,2},30:{4},40:{4,5},50:{5}}
        self.inv=defaultdict(list)
        for q,s in self.nodes.items():
            for v in s:
                self.inv[v].append(q)

    def test_weighted_km1(self):
        e,w=build(self.ids,self.inv)
        self.assertEqual(sorted(w),[1,1,2])
        groups=[[10,30,50],[20,40]]
        labels=[0,1,0,1,0]
        self.assertEqual(objective(groups,self.nodes),len(self.inv)+km1(e,w,labels))

    def test_repair(self):
        g,m=repair([[10,20,30,40],[50]],self.nodes,3)
        validate(g,self.ids,3)
        self.assertEqual(list(map(len,g)),[3,2])
        self.assertEqual(m,1)

    def test_refine(self):
        g=[[10,30,50],[20,40]]
        result,_,_=refine(g,self.nodes,self.inv,5,10,42)
        validate(result,self.ids,3)
        self.assertLessEqual(objective(result,self.nodes),objective(g,self.nodes))

    def test_backend(self):
        try:
            import mtkahypar
        except ImportError:
            self.skipTest("install mtkahypar for integration test")
        e,w=build(self.ids,self.inv)
        g=partition(self.ids,e,w,3,42,1)
        g,_=repair(g,self.nodes,3)
        validate(g,self.ids,3)

if __name__=="__main__":
    unittest.main()
