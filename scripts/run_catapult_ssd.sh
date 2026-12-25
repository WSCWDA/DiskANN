#!/usr/bin/env bash
# Run fair medoid vs CatapultDB-SSD comparisons on the same DiskANN SSD index.
# Example:
# INDEX_PREFIX=/mnt/gds/.../sift1M_disk QUERY_FILE=/mnt/gds/.../query.bin \
#   GT_FILE=/mnt/gds/.../truth.bin SEARCH_BIN=./build-catapult/apps/search_disk_index \
#   bash scripts/run_catapult_ssd.sh
set -euo pipefail

: "${INDEX_PREFIX:?Set INDEX_PREFIX to an existing DiskANN SSD index prefix}"
: "${QUERY_FILE:?Set QUERY_FILE to the query binary}"
SEARCH_BIN="${SEARCH_BIN:-./build-catapult/apps/search_disk_index}"
GT_FILE="${GT_FILE:-null}"
OUT_DIR="${OUT_DIR:-/tmp/catapultdb-ssd}"
DATA_TYPE="${DATA_TYPE:-float}"
DIST_FN="${DIST_FN:-l2}"
T="${T:-64}"
W="${W:-64}"
L="${L:-100}"
K="${K:-10}"
CACHES="${CACHES:-0}"
H="${H:-8}"
B="${B:-40}"
SEED="${SEED:-42}"
ORDERED="${ORDERED:-0}"

[[ -x "$SEARCH_BIN" ]] || { echo "Search executable missing: $SEARCH_BIN" >&2; exit 1; }
[[ -f "$QUERY_FILE" ]] || { echo "Query file missing: $QUERY_FILE" >&2; exit 1; }
if [[ "$GT_FILE" != null && "$GT_FILE" != NULL ]]; then
  [[ -f "$GT_FILE" ]] || { echo "Ground-truth file missing: $GT_FILE" >&2; exit 1; }
fi
mkdir -p "$OUT_DIR"

# Never mix outputs from two independently run policies or different L values.
for mode in medoid catapult; do
    echo "==== mode=$mode threads=$T L=$L W=$W K=$K cache=$CACHES ===="
    args=(
        --data_type "$DATA_TYPE"
        --dist_fn "$DIST_FN"
        --index_path_prefix "$INDEX_PREFIX"
        --query_file "$QUERY_FILE"
        --gt_file "$GT_FILE"
        --result_path "$OUT_DIR/$mode"
        --recall_at "$K"
        --search_list "$L"
        --beamwidth "$W"
        --num_threads "$T"
        --num_nodes_to_cache "$CACHES"
        --entry_mode "$mode"
        --entry_selection_csv "$OUT_DIR/${mode}_entry_stats.csv"
    )
    if [[ "$mode" == catapult ]]; then
        args+=(--catapult_planes "$H" --catapult_bucket_capacity "$B" --catapult_seed "$SEED")
        if [[ "$ORDERED" == 1 ]]; then args+=(--catapult_ordered); fi
    fi

    "$SEARCH_BIN" "${args[@]}" 2>&1 | tee "$OUT_DIR/${mode}.log"
done

echo "Results: $OUT_DIR"
echo "Use T=1 ORDERED=1 for strict chronological Catapult replay."
echo "Compare recall at the same target before interpreting QPS."
