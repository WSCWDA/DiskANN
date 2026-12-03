#!/usr/bin/env bash
set -euo pipefail
: "${BIN:?set BIN}" "${INDEX:?set INDEX}" "${QUERIES:?set QUERIES}" "${GT:?set GT}" "${OUT:?set OUT}" "${ENTRIES:?set ENTRIES}"
mkdir -p "$OUT"
for rep in $(seq 1 "${REPS:-5}"); do
  for e in 1 8 32 64; do
    dir="$OUT/E${e}/rep${rep}"
    mkdir -p "$dir"
    args=(--qshape-grouping original)
    if [[ "$e" != 1 ]]; then
      args=(--qshape-grouping nearest-entry --qshape-entry-file "$ENTRIES/entries_${e}.txt")
    fi
    "$BIN" --data_type float --dist_fn l2 --index_path_prefix "$INDEX" \
      --query_file "$QUERIES" --gt_file "$GT" --result_path "$dir/result" \
      --recall_at 10 --search_list "${L:-100}" --beamwidth 64 --num_threads "${T:-64}" \
      --num_nodes_to_cache 0 --qshape-enable 1 --qshape-sharing off --qshape-retention none \
      --qshape-scheduler reorder --qshape-output-prefix "$dir/metrics" "${args[@]}" 2>&1 | tee "$dir/run.log"
  done
done
python3 - "$OUT" <<'PY'
import csv, pathlib, sys
root=pathlib.Path(sys.argv[1])
rows=[]
for p in sorted(root.glob("E*/rep*/metrics_L*_entry_metrics.csv")):
    with p.open() as f:
        r=next(csv.DictReader(f))
    r["entries"]=p.parent.parent.name[1:]
    r["repeat"]=p.parent.name[3:]
    summaries=list(p.parent.glob("metrics_L"+r["L"]+"*_summary.csv"))
    if len(summaries)!=1:
        raise RuntimeError(f"expected one summary in {p.parent}: {summaries}")
    with summaries[0].open() as f:
        s=next(csv.DictReader(f))
    if int(s["completion_errors"]) or int(s["queries"])!=int(r["queries"]):
        raise RuntimeError(f"invalid run: {p}")
    for key in ("logical_node_reads","submitted_reads","submitted_bytes"):
        r[key+"_per_query"]=float(s[key])/int(s["queries"])
    r["e2e_qps"]=int(s["queries"])*1e9/int(s["elapsed_ns"])
    rows.append(r)
if not rows:
    raise RuntimeError("no metrics")
with (root/"entry_results.csv").open("w") as f:
    w=csv.DictWriter(f,fieldnames=list(rows[0]))
    w.writeheader()
    w.writerows(rows)
PY
