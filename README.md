# arenix_24115147 — Cache-Aware Region Allocator

Single-threaded, `mmap`-backed arena allocator implementing `region_alloc.h` (`RA_API_VERSION`) in strict C11 (`src/region_alloc.c`, zero `malloc`/`free` calls).

## Claimed Capabilities (`caps = 0x30`)

- **`RA_CAP_PREFAULT`**: idempotent `ra_warmup()` pre-faults free bytes from `cur->used` (preserving partial pages) with best-effort `RA_CFG_MLOCK`.
- **`RA_CAP_HUGEPAGES`**: split metadata header + fallback (`MAP_HUGETLB | MAP_HUGE_2MB` -> 2 MiB-aligned `MADV_HUGEPAGE` THP -> 4 KiB pages) for chunks `>= 2 MiB`.
- Unclaimed (no-ops): `RA_CAP_FREE`, `RA_CAP_THREADS`, `RA_CAP_EPOCHS`.

## Key Highlights (WSL2 x86-64, i7-1360P, `--cpu 0`, ThinLTO)

- **B1 64 B bump:** **`0.890 ns/op`** (1.59x vs. `std::pmr`, 12.3x vs. `jemalloc`, 15.2x vs. `mimalloc`, 41.8x vs. `glibc`).
- **B4 8 MiB touch:** **`6.973 ns/page`** prefaulted (`0.0` faults) vs. `709.5 ns/page` cold (`2048.0` faults).
- **B5 latency:** **`p50 3.8 / p99 5.4 / p99.9 5.4 ns`** (vs. `mimalloc` `p99.9 = 229.8 ns`, `jemalloc` `182.3 ns`).
- **B6 TLB chase (balanced L2 coloring):** **`1.27x–1.33x`** THP win over 4 KiB at 64–128 MiB (`100% AnonHugePages`).
- **B7 growth (200 waves):** **`1.003x`** peak overhead (`12,623,872 / 12,582,912 B`).

See [`DESIGN.md`](DESIGN.md) for architecture, L2 coloring analysis, ablation, and figures (`bench/plots/`).

## Build, Test, and Benchmark

```bash
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release \
  -DRA_INCLUDE_DIR="$PWD/arenix/include" -DRA_BUILD_TESTS=ON
cmake --build build-rel
ctest --test-dir build-rel --output-on-failure

# Conformance suite (course kit at ~/arenix-drive)
bash ~/arenix-drive/ci/run_conformance.sh "$PWD"

# Benchmarks, ablation, and plots
bash bench/run_all_b1_b7.sh
bash bench/run_ablation.sh
python3 bench/plot_results.py
```

## Layout

`src/region_alloc.c` (implementation) · `arenix/include/region_alloc.h` (unmodified API) · `tests/test_features.c` (capability tests) · `bench/` (B1–B7 suite, ablation, plotter, CSVs, PNG/SVG plots) · `DESIGN.md` · `ai_logs/` · `.github/workflows/conformance.yml`.
