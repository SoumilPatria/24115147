# `arenix_24115147` — Design Document

**Student:** Soumil Patria (`24115147`)  
**Allocator Name / API:** `arenix_24115147` (`RA_API_VERSION`, unmodified `arenix/include/region_alloc.h`)  
**Claimed Capabilities:** `RA_CAP_PREFAULT | RA_CAP_HUGEPAGES` (`caps = 0x30`)  
**Implementation:** `src/region_alloc.c` (567 lines, strict C11, zero `malloc`/`free` calls)

---

## 1. Goals and Scope

`arenix_24115147` is a single-threaded, arena-style region allocator built directly on POSIX `mmap`/`munmap` for deterministic, low-latency, phase-scoped allocation. Its core targets are:

1. **Sub-nanosecond inlined fast path:** keep every field read or written by a hit in `ra_alloc()` inside a single 64-byte cache line with no branch on `max_capacity`.
2. **Zero steady-state allocator traffic:** zero `malloc`-family calls, zero memory syscalls, and zero minor page faults after `ra_warmup()` on pre-sized or reused arenas.
3. **Explicit memory footprint control:** `O(1)` mark/rewind/reset backed by a pooled spare-chunk list, exact `max_capacity` enforcement, and `1.003x` peak reservation overhead on multi-wave bursty growth.
4. **Opt-in virtual-memory optimizations:** idempotent `RA_CFG_PREFAULT` (with best-effort `RA_CFG_MLOCK`) and `RA_CFG_HUGEPAGES` with deterministic fallback from explicit 2 MiB hugetlb pages to 2 MiB-aligned THP and finally 4 KiB pages.

**Explicit non-goals (unclaimed capabilities):** `RA_CAP_FREE` (`ra_free` is a no-op), `RA_CAP_THREADS`, and `RA_CAP_EPOCHS` (`ra_epoch_advance` is a no-op). Keeping per-object freelists and synchronization out of `ra_region` prevents hot-path pointer chasing, freelist metadata overhead, and atomic RMW costs.

---

## 2. Memory Layout and Invariants

### 2.1 `struct ra_region` Cache-Line Partitioning

`struct ra_region` lives in its own page-rounded `mmap` allocation. All fast-path fields are packed into the first 32 bytes (cache line 0, `0x00..0x1F`), while cold metadata sits after byte `0x20`:

| Offset | Field | Role | Access |
| :--- | :--- | :--- | :--- |
| `0x00` | `unsigned char* cur_ptr` | Next free byte in active chunk | Hot |
| `0x08` | `unsigned char* cur_end` | `min(chunk end, max_cap limit)` | Hot |
| `0x10` | `uint64_t bytes_requested` | Exact sum of live requested sizes | Hot |
| `0x18` | `uint64_t cur_base` | `bytes_used` at active chunk start | Hot (`mark`/slow) |
| `0x20+` | `head`, `cur`, `spares`, `region_mmap_len`, `page_size`, `init_cap`, `next_chunk_cap`, `max_cap`, `bytes_reserved`, `peak_bytes_used`, `slow_path_count`, `chunk_count`, `cfg_flags`, `region_mlocked` | Chunk lists, growth policy, stats, flags | Cold |

`_Static_assert` checks enforce `sizeof(ra_chunk_t) <= 4096`, `sizeof(struct ra_region) <= 4096`, `sizeof(ra_marker_payload_t) <= sizeof(ra_marker_t)`, and `offsetof(struct ra_region, cur_base) + sizeof(uint64_t) <= 64`. `peak_bytes_used` is updated lazily in `ra_alloc_slow()`, `ra_rewind()`, and `ra_reset()`, and reconciled via `max(used, r->peak_bytes_used)` in `ra_get_stats()`.

### 2.2 Chunk Mapping Strategies

- **Standard 4 KiB path (`header_mmap_len == 0`):** single contiguous `mmap(page_size + aligned_cap)`. Header occupies `[raw, raw + page_size)`, `data` starts at `raw + page_size`, `touch_step = page_size`.
- **Hugepage path (`RA_CFG_HUGEPAGES`, `aligned_cap >= 2 MiB`, `page_size <= 2 MiB`):** splits the header into its own `page_size` mapping so `data` starts on an exact 2 MiB boundary. Fallback chain:
  1. **`MAP_HUGETLB | MAP_HUGE_2MB`** (when defined): `touch_step = 2 MiB`.
  2. **2 MiB-aligned THP (`ra_mmap_thp_aligned`):** tries `mmap(hp_cap)`; if misaligned, unmaps, over-maps `hp_cap + 2 MiB`, trims leading/trailing spans via `munmap()`, applies `madvise(data, hp_cap, MADV_HUGEPAGE)`, keeps `touch_step = page_size`.
  3. **4 KiB fallback:** unmaps header page and uses the single-`mmap` 4 KiB path.

