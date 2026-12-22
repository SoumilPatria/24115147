#include "ra_bench.h"

#include <stdint.h>
#include <stdlib.h>

RB_CASE(bump_64_reset) {
    ra_config_t cfg = {0};
    cfg.capacity = 16u << 20;
    cfg.flags    = RA_CFG_PREFAULT;

    ra_region_t* r = ra_create(&cfg);
    if (!r) abort();
    ra_warmup(r);

    const uint64_t total_ops = rb_param(ctx, "ops", 1000000u);
    const uint64_t reset_every = 65536u; /* 4 MiB < 16 MiB capacity */
    uintptr_t acc = 0;

    rb_begin(ctx);
    for (uint64_t i = 0; i < total_ops; ++i) {
        void* p = ra_alloc(r, 64u, 16u);
        acc ^= (uintptr_t)p;
        if ((i & (reset_every - 1u)) == (reset_every - 1u)) {
            ra_reset(r);
        }
    }
    rb_end(ctx, total_ops);
    RB_KEEP(acc);

    ra_destroy(r);
}

RB_CASE(bump_mixed_align) {
    static const size_t sizes[4]  = {13u, 32u, 48u, 128u};
    static const size_t aligns[4] = {1u, 8u, 16u, 64u};

    ra_config_t cfg = {0};
    cfg.capacity = 16u << 20;
    cfg.flags    = RA_CFG_PREFAULT;

    ra_region_t* r = ra_create(&cfg);
    if (!r) abort();
    ra_warmup(r);

    const uint64_t total_ops = rb_param(ctx, "ops", 1000000u);
    const uint64_t reset_every = 16384u; /* < 2 MiB max per cycle */
    uintptr_t acc = 0;

    rb_begin(ctx);
    for (uint64_t i = 0; i < total_ops; ++i) {
        size_t k = (size_t)(i & 3u);
        void* p = ra_alloc(r, sizes[k], aligns[k]);
        acc ^= (uintptr_t)p;
        if ((i & (reset_every - 1u)) == (reset_every - 1u)) {
            ra_reset(r);
        }
    }
    rb_end(ctx, total_ops);
    RB_KEEP(acc);

    ra_destroy(r);
}

RB_CASE(latency_64_tsc) {
    ra_config_t cfg = {0};
    cfg.capacity = 16u << 20;
    cfg.flags    = RA_CFG_PREFAULT;

    ra_region_t* r = ra_create(&cfg);
    if (!r) abort();
    ra_warmup(r);

    const uint64_t samples = 32768u; /* 2 MiB < 16 MiB capacity */
    void* p = NULL;
    for (uint64_t i = 0; i < samples; ++i) {
        RB_TIME(ctx, p = ra_alloc(r, 64u, 16u));
        RB_KEEP(p);
    }

    ra_destroy(r);
}

static void run_touch_4m(rb_ctx_t* ctx, uint32_t flags) {
    const size_t pages = 1024u; /* 4 MiB total */
    ra_config_t cfg = {0};
    cfg.capacity = (uint64_t)pages * 4096u;
    cfg.flags    = flags;

    ra_region_t* r = ra_create(&cfg);
    if (!r) abort();
    ra_warmup(r);

    rb_begin(ctx);
    for (size_t i = 0; i < pages; ++i) {
        unsigned char* p = (unsigned char*)ra_alloc(r, 4096u, 4096u);
        if (p) p[0] = (unsigned char)i;
    }
    rb_end(ctx, pages);

    ra_destroy(r);
}

RB_CASE(touch_4m_cold)     { run_touch_4m(ctx, 0u); }
RB_CASE(touch_4m_prefault) { run_touch_4m(ctx, RA_CFG_PREFAULT); }
