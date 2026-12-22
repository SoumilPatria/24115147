#include "ra_bench.h"

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <utility>
#include <vector>

static uint64_t rng_next(uint64_t& s) {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

static void print_smaps_brief(uintptr_t target, const char* tag) {
    FILE* f = std::fopen("/proc/self/smaps", "r");
    if (!f) return;
    char line[512];
    bool hit = false;
    unsigned long size_kb = 0, anon_hp_kb = 0;
    char flags[128] = "n/a";
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long s = 0, e = 0;
        char perms[8];
        if (std::sscanf(line, "%lx-%lx %7s %*x %*x:%*x", &s, &e, perms) == 3) {
            hit = (target >= s && target < e);
        } else if (hit) {
            unsigned long v = 0;
            if (std::sscanf(line, "Size: %lu kB", &v) == 1) size_kb = v;
            else if (std::sscanf(line, "AnonHugePages: %lu kB", &v) == 1) anon_hp_kb = v;
            else if (std::strncmp(line, "VmFlags:", 8) == 0) {
                std::strncpy(flags, line + 9, sizeof(flags) - 1);
                flags[sizeof(flags) - 1] = '\0';
                char* nl = std::strchr(flags, '\n');
                if (nl) *nl = '\0';
            }
        }
    }
    std::fclose(f);
    std::printf("  [smaps %s] Size=%lu kB AnonHugePages=%lu kB VmFlags=%s\n",
                tag, size_kb, anon_hp_kb, flags);
}

static void* alloc_aligned_checked(size_t size, size_t align) {
    void* p = nullptr;
    if (align < sizeof(void*)) align = sizeof(void*);
    if (posix_memalign(&p, align, size) != 0 || !p) std::abort();
    return p;
}

/* B1: Fixed-size 64 B bump + reset/release */
RB_CASE(b1_bump_ra) {
    uint64_t n = rb_param(ctx, "n", 500000);
    ra_config_t cfg{};
    cfg.capacity = n * 64u + 4096u;
    cfg.flags = RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    ra_warmup(r);

    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) RB_KEEP(ra_alloc(r, 64u, 8u));
    ra_reset(r);
    rb_end(ctx, n);
    ra_destroy(r);
}

RB_CASE(b1_bump_malloc) {
    uint64_t n = rb_param(ctx, "n", 500000);
    std::vector<void*> ptrs(n, nullptr);
    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) {
        ptrs[i] = std::malloc(64u);
        RB_KEEP(ptrs[i]);
    }
    for (uint64_t i = 0; i < n; ++i) std::free(ptrs[i]);
    rb_end(ctx, n);
}

RB_CASE(b1_bump_pmr) {
    uint64_t n = rb_param(ctx, "n", 500000);
    std::vector<unsigned char> buf(n * 64u + 4096u, 0);
    std::pmr::monotonic_buffer_resource mbr(buf.data(), buf.size(),
                                            std::pmr::null_memory_resource());
    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) RB_KEEP(mbr.allocate(64u, 8u));
    mbr.release();
    rb_end(ctx, n);
}

/* B2: Mixed sizes (16..1024 B) and alignments (8..256 B) */
struct MixReq { size_t size; size_t align; };
static std::vector<MixReq> make_mix_table(size_t count) {
    static const size_t kSizes[]  = {16, 24, 32, 48, 64, 96, 128, 256, 512, 1024};
    static const size_t kAligns[] = {8, 8, 16, 16, 64, 64, 128, 256};
    std::vector<MixReq> t(count);
    uint64_t rng = 0x24115147c0ffeeULL;
    for (size_t i = 0; i < count; ++i) {
        t[i].size = kSizes[rng_next(rng) % 10u];
        t[i].align = kAligns[rng_next(rng) % 8u];
    }
    return t;
}

static size_t mix_bound(const std::vector<MixReq>& t, uint64_t n) {
    size_t sum = 65536u;
    for (uint64_t i = 0; i < n; ++i) {
        const auto& r = t[i & (t.size() - 1u)];
        sum += r.size + r.align;
    }
    return sum;
}

RB_CASE(b2_mixed_ra) {
    uint64_t n = rb_param(ctx, "n", 200000);
    auto tbl = make_mix_table(4096u);
    ra_config_t cfg{};
    cfg.capacity = mix_bound(tbl, n);
    cfg.flags = RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    ra_warmup(r);

    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) {
        const auto& q = tbl[i & 4095u];
        RB_KEEP(ra_alloc(r, q.size, q.align));
    }
    ra_reset(r);
    rb_end(ctx, n);
    ra_destroy(r);
}