When `max_capacity == 0`, `c->cap` expands to `hp_cap`; otherwise it stays clamped to `aligned_cap` so 2 MiB rounding never exceeds the caller's budget.

---

## 3. Core Algorithms and Safety

### 3.1 UB-Safe Bump Fast Path (`ra_alloc`)

`ra_alloc()` normalizes `align == 0` to `1`, rejects non-power-of-two alignments or `align > RA_MAX_ALIGN`, and returns a valid `_Alignas(RA_MAX_ALIGN)` sentinel (`ra_zero_sentinel`) for `size == 0`. Common path:

```c
size_t mask = align - 1u;
size_t pad  = ((size_t)0 - (size_t)(uintptr_t)cur) & mask;
size_t rem  = (size_t)(end - cur);
if (__builtin_expect(pad <= rem && size <= rem - pad, 1)) {
    unsigned char* p = cur + pad;
    r->cur_ptr = p + size;
    r->bytes_requested += (uint64_t)size;
    return p;
}
return ra_alloc_slow(r, size, align);
```

Unsigned-negation `pad` plus `pad <= rem && size <= rem - pad` prevents integer wraparound and UB pointer arithmetic past `cur_end`. Whenever `cur`, `cur_base`, or `max_cap` changes, `ra_sync_cur_end()` clamps `cur_end = c->data + min(c->cap, limit - cur_base)`, enforcing `max_capacity` with **zero extra fast-path branches**.

### 3.2 Growth, Spare Pool, Mark/Rewind, and Reset

- **`ra_alloc_slow()` (`__attribute__((noinline))`):** adds the retired chunk's tail slack into `new_base = old_used + tail`, checks `UINT64_MAX` and `max_cap`, and calls `ra_spares_pop_fit(r, size)` (best-fit scan, early exit on exact match). On a miss, maps `max(min(next_chunk_cap, avail), size)` (default `64 KiB` when `capacity == 0`), doubling `next_chunk_cap` up to `4 MiB`.
- **`ra_mark()` / `ra_rewind()` / `ra_reset()`:** `ra_rewind()` updates `peak_bytes_used`, pushes `target->next` onto `r->spares` (`used = 0`, no unmap), restores `cur`, `cur_ptr`, `cur_base`, `bytes_requested`, and resyncs `cur_end`. `ra_reset()` pools `head->next`, zeroes `head->used`, restores `next_chunk_cap = init_cap`, and resyncs `cur_end`.
- **`ra_destroy()`:** unmaps `head`, `spares` (handling split `header_mmap_len` separately), and `struct ra_region`.

### 3.3 Idempotent Warm-Up (`RA_CFG_PREFAULT` and `RA_CFG_MLOCK`)

`ra_warmup()` syncs `r->cur->used = (size_t)(r->cur_ptr - r->cur->data)` before walking `head`, `spares`, and `r`. `ra_prefault_chunk()` returns immediately if `c->prefaulted` is set; otherwise it writes `0` starting at `off = c->used` (preserving live bytes in partial pages) stepping by `c->touch_step` until `c->cap`. `RA_CFG_MLOCK` is best-effort per mapping so unprivileged `RLIMIT_MEMLOCK` limits never break allocation.

---

## 4. Verification Summary

- **Conformance (`~/arenix-drive/conformance`):** **23/23** tests pass on GCC 15.2.0 and Clang (Release and ASan/UBSan). `arenix/include/region_alloc.h` is byte-for-byte identical to the starter header.
- **Feature unit tests (`tests/test_features.c`, CTest `-DRA_BUILD_TESTS=ON` with `-UNDEBUG`):** pass on GCC Release (`0.04 s`) and ASan/UBSan with `-Wall -Wextra -Werror -Wpedantic`. Verify `caps=0x30`, partial-page preservation/idempotence, **`minflt=0`** post-warmup, 2 MiB alignment and `smaps` (`size=8192 kB`, `AnonHugePages=8192 kB`, `hg=1`, `ht=0`), sub-2 MiB/`max_capacity` rounding, rewind/spares/`mlock`, and **0 kB `VmSize` drift** over 200 loops (`2788 kB -> 2788 kB`).
- **Zero-traffic hooks (`RB_HOOKS=1`):** steady-state `b1`–`b4` (prefault/THP) and `b6` report **`0.0` malloc calls**, **`0.0` memory syscalls**, and **`0.0` page faults** per rep.

---

## 5. Benchmark Methodology and L2 Cache-Coloring Discovery

