#!/usr/bin/env python3
"""Generate five SIFT1M workloads with aligned DiskANN query/truthset rows."""
import argparse
import csv
import hashlib
import json
import struct
from collections import deque
from pathlib import Path

import numpy as np


def load_matrix(path, dtype="<f4"):
    path = Path(path)
    with path.open("rb") as f:
        h = f.read(8)
    if len(h) != 8:
        raise ValueError(f"{path}: short matrix header")
    n, d = struct.unpack("<II", h)
    dt = np.dtype(dtype)
    if not n or not d or path.stat().st_size != 8 + n*d*dt.itemsize:
        raise ValueError(f"{path}: invalid matrix shape/length")
    return np.memmap(path, mode="r", offset=8, dtype=dt, shape=(n,d))


def load_truthset(path, expected_n):
    path = Path(path)
    with path.open("rb") as f:
        h = f.read(8)
    if len(h) != 8:
        raise ValueError(f"{path}: short truthset header")
    n, k = struct.unpack("<II", h)
    if n != expected_n or not k or path.stat().st_size != 8 + n*k*8:
        raise ValueError(f"{path}: GT must have matching rows, IDs AND distances")
    ids = np.memmap(path, mode="r", offset=8, dtype="<u4", shape=(n,k))
    dists = np.memmap(path, mode="r", offset=8+n*k*4, dtype="<f4", shape=(n,k))
    return ids, dists


def write_matrix(path, rows):
    rows = np.asarray(rows, dtype="<f4")
    with Path(path).open("wb") as f:
        f.write(struct.pack("<II", *rows.shape))
        rows.tofile(f)


def write_truthset(path, ids, distances):
    ids = np.asarray(ids, dtype="<u4")
    distances = np.asarray(distances, dtype="<f4")
    assert ids.shape == distances.shape
    with Path(path).open("wb") as f:
        f.write(struct.pack("<II", *ids.shape))
        ids.tofile(f)
        distances.tofile(f)


def allocate(total, weights, capacities):
    """Proportional allocation subject to unique per-cluster query capacities."""
    weights = np.asarray(weights, dtype=float)
    caps = np.asarray(capacities, dtype=np.int64)
    if total < 0 or total > int(caps.sum()) or len(caps) != len(weights):
        raise ValueError("insufficient unique queries / invalid allocation")
    if np.any(weights < 0):
        raise ValueError("negative weights")
    counts = np.zeros_like(caps)
    remaining = int(total)
    while remaining:
        free = caps-counts
        active = np.flatnonzero(free > 0)
        w = weights[active]
        if not w.sum():
            w = np.ones(len(active))
        targets = remaining*w/w.sum()
        take = np.minimum(np.floor(targets).astype(np.int64), free[active])
        if not take.any():
            take[np.argmax(targets)] = 1
        counts[active] += take
        remaining -= int(take.sum())
    return counts


def sample_quotas(pools, quotas, rng):
    rows = []
    for pool, count in zip(pools, quotas):
        if count > len(pool):
            raise ValueError("cluster has insufficient distinct query vectors")
        rows.extend(int(x) for x in rng.choice(pool, size=int(count), replace=False))
    return np.asarray(rows, dtype=np.int64)


def burst_order(ids, labels, clusters, burst):
    buckets = {int(c): deque(int(x) for x in ids if labels[x] == c) for c in clusters}
    out = []
    while any(buckets.values()):
        for c in clusters:
            q = buckets[int(c)]
            for _ in range(min(burst, len(q))):
                out.append(q.popleft())
    return np.asarray(out, dtype=np.int64)