RB_CASE(b2_mixed_malloc) {
    uint64_t n = rb_param(ctx, "n", 200000);
    auto tbl = make_mix_table(4096u);
    std::vector<void*> ptrs(n, nullptr);
    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) {
        const auto& q = tbl[i & 4095u];
        ptrs[i] = alloc_aligned_checked(q.size, q.align);
        RB_KEEP(ptrs[i]);
    }
    for (uint64_t i = 0; i < n; ++i) std::free(ptrs[i]);
    rb_end(ctx, n);
}

RB_CASE(b2_mixed_pmr) {
    uint64_t n = rb_param(ctx, "n", 200000);
    auto tbl = make_mix_table(4096u);
    std::vector<unsigned char> buf(mix_bound(tbl, n), 0);
    std::pmr::monotonic_buffer_resource mbr(buf.data(), buf.size(),
                                            std::pmr::null_memory_resource());
    rb_begin(ctx);
    for (uint64_t i = 0; i < n; ++i) {
        const auto& q = tbl[i & 4095u];
        RB_KEEP(mbr.allocate(q.size, q.align));
    }
    mbr.release();
    rb_end(ctx, n);
}

/* B3: Scoped frame mark/rewind (1000 frames x 64 allocs of 128 B) */
RB_CASE(b3_frame_ra) {
    uint64_t frames = rb_param(ctx, "frames", 1000);
    const uint64_t k = 64u;
    ra_config_t cfg{};
    cfg.capacity = k * 256u + 4096u;
    cfg.flags = RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    ra_warmup(r);

    rb_begin(ctx);
    for (uint64_t f = 0; f < frames; ++f) {
        ra_marker_t m = ra_mark(r);
        for (uint64_t i = 0; i < k; ++i) {
            auto* p = static_cast<unsigned char*>(ra_alloc(r, 128u, 16u));
            p[0] = static_cast<unsigned char>(i);
            RB_KEEP(p);
        }
        ra_rewind(r, m);
    }
    rb_end(ctx, frames * k);
    ra_destroy(r);
}

RB_CASE(b3_frame_malloc) {
    uint64_t frames = rb_param(ctx, "frames", 1000);
    const uint64_t k = 64u;
    void* ptrs[k];
    rb_begin(ctx);
    for (uint64_t f = 0; f < frames; ++f) {
        for (uint64_t i = 0; i < k; ++i) {
            auto* p = static_cast<unsigned char*>(std::malloc(128u));
            p[0] = static_cast<unsigned char>(i);
            ptrs[i] = p;
            RB_KEEP(p);
        }
        for (uint64_t i = k; i > 0; --i) std::free(ptrs[i - 1u]);
    }
    rb_end(ctx, frames * k);
}

RB_CASE(b3_frame_pmr) {
    uint64_t frames = rb_param(ctx, "frames", 1000);
    const uint64_t k = 64u;
    std::vector<unsigned char> buf(k * 256u + 4096u, 0);
    rb_begin(ctx);
    for (uint64_t f = 0; f < frames; ++f) {
        std::pmr::monotonic_buffer_resource mbr(buf.data(), buf.size(),
                                                std::pmr::null_memory_resource());
        for (uint64_t i = 0; i < k; ++i) {
            auto* p = static_cast<unsigned char*>(mbr.allocate(128u, 16u));
            p[0] = static_cast<unsigned char>(i);
            RB_KEEP(p);
        }
    }
    rb_end(ctx, frames * k);
}

/* B4: First-touch page cost (cold vs prefault vs THP+prefault vs malloc) */
static void run_b4_ra(rb_ctx_t* ctx, uint32_t flags, bool warmup) {
    uint64_t mb = rb_param(ctx, "mb", 8);
    uint64_t pages = (mb << 20) / 4096u;
    ra_config_t cfg{};
    cfg.capacity = mb << 20;
    cfg.flags = flags;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    if (warmup) ra_warmup(r);

    rb_begin(ctx);
    for (uint64_t i = 0; i < pages; ++i) {
        auto* p = static_cast<unsigned char*>(ra_alloc(r, 4096u, 4096u));
        p[0] = static_cast<unsigned char>(i);
        RB_KEEP(p);
    }
    rb_end(ctx, pages);
    ra_destroy(r);
}