**Platform:** Linux x86-64 (WSL2), 13th Gen Intel Core i7-1360P (16 vCPUs, 18 MiB L3, 10 MiB L2 across 8 virtualized instances), Clang + LLD ThinLTO (`-O3 -march=native -flto=thin`), `ra_bench` TSC `2.611 GHz` (`0.38 ns/tick`, overhead `10.7 ns`; `12.3 ns` in mimalloc run). All runs pin to `--cpu 0` (`reps=10, warmup=1`; B6 sweep `reps=5`). Baselines: `std::pmr::monotonic_buffer_resource`, `glibc` `malloc`, `libjemalloc.so.2`, and `libmimalloc.so.3` (`LD_PRELOAD` only on the built binary). Phase 1 (`43637cc`) serves as the internal baseline (no separate reference allocator in `~/arenix-drive`).

### Pitfall Caught in B6: L2 Set-Conflict Coloring on 2 MiB Huge Pages

An initial B6 chase used `page_idx * 4096 + (page_idx & 63) * 64`. On 4 KiB pages, random OS physical frames scattered `PA[16:12]`. On physically contiguous 2 MiB huge pages (`PA[20:0] == VA[20:0]`), `page_idx[4:0]` appeared in **both** bits `10:6` and `16:12`, collapsing L2 sets (`31.38 ns/hop` THP vs. `25.12 ns/hop` 4 KiB). Switching to `((page_idx >> 5) & 63) * 64` removed the aliasing (`tlb_probe`, 2M hops, `--cpu 0`):

| Size | Pattern | 4 KiB (`ns/hop`) | 2 MiB THP (`ns/hop`) | Ratio (`4K/THP`) |
| :--- | :--- | ---: | ---: | ---: |
| 4 MiB | correlated | 4.56 | 7.08 | 0.64x |
| 4 MiB | **balanced** | 4.47 | 4.50 | 0.99x |
| 16 MiB | correlated | 13.58 | 18.40 | 0.74x |
| 16 MiB | **balanced** | 12.73 | **9.69** | **1.31x** |
| 64 MiB | **balanced** | 22.50 | **17.29** | **1.30x** |
| 128 MiB | **balanced** | 29.72 | **21.36** | **1.39x** |

---

## 6. Performance Results (B1–B7)

### 6.1 Cross-Allocator Comparison (`cpu=0`, median `ns/op`)

| Case | `arenix` (No-LTO) | `arenix` (ThinLTO) | `std::pmr` (LTO) | `jemalloc` | `mimalloc` | `glibc` (LTO) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| **B1** 64 B bump (`500k`) | 1.553 | **0.890** | 1.411 | 10.981 | 13.512 | 37.219 |
| **B2** mixed align (`200k`) | 1.649 | **1.430** | 1.435 | 24.229 | 25.805 | 93.678 |
| **B3** frame rewind (`64k`) | 1.310 | **1.037** | 1.699 | 2.970 | 3.042 | 15.369 |
| **B4** 8 MiB (prefault/cold) | **6.830** / 648.7 | **6.973** / 709.5 | — | 78.854 | 29.577 | 44.620 |
| **B5** `p50/p99/p99.9` | 3.8/5.4/7.7 | **3.8/5.4/5.4** | 3.8/6.1/9.2 | 6.9/142.5/182.3 | 5.4/41.7/229.8 | 9.2/16.9/74.3 |
| **B6** 64 MiB (4K/THP) | 21.66 / **16.97** | 20.88 / **17.61** | — | 21.51 | 20.05 | 20.59 |
| **B7** growth 200w (4K/THP) | 1.446 / 1.545 | **1.077** / 1.292 | — | 54.623 | 23.570 | 29.031 |

![B1-B4 and B7 Throughput Comparison](bench/plots/fig1_throughput.png)

- **ThinLTO impact:** under No-LTO, `std::pmr` (`1.258 ns`) beats `arenix` (`1.553 ns`) on B1 purely from library call overhead. ThinLTO inlines `ra_alloc` to **`0.890 ns/op`** (**1.59x** vs. `pmr`, **12.3x** vs. `jemalloc`, **15.2x** vs. `mimalloc`, **41.8x** vs. `glibc`).
- **Tail latency (B5):** `arenix` ThinLTO holds `p99.9 = 5.4 ns` (**33.8x** vs. `jemalloc`, **42.6x** vs. `mimalloc`, **13.8x** vs. `glibc`). `b5_lat_ra_cold` omits a write inside `RB_TIME`, so true demand-fault cost is measured by **B4** (`6.83–6.97 ns` prefaulted at `0.0` faults vs. `648.7–709.5 ns` cold at `2048.0` faults — **`95x–102x`**).

![B5 Tail Latency](bench/plots/fig2_latency_b5.png)

### 6.2 B6 TLB Sweep and B7 Overhead

