#!/usr/bin/env bash
set -euo pipefail
BIN=${BIN:-./build-lmr-v2/lmr_v2}
GRAPH=${GRAPH:?set GRAPH}
OUT=${OUT:?set OUT}
mkdir -p "$OUT"
test ! -e "$OUT/results.csv" || { echo "choose a fresh OUT"; exit 1; }
git rev-parse HEAD > "$OUT/git_commit.txt"
lscpu > "$OUT/lscpu.txt"
lsblk -o NAME,MODEL,SIZE,ROTA,TRAN,MOUNTPOINT > "$OUT/lsblk.txt"
findmnt -T "$GRAPH" > "$OUT/filesystem.txt"
COMMON=(--graph "$GRAPH" --regions "${REGIONS:-1024}" --nodes-per-region "${NODES_PER_REGION:-4096}" --queries "${QUERIES:-100000}" --threads "${T:-16}" --contexts "${C:-2}" --group-capacity "${G:-8}" --pending-window "${WINDOW:-256}" --io-credit "${CREDIT:-512}" --approach-depth 8 --approach-width 1 --converge-nodes 64 --converge-width 8 --zipf-alpha 0.8 --task-size 4 --correlated 0.8 --region-accuracy "${ACCURACY:-1}" --direct 1 --seed 42 --ready-mib "${READY:-4}")
for ((r=1;r<=${REPS:-3};r++)); do
 for w in ${WORKLOADS:-uniform zipf mq}; do
  ratio=${SHARED:-0.5}; if [[ $w == uniform ]]; then ratio=${UNIFORM_SHARED:-0}; fi
  for s in $(printf '%s\n' ${STAGES:-0 1 2 3 4 5 6} | shuf); do
   "$BIN" bench "${COMMON[@]}" --workload "$w" --shared-ratio "$ratio" --stage "$s" --rep "$r" --out "$OUT/results.csv" | tee -a "$OUT/run.log"
  done
 done
done
