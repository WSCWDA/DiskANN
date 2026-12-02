#!/usr/bin/env python3
"""Standard and controlled SIFT1M workloads; exact L2 truth for synthetic variants."""
import argparse
import csv
import json
from pathlib import Path
import numpy as np
from sklearn.cluster import MiniBatchKMeans
from generate import load_matrix, load_truthset, write_matrix, write_truthset, generate_workloads, digest

def variants(q, parents, alpha, rng):
    x=np.asarray(q[parents],dtype=np.float64)
    noise=rng.normal(size=x.shape)
    noise/=np.linalg.norm(noise,axis=1,keepdims=True)
    scale=np.linalg.norm(x,axis=1,keepdims=True)
    if np.any(scale==0):
        raise ValueError("zero-norm prototype")
    result=(x+alpha*scale*noise).astype(np.float32)
    if not np.isfinite(result).all() or len(np.unique(result,axis=0))!=len(result):
        raise ValueError("nonfinite or duplicate variants; adjust alpha")
    return result

def exact_truth(index, q, k, batch):
    ids=[]; distances=[]
    for start in range(0,len(q),batch):
        d,i=index.search(np.ascontiguousarray(q[start:start+batch],dtype=np.float32),k)
        if np.any(i<0) or not np.isfinite(d).all():
            raise ValueError("invalid exact search result")
        ids.append(i.astype(np.uint32)); distances.append(d)
    return np.concatenate(ids),np.concatenate(distances)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("base-file","query-file","gt-file","output-dir"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--num-queries",type=int,default=10000)
    p.add_argument("--num-clusters",type=int,default=32)
    p.add_argument("--burst-size",type=int,default=64)
    p.add_argument("--hot-ratio",type=float,default=.7)
    p.add_argument("--zipf-theta",type=float,default=.8)
    p.add_argument("--prototypes",type=int,default=2000)
    p.add_argument("--alpha",type=float,default=.05)
    p.add_argument("--seed",type=int,default=42)
    p.add_argument("--gt-batch",type=int,default=128)
    p.add_argument("--threads",type=int,default=16)
    p.add_argument("--include-repeat-control",action="store_true")
    a=p.parse_args()
    if not (0<a.alpha<=1 and np.isfinite(a.zipf_theta) and a.zipf_theta>=0 and .25<=a.hot_ratio<=1):
        p.error("invalid alpha, theta or hot ratio")
    if min(a.num_queries,a.burst_size,a.gt_batch,a.threads,a.prototypes)<=0 or a.num_clusters<4:
        p.error("invalid counts")
    q=load_matrix(a.query_file); base=load_matrix(a.base_file)
    gi,gd=load_truthset(a.gt_file,len(q))
    if len(q)!=a.num_queries or q.shape[1]!=base.shape[1] or not 4<=a.num_clusters<=len(q):
        p.error("source count or dimensions mismatch")
    if a.prototypes>len(q) or len(q)%a.prototypes or gi.shape[1]>len(base):
        p.error("prototype count must divide query count; GT K must fit base")
    if a.output_dir.exists():
        p.error("use a new output directory")
    if not np.isfinite(q).all() or not np.isfinite(base).all() or gi.max()>=len(base):
        p.error("invalid source vectors or GT IDs")
    import faiss
    faiss.omp_set_num_threads(a.threads)
    index=faiss.IndexFlatL2(base.shape[1])
    for start in range(0,len(base),65536):
        index.add(np.ascontiguousarray(base[start:start+65536],dtype=np.float32))
    rng=np.random.default_rng(a.seed)
    km=MiniBatchKMeans(n_clusters=a.num_clusters,random_state=a.seed,batch_size=1024,n_init=5,max_iter=100)
    labels=km.fit_predict(q)
    old,_,_=generate_workloads(a,labels,rng)
    prototypes=rng.choice(len(q),a.prototypes,replace=False)
    # Both variants use the same prototype pool and alpha. Uniform uses
    # equal quotas; Zipf guarantees each prototype appears at least once.
    uniform=rng.permutation(np.repeat(prototypes,len(q)//len(prototypes)))
    weights=np.arange(1,len(prototypes)+1,dtype=float)**(-a.zipf_theta)
    target=(len(q)-len(prototypes))*weights/weights.sum()
    quota=np.floor(target).astype(int)
    quota[np.argsort(-(target-quota),kind="stable")[:len(q)-len(prototypes)-int(quota.sum())]]+=1
    zipf=rng.permutation(np.repeat(prototypes,quota+1))
    a.output_dir.mkdir(parents=True)
    np.save(a.output_dir/"cluster_labels.npy",labels)
    np.save(a.output_dir/"prototype_ids.npy",prototypes)
    np.save(a.output_dir/"cluster_centroids.npy",km.cluster_centers_)
    manifest={"version":1,"parameters":{k:str(v) if isinstance(v,Path) else v for k,v in vars(a).items()},
              "source_hashes":{k:digest(v) for k,v in [("base",a.base_file),("query",a.query_file),("gt",a.gt_file)]},
              "workloads":{}}
    def emit(level,name,parents,phases,synthetic):
        dest=a.output_dir/level/name
        dest.mkdir(parents=True)
        x=variants(q,parents,a.alpha,rng) if synthetic else q[parents]
        ids,dist=exact_truth(index,x,gi.shape[1],a.gt_batch) if synthetic else (gi[parents],gd[parents])
        write_matrix(dest/"query.bin",x)
        write_truthset(dest/"groundtruth.bin",ids,dist)
        # Row IDs are unique within synthetic workloads; parent IDs may repeat.
        np.save(dest/"query_ids.npy",np.arange(len(x)) if synthetic else parents)
        np.save(dest/"parent_query_ids.npy",parents)
        c=km.predict(x) if synthetic else labels[parents]
        np.save(dest/"request_cluster_ids.npy",c)
        with (dest/"query_trace.csv").open("w",newline="") as f:
            w=csv.writer(f);w.writerow(["execution_position","original_query_id","cluster_id","phase_id"])
            for i,parent in enumerate(parents):
                w.writerow([i,int(parent),int(c[i]),"" if phases is None else int(phases[i])])
        unique=len(np.unique(x,axis=0))
        _,mult=np.unique(parents,return_counts=True)
        meta=dict(workload=name,level=level,total_requests=len(x),synthetic=synthetic,
                  unique_vectors=unique,vector_repeat_ratio=1-unique/len(x),
                  unique_parent_ids=len(mult),max_parent_multiplicity=int(mult.max()),
                  cluster_counts=np.bincount(c,minlength=a.num_clusters).tolist(),
                  phase_lengths=None if phases is None else np.bincount(phases).tolist(),
                  groundtruth="exact_faiss_flat_l2_squared" if synthetic else "original_rows")
        if not np.array_equal(load_matrix(dest/"query.bin"),x):
            raise ValueError("query roundtrip mismatch")
        ri,rd=load_truthset(dest/"groundtruth.bin",len(x))
        if not np.array_equal(ri,ids) or not np.array_equal(rd,dist):
            raise ValueError("GT roundtrip mismatch")
        (dest/"metadata.json").write_text(json.dumps(meta,indent=2)+"\n")
        manifest["workloads"][level+"/"+name]=meta
    for name in ("W1_original","W2_random_shuffled","W3_clustered_burst","W5_phase_shifting"):
        parents,phases=old[name]
        emit("standard" if name.startswith("W1") else "controlled",name,parents,phases,False)
    emit("controlled","W6_variant_uniform",uniform,None,True)
    emit("controlled","W7_variant_zipf",zipf,None,True)
    if a.include_repeat_control:
        emit("controlled","W4_zipfian",old["W4_zipfian"][0],None,False)
    (a.output_dir/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
    print(json.dumps(manifest["workloads"],indent=2))

if __name__=="__main__":
    main()
