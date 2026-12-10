#!/usr/bin/env python3
"""Multi-start strict-capacity oracle, using the existing CSV loader."""
import argparse
import csv
import hashlib
import importlib.metadata
import json
import random
import time
from collections import defaultdict
from pathlib import Path
from oracle_query_grouping import load, objective, validate, greedy
from oracle_hypergraph import build, km1, partition, repair, refine

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--input",type=Path,required=True)
    p.add_argument("--output-dir",type=Path,required=True)
    p.add_argument("--group-size",type=int,default=64)
    p.add_argument("--num-restarts",type=int,default=5)
    p.add_argument("--seed",type=int,default=42)
    p.add_argument("--threads",type=int,default=1)
    p.add_argument("--ls-rounds",type=int,default=5)
    p.add_argument("--ls-seconds",type=float,default=60)
    p.add_argument("--require-dense-ids",action="store_true")
    a=p.parse_args()
    if min(a.group_size,a.num_restarts,a.threads)<1 or a.ls_rounds<0 or a.ls_seconds<=0:
        p.error("invalid budget")
    records,raw,duplicates=load(a.input,dense=a.require_dense_ids)
    ids=[q for q,_ in records]
    nodes=dict(records)
    inv=defaultdict(list)
    for q,s in records:
        for v in sorted(s):
            inv[v].append(q)
    edges,weights=build(ids,inv)
    B=a.group_size
    original=[ids[i:i+B] for i in range(0,len(ids),B)]
    base=objective(original,nodes)
    total=sum(map(len,nodes.values()))
    lb=sum((len(qs)+B-1)//B for qs in inv.values())
    out=a.output_dir
    out.mkdir(parents=True,exist_ok=False)
    rows=[]
    best=None
    def save(name,groups,seed,seconds,moves=0,swaps=0,stop="",raw_cost=None):
        nonlocal best
        validate(groups,ids,B)
        caps=[B]*(len(ids)//B)+([len(ids)%B] if len(ids)%B else [])
        assert list(map(len,groups))==caps
        cost=objective(groups,nodes)
        membership={q:i for i,g in enumerate(groups) for q in g}
        metric=km1(edges,weights,[membership[q] for q in ids])
        assert cost==len(inv)+metric and lb<=cost<=total
        row=dict(candidate=name,seed=seed,cost=cost,km1=metric,
                 reuse_ratio=1-cost/total,reduction=1-cost/base,
                 lower_bound=lb,gap_upper=(cost-lb)/lb,seconds=seconds,
                 repair_moves=moves,swaps=swaps,stop=stop,raw_cost=raw_cost)
        rows.append(row)
        folder=out/name
        folder.mkdir()
        with (folder/"query_groups.csv").open("w",newline="") as f:
            w=csv.writer(f)
            w.writerow(["query_id","group_id","position_in_group"])
            w.writerows((q,i,j) for i,g in enumerate(groups) for j,q in enumerate(g))
        if a.require_dense_ids:
            (folder/"order.txt").write_text("".join(str(q)+"\n" for g in groups for q in g))
        if best is None or cost<best[0]:
            best=(cost,name)
        print(name,cost,flush=True)
    save("original",original,a.seed,0)
    for i in range(a.num_restarts):
        seed=a.seed+i
        start=time.monotonic()
        g=greedy(ids,nodes,inv,B,"original" if i==0 else "random",random.Random(seed))
        save("greedy_"+str(i),g,seed,time.monotonic()-start)
        start=time.monotonic()
        g,s,stop=refine(g,nodes,inv,a.ls_rounds,a.ls_seconds,seed)
        save("greedy_ls_"+str(i),g,seed,time.monotonic()-start,swaps=s,stop=stop)
        start=time.monotonic()
        g=partition(ids,edges,weights,B,seed,a.threads)
        raw_cost=objective(g,nodes)
        g,m=repair(g,nodes,B)
        save("hypergraph_"+str(i),g,seed,time.monotonic()-start,moves=m,raw_cost=raw_cost)
        start=time.monotonic()
        g,s,stop=refine(g,nodes,inv,a.ls_rounds,a.ls_seconds,seed)
        save("hypergraph_ls_"+str(i),g,seed,time.monotonic()-start,swaps=s,stop=stop)
    with (out/"summary.csv").open("w",newline="") as f:
        w=csv.DictWriter(f,fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    import shutil
    shutil.copytree(out/best[1],out/"best_known")
    config=dict(vars(a),input_sha256=hashlib.sha256(a.input.read_bytes()).hexdigest(),
                solver_version=importlib.metadata.version("mtkahypar"),
                queries=len(ids),nodes=len(inv),pins=total,raw_accesses=raw,
                duplicates=duplicates,reduced_edges=len(edges),
                reduced_pins=sum(map(len,edges)),best=best)
    (out/"config.json").write_text(json.dumps(config,default=str,indent=2))
if __name__=="__main__":
    main()