def generate_workloads(args, labels, rng):
    total = args.num_queries
    if total != len(labels):
        raise ValueError("full-pool mode requires --num-queries equal to source rows")
    clusters = np.unique(labels).tolist()
    if len(clusters) < 4:
        raise ValueError("at least four nonempty clusters required")
    pools = [np.flatnonzero(labels == c) for c in clusters]
    original = np.arange(total, dtype=np.int64)
    w2 = rng.permutation(original)
    w3 = burst_order(w2, labels, clusters, args.burst_size)
    # Random rank assignment avoids systematically favoring large clusters.
    ranked = rng.permutation(clusters).tolist()
    ranks = np.arange(1, len(ranked)+1, dtype=float)
    weights = ranks**(-args.zipf_theta)
    targets = total*weights/weights.sum()
    quotas = np.floor(targets).astype(int)
    quotas[np.argsort(-(targets-quotas), kind="stable")[:total-int(quotas.sum())]] += 1
    selected = []
    for c, count in zip(ranked, quotas):
        pool = np.flatnonzero(labels == c)
        first = rng.permutation(pool)[:count]
        extra = int(count)-len(first)
        if extra:
            # Balanced repeats: each ID appears at most ceil(count/capacity).
            cycles, tail = divmod(extra, len(pool))
            first = np.concatenate([first, np.tile(pool, cycles), rng.permutation(pool)[:tail]])
        selected.extend(first.tolist())
    w4 = rng.permutation(np.asarray(selected, dtype=np.int64))
    # Assign whole clusters to four approximately balanced topic groups.
    groups = [[] for _ in range(4)]
    sizes = [0]*4
    for pool in sorted(pools, key=len, reverse=True):
        i = int(np.argmin(sizes))
        groups[i].extend(pool.tolist())
        sizes[i] += len(pool)
    # Each group contributes hot_ratio of its IDs to its own phase,
    # distributing the remainder evenly across the other phases.
    phases = [[] for _ in range(4)]
    for i, group in enumerate(groups):
        ids = rng.permutation(group)
        hot = int(round(len(ids)*args.hot_ratio))
        phases[i].extend(ids[:hot].tolist())
        for j, part in zip([j for j in range(4) if j != i], np.array_split(ids[hot:],3)):
            phases[j].extend(part.tolist())
    phase_arrays = [rng.permutation(np.asarray(p,dtype=np.int64)) for p in phases]
    return dict(
        W1_original=(original,None),
        W2_random_shuffled=(w2,None),
        W3_clustered_burst=(w3,None),
        W4_zipfian=(w4,None),
        W5_phase_shifting=(np.concatenate(phase_arrays),np.repeat(np.arange(4),[len(p) for p in phase_arrays]))
    ),clusters,dict(zip(ranked,quotas.tolist()))


def digest(path):
    h = hashlib.sha256()
    with Path(path).open("rb") as f:
        for chunk in iter(lambda:f.read(1048576),b""):
            h.update(chunk)
    return h.hexdigest()


