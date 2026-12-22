#!/usr/bin/env bash
set -euo pipefail

REPO="$HOME/24115147"
RUNNER="$HOME/arenix-drive/bench/run_bench.sh"
OUT="$REPO/bench/results/ablation"
REPS="${REPS:-10}"
CPU="${CPU:-0}"
RA_CASES="b1_bump_ra,b2_mixed_ra,b3_frame_ra,b4_touch_cold_ra,b4_touch_prefault_ra,b4_touch_huge_ra,b5_lat_ra,b6_tlb_4k_ra,b6_tlb_thp_ra,b7_growth_ra,b7_growth_huge_ra"

PHASES=(
    "phase1:43637cc"
    "phase2a:0f31731"
    "phase2b:b80b46c"
    "phase2c:cb5043a"
)

TMPBASE="$(mktemp -d /tmp/ra_ablation.XXXXXX)"
cleanup() {
    for entry in "${PHASES[@]}"; do
        local tag="${entry%%:*}"
        if [[ -d "$TMPBASE/wt_$tag" ]]; then
            git -C "$REPO" worktree remove --force "$TMPBASE/wt_$tag" >/dev/null 2>&1 || true
        fi
    done
    git -C "$REPO" worktree prune >/dev/null 2>&1 || true
    rm -rf "$TMPBASE"
}
trap cleanup EXIT

# Copy bench_b1_b7.cpp and guard ra_create(&cfg) so older phases drop unsupported flags instead of aborting.
python3 - "$REPO/bench/bench_b1_b7.cpp" "$TMPBASE/bench_ablation.cpp" <<'PY'
import sys
src_path, dst_path = sys.argv[1], sys.argv[2]
s = open(src_path).read()
helper = """
#include <cstdlib>

static ra_region_t* ra_create_ablation(const ra_config_t* cfg) {
    ra_region_t* r = ra_create(cfg);
    if (r) return r;
    ra_config_t fb = *cfg;
    uint32_t caps = ra_capabilities();
    if ((caps & RA_CAP_PREFAULT) && (cfg->flags & RA_CFG_PREFAULT)) {
        fb.flags = RA_CFG_PREFAULT;
        r = ra_create(&fb);
        if (r) return r;
    }
    fb.flags = 0u;
    r = ra_create(&fb);
    if (!r) std::abort();
    return r;
}
"""
assert '#include "ra_bench.h"' in s
n = s.count("ra_create(&cfg)")
assert n >= 7, f"expected >= 7 ra_create(&cfg) calls, got {n}"
s = s.replace('#include "ra_bench.h"', '#include "ra_bench.h"\n' + helper, 1)
s = s.replace("ra_create(&cfg)", "ra_create_ablation(&cfg)")
open(dst_path, "w").write(s)
print(f"OK: prepared ablation bench ({n} guarded ra_create calls)")
PY

rm -rf "$OUT"
mkdir -p "$OUT"

for entry in "${PHASES[@]}"; do
    tag="${entry%%:*}"
    sha="${entry##*:}"
    wt="$TMPBASE/wt_$tag"
    echo "=== Ablation: $tag ($sha) ==="
    git -C "$REPO" worktree add --detach "$wt" "$sha" >/dev/null

    WORK_DIR="$TMPBASE/work_${tag}_nolto" CC=clang CXX=clang++ \
        bash "$RUNNER" "$wt" "$TMPBASE/bench_ablation.cpp" -- \
        --only "$RA_CASES" --reps "$REPS" --cpu "$CPU" --csv "$OUT/${tag}_nolto.csv"

    WORK_DIR="$TMPBASE/work_${tag}_lto" CC=clang CXX=clang++ RB_LTO=1 \
        bash "$RUNNER" "$wt" "$TMPBASE/bench_ablation.cpp" -- \
        --only "$RA_CASES" --reps "$REPS" --cpu "$CPU" --csv "$OUT/${tag}_lto.csv"

    git -C "$REPO" worktree remove --force "$wt" >/dev/null
done

echo "=== Done: ablation CSVs in $OUT ==="
ls -lh "$OUT"
