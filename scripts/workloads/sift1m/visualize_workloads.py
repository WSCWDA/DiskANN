#!/usr/bin/env python3
"""Visualize five full-pool 10K QShape workloads."""
import argparse
import csv
from pathlib import Path
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from sklearn.decomposition import PCA
from generate import load_matrix

NAMES = ["W1_original", "W2_random_shuffled", "W3_clustered_burst",
         "W4_zipfian", "W5_phase_shifting"]
TITLES = ["W1 Original", "W2 Random", "W3 Burst", "W4 Zipfian", "W5 Phase-Shifting"]
plt.rcParams.update({"pdf.fonttype":42,"svg.fonttype":"none","font.size":10,
                     "axes.spines.top":False,"axes.spines.right":False})

def load(root):
    labels = np.load(root/"cluster_labels.npy", allow_pickle=False)
    data = []
    for name in NAMES:
        p = root/name
        ids = np.load(p/"query_ids.npy", allow_pickle=False)
        q = load_matrix(p/"query.bin")
        with (p/"query_trace.csv").open() as f:
            rows = list(csv.DictReader(f))
        if ids.shape != (10000,) or len(q)!=len(ids) or len(rows)!=len(ids):
            raise ValueError(f"{name}: expected 10000 aligned rows")
        if not np.issubdtype(ids.dtype,np.integer) or ids.min()<0 or ids.max()>=len(labels):
            raise ValueError(f"{name}: invalid IDs")
        c = labels[ids]
        if any(int(r["execution_position"])!=i or int(r["original_query_id"])!=ids[i]
               or int(r["cluster_id"])!=c[i] for i,r in enumerate(rows)):
            raise ValueError(f"{name}: trace mismatch")
        phases = np.array([int(r["phase_id"]) if r["phase_id"] else -1 for r in rows])
        data.append((ids,q,c,phases))
    return data,int(labels.max())+1

def save(fig,out,name):
    for ext in ("png","pdf","svg"):
        fig.savefig(out/f"{name}.{ext}",dpi=300,bbox_inches="tight")
    plt.close(fig)