In the 5-rep ThinLTO sweep, `arenix` THP received **100% `AnonHugePages`** (`hg`) at every size, while `glibc`, `jemalloc` (`145408 kB`), and `mimalloc` (`1048576 kB` reservation) got `0 kB` under WSL2 `[madvise]`:
- **4 MiB:** 4.556 vs. 4.584 ns (**0.99x**, fits STLB/L3)
- **16 MiB:** 11.240 vs. **9.522 ns** (**1.18x**)
- **64 MiB:** 22.255 vs. **17.503 ns** (**1.27x**)
- **128 MiB:** 27.909 vs. **21.000 ns** (**1.33x**)

![B6 TLB Sweep](bench/plots/fig3_tlb_sweep.png)

On **B7** (200 waves from `64 KiB`, `110,800` ops/rep), peak usage is `12,582,912 B` and reserved is `12,623,872 B` (**`1.003x`** — 1 region page + 9 chunk header pages). All 1,600 slow paths reuse pooled spares after wave 0 (`8.0` syscalls/rep 4K; `17.0` THP from wave-0 `MAP_HUGETLB` probing, over-map/trim, and `madvise`).

![B4 First-Touch and B7 Syscalls](bench/plots/fig5_touch_and_syscalls.png)

---

## 7. Incremental Ablation (Phase 1 -> Phase 2c)

`bench/run_ablation.sh` checks out each commit in a temp `git worktree` and runs `bench_b1_b7.cpp` (median `ns/op`, No-LTO / ThinLTO):

| Case | Phase 1 (`43637cc`) | Phase 2a (`0f31731`) | Phase 2b (`b80b46c`) | Phase 2c (`cb5043a`) |
| :--- | ---: | ---: | ---: | ---: |
| `b1_bump_ra` | 1.70 / 1.13 | 1.72 / 1.12 | **1.56 / 0.88** | 1.56 / 0.90 |
| `b2_mixed_ra` | 1.81 / 1.52 | 1.90 / 1.56 | 1.64 / 1.43 | **1.65 / 1.35** |
| `b3_frame_ra` | 1.94 / 1.81 | 2.10 / 1.87 | **1.36 / 0.95** | 1.39 / 1.40* |
| `b4_touch_prefault_ra` | 670.2 / 659.1 (`2048f`) | **9.69 / 11.85 (`0f`)** | 11.69 / 6.67 (`0f`) | 11.57 / 12.12 (`0f`) |
| `b6_tlb_4k_ra` | 21.77 / 23.42 | 23.37 / 21.35 | 22.55 / 23.75 | 22.12 / 23.67 |
| `b6_tlb_thp_ra` | 20.31 / 23.35 | 22.71 / 21.71 | 21.35 / 23.24 | **17.40 / 17.68** |
| `b7_growth_ra` | 1.97 / 1.43 | 2.04 / 1.34 | 1.41 / 1.26 | 1.48 / **1.09** |

![Phase 1 to Phase 2c Ablation](bench/plots/fig4_ablation.png)

- **Phase 2a (prefault):** eliminates 2,048 minor faults (`69.2x` No-LTO / `55.6x` ThinLTO).
- **Phase 2b (1-CL fast path):** speeds up B1 by 9.4% No-LTO / 21.5% ThinLTO and drops B5 ThinLTO `p50/p99/p99.9` from `4.6/6.1/6.9` to `3.1/3.8/4.6 ns`.
- **Phase 2c (hugepages):** cuts 64 MiB B6 latency by **`1.23x` No-LTO / `1.31x` ThinLTO** (`1.34x` vs. 4 KiB) with flat `b1` throughput and `1.003x` B7 overhead. (*WSL2 jitter note: `b4_touch_prefault_ra` is bimodal between ~6.7–7.0 ns and ~11.6–12.1 ns, and `b3_frame_ra` ThinLTO ranged `0.906–2.181 ns` here vs. `1.037 ns` in the main B1–B7 run.)

---

## 8. Limitations and Future Work

1. **PMU counters unavailable under WSL2:** `cycles`, `instructions`, `L1D`, `LLC`, and `dTLB` miss rates report `n/a`. Running `bench/run_all_b1_b7.sh` + `bench/plot_results.py` on bare-metal Linux automatically generates `fig6_pmu_counters`.
2. **Hypervisor & P/E-core variance:** hybrid scheduling and nested paging add modest run-to-run variance even with `--cpu 0`. `b5_lat_ra_cold` should also gain a page-touching variant to capture demand-fault tail histograms in `RB_TIME`.
3. **Hugepage probe caching:** with `vm.nr_hugepages=0`, each `>= 2 MiB` growth chunk probes `MAP_HUGETLB` before THP fallback (`17.0` wave-0 syscalls on B7 THP). Caching a failed probe would cut fallback syscalls.
4. **Optional `RA_CAP_FREE`:** deferred to preserve the single-cache-line bump path and avoid rewind-invalidation complexity across `T15`/`T16`.
