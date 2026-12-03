#!/usr/bin/env python3
"""Generate real SIFT fbin row IDs as entry candidates (offline)."""
import argparse
import json
from pathlib import Path
import numpy as np
from sklearn.cluster import KMeans

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--base-file", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--counts", nargs="+", type=int, default=[8, 32, 64])
    p.add_argument("--sample-size", type=int, default=100000)
    p.add_argument("--seed", type=int, default=42)
    a = p.parse_args()
    path = Path(a.base_file)
    with path.open("rb") as f:
        n, d = map(int, np.fromfile(f, dtype="<u4", count=2))
    if not n or not d or path.stat().st_size != 8 + n*d*4:
        raise ValueError("expected a standard float32 fbin")
    if min(a.counts) < 1 or max(a.counts) > min(n, a.sample_size, 4096):
        raise ValueError("invalid entry counts/sample size")
    base = np.memmap(path, dtype="<f4", mode="r", offset=8, shape=(n,d))
    rng = np.random.default_rng(a.seed)
    ids = np.sort(rng.choice(n, min(n,a.sample_size), replace=False))
    x = np.asarray(base[ids], dtype=np.float32)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    for k in sorted(set(a.counts)):
        km = KMeans(n_clusters=k, random_state=a.seed, n_init=10).fit(x)
        chosen = []
        for j, center in enumerate(km.cluster_centers_):
            members = np.flatnonzero(km.labels_ == j)
            if not len(members):
                raise RuntimeError("empty cluster")
            delta = x[members] - center
            idx = members[np.argmin(np.einsum("ij,ij->i",delta,delta))]
            chosen.append(int(ids[idx]))
        assert len(set(chosen)) == k
        np.savetxt(out / f"entries_{k}.txt", chosen, fmt="%d")
        print(k, chosen)
    (out/"metadata.json").write_text(json.dumps(dict(base=str(path),n=n,d=d,seed=a.seed,sample_size=len(ids),counts=a.counts),indent=2)+"\n")
if __name__ == "__main__":
    main()
