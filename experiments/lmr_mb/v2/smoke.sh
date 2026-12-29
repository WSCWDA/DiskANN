#!/usr/bin/env bash
set -euo pipefail
BIN=$1
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
COMMON=(--graph "$D/graph.bin" --regions 8 --nodes-per-region 128 --approach-width 1 --approach-depth 3 --converge-nodes 8 --queries 64 --threads 2 --contexts 2 --io-credit 8 --group-capacity 4 --pending-window 16 --direct 1)
"$BIN" generate "${COMMON[@]}"
for w in uniform zipf mq; do
 for s in 0 1 2 3 4 5 6; do
  "$BIN" bench "${COMMON[@]}" --workload "$w" --stage "$s" --out "$D/results.csv"
 done
done
python3 - "$D/results.csv" <<'PY'
import csv,sys
r=list(csv.DictReader(open(sys.argv[1])))
assert len(r)==21
for x in r:
 n=lambda k:int(x[k])
 assert n('logical_io')==64*11
 assert n('logical_io')==n('physical_io')+n('inflight_hits')+n('ready_hits')
 assert n('frontier_hits')<=n('inflight_hits')
 assert n('peak_ready_payload_upper_bytes')<=4*1024**2
 assert n('peak_active_upper')<=4
print('PASS: 21 configurations')
PY