RB_CASE(b4_touch_cold_ra)     { run_b4_ra(ctx, 0u, false); }
RB_CASE(b4_touch_prefault_ra) { run_b4_ra(ctx, RA_CFG_PREFAULT, true); }
RB_CASE(b4_touch_huge_ra)     { run_b4_ra(ctx, RA_CFG_HUGEPAGES | RA_CFG_PREFAULT, true); }

RB_CASE(b4_touch_malloc) {
    uint64_t mb = rb_param(ctx, "mb", 8);
    uint64_t pages = (mb << 20) / 4096u;
    std::vector<void*> ptrs(pages, nullptr);
    rb_begin(ctx);
    for (uint64_t i = 0; i < pages; ++i) {
        auto* p = static_cast<unsigned char*>(alloc_aligned_checked(4096u, 4096u));
        p[0] = static_cast<unsigned char>(i);
        ptrs[i] = p;
        RB_KEEP(p);
    }
    rb_end(ctx, pages);
    for (uint64_t i = 0; i < pages; ++i) std::free(ptrs[i]);
}

/* B5: Per-op latency histogram via RB_TIME (p50/p90/p99/p99.9/max) */
static void run_b5_ra(rb_ctx_t* ctx, uint32_t flags, bool warmup) {
    uint64_t n = rb_param(ctx, "n", 32768);
    ra_config_t cfg{};
    cfg.capacity = n * 64u + 4096u;
    cfg.flags = flags;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    if (warmup) ra_warmup(r);

    for (uint64_t i = 0; i < n; ++i) {
        RB_TIME(ctx, { void* p = ra_alloc(r, 64u, 8u); RB_KEEP(p); });
    }
    ra_destroy(r);
}

RB_CASE(b5_lat_ra)      { run_b5_ra(ctx, RA_CFG_PREFAULT, true); }
RB_CASE(b5_lat_ra_cold) { run_b5_ra(ctx, 0u, false); }

RB_CASE(b5_lat_malloc) {
    uint64_t n = rb_param(ctx, "n", 32768);
    std::vector<void*> ptrs(n, nullptr);
    for (uint64_t i = 0; i < n; ++i) {
        RB_TIME(ctx, { ptrs[i] = std::malloc(64u); RB_KEEP(ptrs[i]); });
    }
    for (uint64_t i = 0; i < n; ++i) std::free(ptrs[i]);
}

RB_CASE(b5_lat_pmr) {
    uint64_t n = rb_param(ctx, "n", 32768);
    std::vector<unsigned char> buf(n * 64u + 4096u, 0);
    std::pmr::monotonic_buffer_resource mbr(buf.data(), buf.size(),
                                            std::pmr::null_memory_resource());
    for (uint64_t i = 0; i < n; ++i) {
        RB_TIME(ctx, { void* p = mbr.allocate(64u, 8u); RB_KEEP(p); });
    }
}

/* B6: Random-stride TLB pointer chase (4 KiB vs 2 MiB THP vs malloc) */
static void run_tlb_chase(rb_ctx_t* ctx, unsigned char* base, size_t bytes, uint64_t hops) {
    size_t n_pages = bytes / 4096u;
    if (n_pages < 2u) n_pages = 2u;
    std::vector<size_t> order(n_pages);
    for (size_t i = 0; i < n_pages; ++i) order[i] = i;
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    for (size_t i = n_pages - 1u; i > 0u; --i) {
        size_t j = static_cast<size_t>(rng_next(rng) % i);
        std::swap(order[i], order[j]);
    }
    auto node_at = [base](size_t page_idx) -> void** {
        return reinterpret_cast<void**>(base + page_idx * 4096u + (((page_idx >> 5) & 63u) * 64u));
    };
    for (size_t i = 0; i < n_pages; ++i) {
        *node_at(order[i]) = node_at(order[(i + 1u) % n_pages]);
    }
    void** cur = node_at(order[0]);
    for (uint64_t i = 0; i < 100000u; ++i) cur = static_cast<void**>(*cur);
    rb_begin(ctx);
    for (uint64_t i = 0; i < hops; ++i) cur = static_cast<void**>(*cur);
    RB_KEEP(cur);
    rb_end(ctx, hops);
}

static void run_b6_ra(rb_ctx_t* ctx, uint32_t flags, const char* tag) {
    size_t mb = static_cast<size_t>(rb_param(ctx, "mb", 64));
    uint64_t hops = rb_param(ctx, "hops", 2000000);
    size_t bytes = mb << 20;
    ra_config_t cfg{};
    cfg.capacity = bytes;
    cfg.flags = flags;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();
    ra_warmup(r);
    auto* base = static_cast<unsigned char*>(ra_alloc(r, bytes, 4096u));
    if (!base) std::abort();
    if (rb_is_warmup(ctx) && rb_rep(ctx) == 0u) {
        print_smaps_brief(reinterpret_cast<uintptr_t>(base), tag);
    }
    run_tlb_chase(ctx, base, bytes, hops);
    ra_destroy(r);
}

