#!/usr/bin/env bash
set -euo pipefail

REPO="$HOME/24115147"
CASE="$REPO/bench/bench_b1_b7.cpp"
RUNNER="$HOME/arenix-drive/bench/run_bench.sh"
OUT="$REPO/bench/results/b1_b7"
REPS="${REPS:-10}"
CPU="${CPU:-0}"
LIBJE="/usr/lib/x86_64-linux-gnu/libjemalloc.so.2"
LIBMI="/usr/lib/x86_64-linux-gnu/libmimalloc.so.3"

MALLOC_CASES="b1_bump_malloc,b2_mixed_malloc,b3_frame_malloc,b4_touch_malloc,b5_lat_malloc,b6_tlb_malloc,b7_growth_malloc"
RA_STEADY="b1_bump_ra,b2_mixed_ra,b3_frame_ra,b4_touch_prefault_ra,b4_touch_huge_ra,b5_lat_ra,b6_tlb_4k_ra,b6_tlb_thp_ra,b7_growth_ra,b7_growth_huge_ra"

rm -rf "$OUT"
mkdir -p "$OUT"

echo "=== [1/5] No-LTO full suite (arenix + pmr + glibc) ==="
WORK_DIR=/tmp/ra_work_nolto CC=clang CXX=clang++ \
    bash "$RUNNER" "$REPO" "$CASE" -- --reps "$REPS" --cpu "$CPU" --csv "$OUT/nolto_glibc.csv"

BIN_NOLTO="/tmp/ra_work_nolto/24115147/bench"
if [[ -f "$LIBJE" ]]; then
    echo "=== [2/5] jemalloc LD_PRELOAD (malloc cases) ==="
    LD_PRELOAD="$LIBJE" "$BIN_NOLTO" --only "$MALLOC_CASES" \
        --reps "$REPS" --cpu "$CPU" --csv "$OUT/jemalloc.csv"
fi
if [[ -f "$LIBMI" ]]; then
    echo "=== [3/5] mimalloc LD_PRELOAD (malloc cases) ==="
    LD_PRELOAD="$LIBMI" "$BIN_NOLTO" --only "$MALLOC_CASES" \
        --reps "$REPS" --cpu "$CPU" --csv "$OUT/mimalloc.csv"
fi

echo "=== [4/5] ThinLTO full suite (arenix + pmr + glibc) ==="
WORK_DIR=/tmp/ra_work_lto CC=clang CXX=clang++ RB_LTO=1 \
    bash "$RUNNER" "$REPO" "$CASE" -- --reps "$REPS" --cpu "$CPU" --csv "$OUT/lto_glibc.csv"

echo "=== [5/5] B6 TLB working-set sweep (4, 16, 64, 128 MiB) ==="
BIN_LTO="/tmp/ra_work_lto/24115147/bench"
for mb in 4 16 64 128; do
    "$BIN_LTO" --only b6_tlb_4k_ra,b6_tlb_thp_ra,b6_tlb_malloc \
        --param "mb=$mb" --reps 5 --cpu "$CPU" --csv "$OUT/tlb_sweep_${mb}m.csv"
done

echo "=== Hook verification (steady-state RA cases: 0 malloc / 0 mem syscalls) ==="
WORK_DIR=/tmp/ra_work_hooks CC=clang CXX=clang++ RB_HOOKS=1 \
    bash "$RUNNER" "$REPO" "$CASE" -- --only "$RA_STEADY" \
    --reps 3 --cpu "$CPU" --csv "$OUT/hooks_check.csv"

echo "=== Done: CSVs written to $OUT ==="
ls -lh "$OUT"