def heat(c,k,w):
    edges = np.r_[np.arange(0,len(c),w),len(c)]
    m = np.stack([np.bincount(c[a:b],minlength=k)/(b-a)
                  for a,b in zip(edges[:-1],edges[1:])],axis=1)
    return edges,m

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--workload-dir",type=Path,required=True)
    p.add_argument("--window",type=int,default=64)
    p.add_argument("--out-dir",type=Path)
    a=p.parse_args()
    if a.window<=0: p.error("window must be positive")
    data,k=load(a.workload_dir)
    out=a.out_dir or a.workload_dir/"figures"
    out.mkdir(parents=True,exist_ok=True)
    pca=PCA(n_components=2,random_state=42).fit(data[0][1])
    ref=pca.transform(data[0][1])
    counts=[np.bincount(d[2],minlength=k) for d in data]
    mats=[heat(d[2],k,a.window) for d in data]
    ymax=max(x.max()/x.sum()*100 for x in counts)*1.1
    vmax=max(m.max() for _,m in mats)
    stats=[]
    for name,(ids,q,c,ph),cnt in zip(NAMES,data,counts):
        _,mult=np.unique(ids,return_counts=True)
        prob=cnt/cnt.sum()
        pos=prob[prob>0]
        stats.append(dict(workload=name,total_requests=len(ids),unique_query_ids=len(mult),
            repeat_ratio=1-len(mult)/len(ids),max_repeat=int(mult.max()),
            adjacent_same_cluster=float(np.mean(c[:-1]==c[1:])),
            normalized_entropy=float(-np.sum(pos*np.log(pos))/np.log(k)) if k>1 else 0,
            top_cluster_share=float(prob.max()),
            random_same_cluster=float(np.sum(cnt*(cnt-1))/(len(ids)*(len(ids)-1)))))
    def draw_heat(ax,i):
        edges,m=mats[i]
        im=ax.pcolormesh(edges,np.arange(k+1)-.5,m,cmap="YlGnBu",vmin=0,vmax=vmax,shading="flat")
        for x in np.flatnonzero(np.diff(data[i][3]))+1:
            ax.axvline(x,color="red",ls="--",lw=.8)
        ax.set_xlabel("Query position")
        ax.set_title(f"{TITLES[i]} | ASCR {stats[i]['adjacent_same_cluster']:.1%}",fontsize=9)
        return im
    fig,axs=plt.subplots(3,5,figsize=(17,8),constrained_layout=True)
    for i,(ids,q,c,ph) in enumerate(data):
        xy=pca.transform(q)
        ax=axs[0,i]
        ax.scatter(*ref.T,s=2,color="lightgray",alpha=.25,rasterized=True)
        ax.scatter(*xy.T,c=c,cmap="turbo",vmin=0,vmax=k-1,s=3,alpha=.5,rasterized=True)
        ax.set(xlim=(ref[:,0].min(),ref[:,0].max()),ylim=(ref[:,1].min(),ref[:,1].max()),xlabel="PC 1",title=TITLES[i])
        im=draw_heat(axs[1,i],i)
        axs[2,i].bar(np.arange(k),counts[i]/len(ids)*100)
        axs[2,i].set(xlabel="Cluster ID",ylim=(0,ymax))
    for ax,label in zip(axs[:,0],["PC 2","Cluster ID","Request share (%)"]): ax.set_ylabel(label)
    fig.colorbar(im,ax=axs[1,:],label="Cluster fraction")
    save(fig,out,"workload_overview")
    fig,axs=plt.subplots(1,5,figsize=(16,3.2),sharey=True,constrained_layout=True)
    for i,ax in enumerate(axs): im=draw_heat(ax,i)
    axs[0].set_ylabel("Cluster ID")
    fig.colorbar(im,ax=axs,label="Cluster fraction")
    save(fig,out,"temporal_locality")
    lags=np.unique(np.r_[np.geomspace(1,2048,100).astype(int),63,64,65])
    fig,ax=plt.subplots(figsize=(5.5,3.2))
    for title,(_,_,c,_) in zip(TITLES,data):
        ax.plot(lags,[np.mean(c[:-j]==c[j:]) for j in lags],label=title)
    ax.set(xscale="log",xlabel="Query distance (k)",ylabel="Same-cluster probability",ylim=(0,1))
    ax.legend(fontsize=8,frameon=False);ax.grid(alpha=.2)
    save(fig,out,"same_cluster_probability")
    fig,ax=plt.subplots(figsize=(5.5,3.2))
    for title,cnt in zip(TITLES,counts):
        ax.plot(np.arange(1,k+1),np.sort(cnt)[::-1]/cnt.sum()*100,label=title)
    ax.set(xlabel="Cluster popularity rank",ylabel="Request share (%)")
    ax.legend(fontsize=8,frameon=False);ax.grid(alpha=.2)
    save(fig,out,"cluster_popularity")
    fig,ax=plt.subplots(figsize=(5.5,3.2))
    u=np.array([1-s["repeat_ratio"] for s in stats])*100
    x=np.arange(5)
    ax.bar(x,u,label="Unique IDs")
    ax.bar(x,100-u,bottom=u,label="Repeated requests")
    for i,v in enumerate(u): ax.text(i,v/2,f"{v:.1f}%",ha="center",va="center",color="white")
    ax.set(xticks=x,xticklabels=["W1","W2","W3","W4","W5"],ylabel="Request fraction (%)",ylim=(0,100))
    ax.legend(frameon=False,fontsize=8)
    save(fig,out,"unique_query_ratio")
    with (out/"workload_statistics.csv").open("w",newline="") as f:
        writer=csv.DictWriter(f,fieldnames=list(stats[0]))
        writer.writeheader();writer.writerows(stats)
    print(f"Figures and statistics saved to {out}")

if __name__=="__main__":
    main()