RB_CASE(b6_tlb_4k_ra)  { run_b6_ra(ctx, RA_CFG_PREFAULT, "4k"); }
RB_CASE(b6_tlb_thp_ra) { run_b6_ra(ctx, RA_CFG_HUGEPAGES | RA_CFG_PREFAULT, "thp"); }

RB_CASE(b6_tlb_malloc) {
    size_t mb = static_cast<size_t>(rb_param(ctx, "mb", 64));
    uint64_t hops = rb_param(ctx, "hops", 2000000);
    size_t bytes = mb << 20;
    auto* base = static_cast<unsigned char*>(alloc_aligned_checked(bytes, 4096u));
    std::memset(base, 0, bytes);
    if (rb_is_warmup(ctx) && rb_rep(ctx) == 0u) {
        print_smaps_brief(reinterpret_cast<uintptr_t>(base), "malloc");
    }
    run_tlb_chase(ctx, base, bytes, hops);
    std::free(base);
}

/* B7: Bursty growth from 64 KiB + spare chunk reuse + memory overhead */
static void run_b7_ra(rb_ctx_t* ctx, uint32_t flags, const char* tag) {
    uint64_t waves = rb_param(ctx, "waves", 200);
    const uint64_t ops_per_wave = 512u + 32u + 8u + 2u;
    ra_config_t cfg{};
    cfg.capacity = 65536u;
    cfg.flags = flags;
    ra_region_t* r = ra_create(&cfg);
    if (!r) std::abort();

    rb_begin(ctx);
    for (uint64_t w = 0; w < waves; ++w) {
        for (int i = 0; i < 512; ++i) RB_KEEP(ra_alloc(r, 1024u, 16u));
        for (int i = 0; i < 32;  ++i) RB_KEEP(ra_alloc(r, 65536u, 64u));
        for (int i = 0; i < 8;   ++i) RB_KEEP(ra_alloc(r, 524288u, 64u));
        for (int i = 0; i < 2;   ++i) RB_KEEP(ra_alloc(r, 2097152u, 4096u));
        ra_reset(r);
    }
    rb_end(ctx, waves * ops_per_wave);

    if (rb_is_warmup(ctx) && rb_rep(ctx) == 0u) {
        ra_stats_t st;
        ra_get_stats(r, &st);
        double oh = st.peak_bytes_used ? (double)st.bytes_reserved / (double)st.peak_bytes_used : 0.0;
        std::printf("  [overhead %s] peak=%" PRIu64 " reserved=%" PRIu64
                    " ratio=%.3fx chunks=%" PRIu64 " slow=%" PRIu64 "\n",
                    tag, st.peak_bytes_used, st.bytes_reserved, oh,
                    st.chunk_count, st.slow_path_count);
    }
    ra_destroy(r);
}

RB_CASE(b7_growth_ra)      { run_b7_ra(ctx, RA_CFG_PREFAULT, "4k"); }
RB_CASE(b7_growth_huge_ra) { run_b7_ra(ctx, RA_CFG_HUGEPAGES | RA_CFG_PREFAULT, "thp"); }

RB_CASE(b7_growth_malloc) {
    uint64_t waves = rb_param(ctx, "waves", 200);
    const size_t ops_per_wave = 512u + 32u + 8u + 2u;
    std::vector<void*> ptrs(ops_per_wave, nullptr);
    rb_begin(ctx);
    for (uint64_t w = 0; w < waves; ++w) {
        size_t k = 0;
        for (int i = 0; i < 512; ++i) ptrs[k++] = alloc_aligned_checked(1024u, 16u);
        for (int i = 0; i < 32;  ++i) ptrs[k++] = alloc_aligned_checked(65536u, 64u);
        for (int i = 0; i < 8;   ++i) ptrs[k++] = alloc_aligned_checked(524288u, 64u);
        for (int i = 0; i < 2;   ++i) ptrs[k++] = alloc_aligned_checked(2097152u, 4096u);
        for (size_t i = 0; i < k; ++i) std::free(ptrs[i]);
    }
    rb_end(ctx, waves * ops_per_wave);
}
