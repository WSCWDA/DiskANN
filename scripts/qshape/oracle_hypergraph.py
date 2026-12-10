"""Offline KM1 oracle; independent of DiskANN runtime."""
from collections import Counter
import random
import time

def build(ids, inverted):
    index = {q:i for i,q in enumerate(ids)}
    edges = Counter(tuple(sorted(index[q] for q in qs))
                    for qs in inverted.values() if len(qs)>1)
    return list(edges), list(edges.values())

def km1(edges, weights, labels):
    return sum(w*(len({labels[i] for i in e})-1)
               for e,w in zip(edges,weights))

def repair(groups, nodes, B):
    groups = [list(g) for g in groups]
    n = sum(map(len,groups))
    caps = [B]*(n//B)+([n%B] if n%B else [])
    if len(groups)!=len(caps):
        raise ValueError("wrong partition count")
    groups.sort(key=len, reverse=True)
    counts = [Counter(v for q in g for v in nodes[q]) for g in groups]
    moves = 0
    while True:
        excess = [i for i,g in enumerate(groups) if len(g)>caps[i]]
        deficit = [i for i,g in enumerate(groups) if len(g)<caps[i]]
        if not excess:
            return groups,moves
        best = min((sum(v not in counts[b] for v in nodes[q])-
                    sum(counts[a][v]==1 for v in nodes[q]),a,b,q)
                   for a in excess for b in deficit for q in groups[a])
        _,a,b,q = best
        groups[a].remove(q)
        groups[b].append(q)
        for v in nodes[q]:
            counts[a][v]-=1
            if not counts[a][v]:
                del counts[a][v]
            counts[b][v]+=1
        moves+=1

# def partition(ids, edges, weights, B, seed, threads):
#     import mtkahypar as mt
#     mt.initialize(threads)
#     mt.set_seed(seed)
#     ctx = mt.Context()
#     ctx.loadPreset(mt.PresetType.DEFAULT)
#     k = (len(ids)+B-1)//B
#     ctx.setPartitioningParameters(k, 0.03, mt.Objective.KM1)
#     if k==1 or not edges:
#         return [ids[i:i+B] for i in range(0,len(ids),B)]
#     hg = mt.Hypergraph(ctx,len(ids),len(edges),edges,[1]*len(ids),weights)
#     phg = hg.partition(ctx)
#     groups = [[] for _ in range(k)]
#     for i,q in enumerate(ids):
#         groups[phg.blockID(i)].append(q)
#     return groups


def partition(ids, edges, weights, B, seed, threads):
    import mtkahypar as mt
    import tempfile
    from pathlib import Path

    n = len(ids)
    k = (n + B - 1) // B

    # Trivial cases
    if k == 1 or not edges:
        return [
            ids[i:i + B]
            for i in range(0, n, B)
        ]

    # Initialize Mt-KaHyPar
    mtk = mt.initialize(threads)
    mt.set_seed(seed)

    # Create partitioning context
    ctx = mtk.context_from_preset(
        mt.PresetType.DEFAULT
    )

    ctx.set_partitioning_parameters(
        k,
        0.03,
        mt.Objective.KM1
    )

    ctx.logging = False

    # Export weighted hMetis hypergraph
    with tempfile.TemporaryDirectory(
        prefix="oracle_hg_"
    ) as tmpdir:

        path = Path(tmpdir) / "query.hgr"

        with path.open("w") as f:
            # fmt=1: weighted hyperedges
            f.write(f"{len(edges)} {n} 1\n")

            for edge, weight in zip(edges, weights):
                pins = " ".join(
                    str(v + 1) for v in edge
                )

                f.write(f"{weight} {pins}\n")

        # Load and partition
        hg = mtk.hypergraph_from_file(
            str(path), ctx
        )

        phg = hg.partition(ctx)

        labels = [
            phg.block_id(i)
            for i in range(n)
        ]

        # Independently verify weighted KM1
        expected_km1 = km1(
            edges, weights, labels
        )

        if phg.km1() != expected_km1:
            raise RuntimeError(
                f"KM1 mismatch: "
                f"solver={phg.km1()}, "
                f"expected={expected_km1}"
            )

    # Decode partition
    groups = [[] for _ in range(k)]

    for i, q in enumerate(ids):
        groups[labels[i]].append(q)

    return groups

def refine(groups,nodes,inverted,rounds,seconds,seed):
    from oracle_query_grouping import swap_delta
    groups=[list(g) for g in groups]
    counts=[Counter(v for q in g for v in nodes[q]) for g in groups]
    membership={q:i for i,g in enumerate(groups) for q in g}
    rng=random.Random(seed)
    start=time.monotonic()
    swaps=0
    for _ in range(rounds):
        changed=0
        order=list(membership)
        rng.shuffle(order)
        for q in order:
            if time.monotonic()-start>=seconds:
                return groups,swaps,"timeout"
            a=membership[q]
            neighbors=Counter(membership[p] for v in nodes[q]
                              for p in inverted[v] if membership[p]!=a)
            best=(0,None,None)
            for b,_ in neighbors.most_common(8):
                for p in sorted(groups[b],key=lambda p:(-len(nodes[p]&nodes[q]),p))[:16]:
                    d=swap_delta(a,b,q,p,nodes,counts)
                    if d<best[0]:
                        best=(d,b,p)
            d,b,p=best
            if d<0:
                groups[a][groups[a].index(q)]=p
                groups[b][groups[b].index(p)]=q
                membership[q],membership[p]=b,a
                for src,dst,x in [(a,b,q),(b,a,p)]:
                    for v in nodes[x]:
                        counts[src][v]-=1
                        if not counts[src][v]:
                            del counts[src][v]
                        counts[dst][v]+=1
                swaps+=1
                changed+=1
        if not changed:
            return groups,swaps,"no_candidate_improvement"
    return groups,swaps,"round_limit"
