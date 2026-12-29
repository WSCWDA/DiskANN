#!/usr/bin/env bash
set -euo pipefail
# GRAPH=/mnt/gds/lmr_mb/graph.bin REPS=3 T=16 bash experiments/lmr_mb/run_matrix.sh
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BIN="${BIN:-$ROOT/build-lmr/lmr_bench}"
GRAPH="${GRAPH:-}"
OUT="${OUT:-$ROOT/lmr-results}"
REGIONS="${REGIONS:-1024}"
NODES_PER_REGION="${NODES_PER_REGION:-4096}"
QUERIES="${QUERIES:-10000}"
T="${T:-16}"
CONTEXTS="${CONTEXTS:-8}"
IO_CREDIT="${IO_CREDIT:-32}"
REPS="${REPS:-3}"

if [[ -z "$GRAPH" || ! -f "$GRAPH" ]]; then
  echo "Set GRAPH to the existing benchmark data file; run 'generate' first." >&2
  exit 2
fi
if [[ ! -x "$BIN" ]]; then
  echo "Missing binary: $BIN; run cmake build first." >&2
  exit 2
fi
mkdir -p "$OUT"
CSV="$OUT/results.csv"
date -u '+%Y-%m-%dT%H:%M:%SZ' > "$OUT/run_start_utc.txt"
uname -a > "$OUT/system.txt"
printf 'graph=%s\nregions=%s\nnodes_per_region=%s\nqueries=%s\nthreads=%s\ncontexts=%s\nio_credit_per_worker=%s\n' \
  "$GRAPH" "$REGIONS" "$NODES_PER_REGION" "$QUERIES" "$T" "$CONTEXTS" "$IO_CREDIT" >> "$OUT/system.txt"

common=(
  bench --graph "$GRAPH" --regions "$REGIONS" --nodes-per-region "$NODES_PER_REGION"
  --queries "$QUERIES" --threads "$T" --contexts "$CONTEXTS"
  --approach-depth 8 --approach-width 2
  --converge-nodes 64 --converge-width 16 --shared-ratio 0.5
  --io-credit "$IO_CREDIT" --direct 1 --seed 42 --out "$CSV"
)
conditions=("openmp fifo 0" "reactor fifo 0" "reactor locality 0" "reactor locality 1")
workloads=("zipf" "mq" "uniform")
for rep in $(seq 1 "$REPS"); do
  echo "==== repetition $rep / $REPS ===="
  for workload in "${workloads[@]}"; do
    mapfile -t order < <(printf '%s\n' "${conditions[@]}" | shuf)
    for condition in "${order[@]}"; do
      read -r engine scheduler sharing <<<"$condition"
      extra=()
      if [[ "$workload" == "zipf" ]]; then extra=(--zipf-alpha 0.8); fi
      if [[ "$workload" == "mq" ]]; then extra=(--task-size 4 --correlated 0.8); fi
      printf 'rep=%s workload=%s engine=%s scheduler=%s sharing=%s\n' \
        "$rep" "$workload" "$engine" "$scheduler" "$sharing"
      "$BIN" "${common[@]}" --workload "$workload" \
        --engine "$engine" --scheduler "$scheduler" --sharing "$sharing" \
        "${extra[@]}"
    done
  done
done
echo "Results: $CSV"
echo "No real PipeANN/CatapultDB; no ANN recall. Inspect physical I/O and P99 together."