def verify(root, query_file, gt_file):
    originals = load_matrix(query_file)
    gid, gd = load_truthset(gt_file,len(originals))
    names = ["W1_original", "W2_random_shuffled", "W3_clustered_burst", "W4_zipfian", "W5_phase_shifting"]
    paths = [Path(root)/name for name in names]
    if len(paths)!=5:
        raise ValueError("expected five workload directories")
    id_map = {}
    for path in paths:
        ids = np.load(path/"query_ids.npy",allow_pickle=False)
        if ids.ndim!=1 or len(ids)!=len(originals) or not np.issubdtype(ids.dtype,np.integer):
            raise ValueError(f"{path}: invalid or duplicate IDs")
        if path.name != "W4_zipfian" and len(np.unique(ids)) != len(ids):
            raise ValueError(f"{path}: unexpected duplicate IDs")
        if ids.min()<0 or ids.max()>=len(originals):
            raise ValueError(f"{path}: ID out of bounds")
        q = load_matrix(path/"query.bin")
        g1,g2 = load_truthset(path/"groundtruth.bin",len(ids))
        if not np.array_equal(q,originals[ids]):
            raise ValueError(f"{path}: query row mismatch")
        if not np.array_equal(g1,gid[ids]) or not np.array_equal(g2,gd[ids]):
            raise ValueError(f"{path}: groundtruth mapping mismatch")
        id_map[path.name] = ids
    if not np.array_equal(np.sort(id_map["W2_random_shuffled"]),
                          np.sort(id_map["W3_clustered_burst"])):
        raise ValueError("W2/W3 must contain identical query IDs")
    if not np.array_equal(id_map["W1_original"], np.arange(len(originals))):
        raise ValueError("W1 must preserve original order")
    return {k:len(v) for k,v in id_map.items()}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--query-file",type=Path,required=True)
    p.add_argument("--gt-file",type=Path,required=True)
    p.add_argument("--output-dir",type=Path,required=True)
    p.add_argument("--num-clusters",type=int,default=32)
    p.add_argument("--num-queries",type=int,default=10000)
    p.add_argument("--burst-size",type=int,default=64)
    p.add_argument("--zipf-theta",type=float,default=.8)
    p.add_argument("--hot-ratio",type=float,default=.7)
    p.add_argument("--seed",type=int,default=42)
    p.add_argument("--overwrite",action="store_true")
    p.add_argument("--verify-only",action="store_true")
    a=p.parse_args()
    if a.verify_only:
        print(json.dumps(verify(a.output_dir,a.query_file,a.gt_file),indent=2))
        return
    if any(v<=0 for v in (a.num_clusters,a.num_queries,a.burst_size)):
        p.error("counts, cluster numbers and burst size must be positive")
    if a.num_clusters<4:
        p.error("at least four clusters required")
    if not (.25<=a.hot_ratio<=1) or not np.isfinite(a.zipf_theta) or a.zipf_theta<0:
        p.error("hot-ratio must be in [0.25,1], theta must be nonnegative")
    if a.output_dir.exists() and any(a.output_dir.iterdir()) and not a.overwrite:
        p.error("output directory not empty; explicitly use --overwrite")
    q = load_matrix(a.query_file)
    gt_ids,gt_dists=load_truthset(a.gt_file,len(q))
    if a.num_clusters>len(q):
        p.error("more clusters than queries")
    from sklearn.cluster import MiniBatchKMeans
    km=MiniBatchKMeans(n_clusters=a.num_clusters,random_state=a.seed,
                       batch_size=1024,n_init=5,max_iter=100)
    labels=km.fit_predict(np.asarray(q,dtype=np.float32))
    rng=np.random.default_rng(a.seed)
    workloads,clusters,zipf_counts=generate_workloads(a,labels,rng)
    a.output_dir.mkdir(parents=True,exist_ok=True)
    for directory in a.output_dir.glob("W*"):
        if directory.is_dir() and a.overwrite:
            import shutil
            shutil.rmtree(directory)
    np.save(a.output_dir/"cluster_labels.npy",labels)
    np.save(a.output_dir/"cluster_centroids.npy",km.cluster_centers_)
    result={}
    for name,(ids,phases) in workloads.items():
        unique, multiplicity = np.unique(ids, return_counts=True)
        if len(ids)!=a.num_queries or (name!="W4_zipfian" and len(unique)!=len(ids)):
            raise ValueError(f"{name}: invalid request count or repeats")
        dest=a.output_dir/name
        dest.mkdir()
        write_matrix(dest/"query.bin",q[ids])
        write_truthset(dest/"groundtruth.bin",gt_ids[ids],gt_dists[ids])
        np.save(dest/"query_ids.npy",ids)
        with (dest/"query_trace.csv").open("w",newline="") as f:
            w=csv.writer(f)
            w.writerow(["execution_position","original_query_id","cluster_id","phase_id"])
            for pos,idx in enumerate(ids):
                w.writerow([pos,int(idx),int(labels[idx]),"" if phases is None else int(phases[pos])])
        meta=dict(workload=name,query_count=len(ids),dimensions=q.shape[1],
                  seed=a.seed,clusters=clusters,burst_size=a.burst_size,
                  zipf_theta=a.zipf_theta,hot_ratio=a.hot_ratio,
                  total_requests=len(ids),unique_query_ids=len(unique),
                  repeated_requests=len(ids)-len(unique),repeat_ratio=1-len(unique)/len(ids),
                  max_repeat_per_query=int(multiplicity.max()),
                  cluster_counts=np.bincount(labels[ids],minlength=a.num_clusters).tolist(),
                  phase_cluster_counts=None if phases is None else [np.bincount(labels[ids[phases==t]],minlength=a.num_clusters).tolist() for t in np.unique(phases)])
        (dest/"metadata.json").write_text(json.dumps(meta,indent=2)+"\n")
        result[name]=meta
    manifest=dict(version=2,source_query=str(a.query_file.resolve()),
                  source_gt=str(a.gt_file.resolve()),
                  query_sha256=digest(a.query_file),gt_sha256=digest(a.gt_file),
                  zipf_actual_counts=zipf_counts,workloads=result)
    (a.output_dir/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
    print(json.dumps(dict(output=str(a.output_dir.resolve()),
                          validated=verify(a.output_dir,a.query_file,a.gt_file)),indent=2))


if __name__=="__main__":
    main()
