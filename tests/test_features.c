#define _POSIX_C_SOURCE 200809L
#include "region_alloc.h"

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#  define RA_TEST_SANITIZED 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define RA_TEST_SANITIZED 1
#  else
#    define RA_TEST_SANITIZED 0
#  endif
#else
#  define RA_TEST_SANITIZED 0
#endif

#define RA_TEST_HUGE_SIZE ((size_t)2u * 1024u * 1024u)

static volatile unsigned char g_sink;

static size_t get_ps(void) {
    long ps = sysconf(_SC_PAGESIZE);
    return (ps > 0) ? (size_t)ps : 4096u;
}

static bool has_vmflag(const char* line, const char* flag) {
    size_t flen = strlen(flag);
    const char* p = strchr(line, ':');
    if (!p) return false;
    p++;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\n') break;
        const char* start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') p++;
        if ((size_t)(p - start) == flen && memcmp(start, flag, flen) == 0) {
            return true;
        }
    }
    return false;
}

static bool thp_is_never(void) {
    FILE* f = fopen("/sys/kernel/mm/transparent_hugepage/enabled", "r");
    if (!f) return true;
    char buf[128] = {0};
    size_t n = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    if (n == 0u) return true;
    buf[n] = '\0';
    return strstr(buf, "[never]") != NULL;
}

static bool inspect_smaps(uintptr_t target, unsigned long* size_kb,
                          unsigned long* anon_hp_kb, bool* has_hg, bool* has_ht) {
    *size_kb = 0ul;
    *anon_hp_kb = 0ul;
    *has_hg = false;
    *has_ht = false;
    FILE* f = fopen("/proc/self/smaps", "r");
    if (!f) return false;
    char line[512];
    bool match = false, found = false;
    while (fgets(line, sizeof(line), f)) {
        unsigned long start = 0ul, end = 0ul;
        char perms[8];
        if (sscanf(line, "%lx-%lx %7s %*x %*x:%*x", &start, &end, perms) == 3) {
            match = (target >= start && target < end);
            if (match) found = true;
        } else if (match) {
            unsigned long v = 0ul;
            if (sscanf(line, "Size: %lu kB", &v) == 1) *size_kb = v;
            else if (sscanf(line, "AnonHugePages: %lu kB", &v) == 1) *anon_hp_kb = v;
            else if (strncmp(line, "VmFlags:", 8) == 0) {
                *has_hg = has_vmflag(line, "hg");
                *has_ht = has_vmflag(line, "ht");
            }
        }
    }
    fclose(f);
    return found;
}

static unsigned long read_vmsize_kb(void) {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0ul;
    char line[256];
    unsigned long val = 0ul;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "VmSize: %lu kB", &val) == 1) break;
    }
    fclose(f);
    return val;
}

static void check_filled(const unsigned char* p, size_t n, unsigned char val) {
    for (size_t i = 0; i < n; i++) {
        assert(p[i] == val);
    }
}

static void test_capabilities(void) {
    assert(ra_api_version() == RA_API_VERSION);
    assert(ra_capabilities() == (RA_CAP_PREFAULT | RA_CAP_HUGEPAGES));
    puts("[PASS] capabilities");
}

static void test_prefault_preserves_partial_page_and_idempotent(void) {
    ra_config_t cfg = {0};
    cfg.capacity = 64u * 1024u;
    cfg.flags = RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    assert(r != NULL);

    /* Allocate 5000 bytes (crosses page boundary, stops mid-page at offset 904). */
    unsigned char* a = ra_alloc(r, 5000u, 8u);
    assert(a != NULL);
    memset(a, 0xA5, 5000u);

    ra_warmup(r);
    check_filled(a, 5000u, 0xA5);

    unsigned char* b = ra_alloc(r, 128u * 1024u, 64u); /* forces growth chunk */
    assert(b != NULL);
    memset(b, 0x5A, 128u * 1024u);

    ra_warmup(r); /* second warmup must preserve both chunks */
    check_filled(a, 5000u, 0xA5);
    check_filled(b, 128u * 1024u, 0x5A);

    ra_reset(r);
    ra_warmup(r); /* warmup with spare chunk populated */
    ra_stats_t st;
    ra_get_stats(r, &st);
    assert(st.bytes_requested == 0u && st.bytes_used == 0u && st.chunk_count == 2u);
    ra_destroy(r);
    puts("[PASS] prefault_preserves_partial_page_and_idempotent");
}

static void test_prefault_zero_faults(void) {
    const size_t cap = 8u * 1024u * 1024u;
    ra_config_t cfg = {0};
    cfg.capacity = cap;
    cfg.flags = RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    assert(r != NULL);
    ra_warmup(r);

    g_sink = 0u; /* fault g_sink's .bss page before measuring allocator faults */
    struct rusage before, after;
    assert(getrusage(RUSAGE_SELF, &before) == 0);
    for (size_t i = 0; i < cap / 4096u; i++) {
        unsigned char* p = ra_alloc(r, 4096u, 4096u);
        assert(p != NULL);
        p[0] = (unsigned char)i;
        g_sink = p[0];
    }
    assert(getrusage(RUSAGE_SELF, &after) == 0);
    long faults = after.ru_minflt - before.ru_minflt;
    ra_destroy(r);
#if !RA_TEST_SANITIZED
    if (faults != 0) {
        fprintf(stderr, "prefault_zero_faults: minflt=%ld (expected 0)\n", faults);
    }
    assert(faults == 0);
    printf("[PASS] prefault_zero_faults (minflt=%ld)\n", faults);
#else
    printf("[SKIP] prefault_zero_faults (sanitizer build, minflt=%ld)\n", faults);
#endif
}

static void test_hugepage_alignment_and_smaps(void) {
    const size_t ps = get_ps();
    const size_t cap = 8u * 1024u * 1024u;
    ra_config_t cfg = {0};
    cfg.capacity = cap;
    cfg.flags = RA_CFG_HUGEPAGES | RA_CFG_PREFAULT;
    ra_region_t* r = ra_create(&cfg);
    assert(r != NULL);
    ra_warmup(r);

    ra_stats_t st;
    ra_get_stats(r, &st);
    assert(st.bytes_reserved == (uint64_t)(2u * ps + cap));

    void* p = ra_alloc(r, 4096u, 4096u);
    assert(p != NULL);
    assert(((uintptr_t)p & (RA_TEST_HUGE_SIZE - 1u)) == 0u);

    unsigned long size_kb = 0ul, anon_hp_kb = 0ul;
    bool has_hg = false, has_ht = false;
    if (inspect_smaps((uintptr_t)p, &size_kb, &anon_hp_kb, &has_hg, &has_ht)) {
        if (has_hg || has_ht) {
            assert(size_kb == 8192ul);
        } else if (!thp_is_never()) {
            assert(false && "expected hg or ht VmFlag with THP enabled");
        }
        printf("[PASS] hugepage_alignment_and_smaps (size=%lu kB AnonHugePages=%lu kB hg=%d ht=%d)\n",
               size_kb, anon_hp_kb, (int)has_hg, (int)has_ht);
    } else {
        puts("[PASS] hugepage_alignment_and_smaps (aligned 2 MiB; smaps unavailable)");
    }
    ra_destroy(r);
}

static void test_hugepage_sub2m_and_cap_rounding(void) {
    const size_t ps = get_ps();

    /* Sub-2 MiB request uses standard contiguous chunk layout. */
    ra_config_t small = {0};
    small.capacity = 64u * 1024u;
    small.flags = RA_CFG_HUGEPAGES;
    ra_region_t* rs = ra_create(&small);
    assert(rs != NULL);
    ra_stats_t st;
    ra_get_stats(rs, &st);
    assert(st.bytes_reserved == (uint64_t)(2u * ps + 64u * 1024u));
    assert(ra_alloc(rs, 64u, 64u) != NULL);
    ra_destroy(rs);

    /* Bounded (max_capacity != 0): usable cap stays aligned_cap (2 MiB + ps), not 4 MiB. */
    ra_config_t bounded = {0};
    bounded.capacity = RA_TEST_HUGE_SIZE + ps;
    bounded.max_capacity = 3u * 1024u * 1024u;
    bounded.flags = RA_CFG_HUGEPAGES;
    ra_region_t* rb = ra_create(&bounded);
    assert(rb != NULL);
    ra_get_stats(rb, &st);
    assert(st.bytes_reserved == (uint64_t)(2u * ps + 4u * 1024u * 1024u));
    void* b1 = ra_alloc(rb, RA_TEST_HUGE_SIZE + ps, 1u);
    assert(b1 != NULL && (((uintptr_t)b1 & (RA_TEST_HUGE_SIZE - 1u)) == 0u));
    assert(ra_alloc(rb, 1024u * 1024u, 1u) == NULL); /* exceeds max_capacity */
    assert(ra_alloc(rb, 1024u * 1024u - ps, 1u) != NULL);
    assert(ra_alloc(rb, 1u, 1u) == NULL);
    ra_get_stats(rb, &st);
    assert(st.bytes_used == bounded.max_capacity);
    assert(st.bytes_requested == bounded.max_capacity);
    ra_destroy(rb);

    /* Unbounded (max_capacity == 0): rounded 4 MiB huge chunk is usable without growth. */
    ra_config_t unbounded = {0};
    unbounded.capacity = RA_TEST_HUGE_SIZE + ps;
    unbounded.max_capacity = 0u;
    unbounded.flags = RA_CFG_HUGEPAGES;
    ra_region_t* ru = ra_create(&unbounded);
    assert(ru != NULL);
    void* u1 = ra_alloc(ru, 3u * 1024u * 1024u + 512u * 1024u, 1u);
    assert(u1 != NULL && (((uintptr_t)u1 & (RA_TEST_HUGE_SIZE - 1u)) == 0u));
    ra_get_stats(ru, &st);
    assert(st.chunk_count == 1u && st.slow_path_count == 0u);
    ra_destroy(ru);

    puts("[PASS] hugepage_sub2m_and_cap_rounding");
}

static void test_hugepage_rewind_spares_and_mlock(void) {
    ra_config_t cfg = {0};
    cfg.capacity = RA_TEST_HUGE_SIZE;
    cfg.flags = RA_CFG_HUGEPAGES | RA_CFG_PREFAULT | RA_CFG_MLOCK;
    ra_region_t* r = ra_create(&cfg);
    assert(r != NULL);
    ra_warmup(r);

    unsigned char* p1 = ra_alloc(r, 1024u * 1024u, 1u);
    assert(p1 != NULL);
    memset(p1, 0x11, 1024u * 1024u);
    ra_marker_t m = ra_mark(r);

    unsigned char* p2 = ra_alloc(r, RA_TEST_HUGE_SIZE, 1u);
    assert(p2 != NULL && (((uintptr_t)p2 & (RA_TEST_HUGE_SIZE - 1u)) == 0u));
    memset(p2, 0x22, RA_TEST_HUGE_SIZE);

    ra_stats_t st;
    ra_get_stats(r, &st);
    assert(st.chunk_count == 2u && st.bytes_used == 4u * 1024u * 1024u);
    assert(st.bytes_requested == 3u * 1024u * 1024u);

    ra_rewind(r, m);
    check_filled(p1, 1024u * 1024u, 0x11);
    ra_get_stats(r, &st);
    assert(st.chunk_count == 2u && st.bytes_used == 1024u * 1024u);

    unsigned char* p3 = ra_alloc(r, RA_TEST_HUGE_SIZE, 1u);
    assert(p3 == p2); /* reused spare huge chunk without remapping */
    ra_reset(r);
    ra_get_stats(r, &st);
    assert(st.bytes_used == 0u && st.bytes_requested == 0u);
    assert(st.peak_bytes_used == 4u * 1024u * 1024u && st.chunk_count == 2u);
    ra_warmup(r);
    ra_destroy(r);

    /* Non-huge mlock smoke test (succeeds whether RLIMIT_MEMLOCK allows or not). */
    ra_config_t ml = {0};
    ml.capacity = 64u * 1024u;
    ml.flags = RA_CFG_PREFAULT | RA_CFG_MLOCK;
    ra_region_t* rm = ra_create(&ml);
    assert(rm != NULL);
    ra_warmup(rm);
    unsigned char* pm = ra_alloc(rm, 4096u, 64u);
    assert(pm != NULL);
    memset(pm, 0x33, 4096u);
    check_filled(pm, 4096u, 0x33);
    ra_destroy(rm);

    puts("[PASS] hugepage_rewind_spares_and_mlock");
}

static void test_hugepage_no_leak_loop(void) {
    for (int i = 0; i < 10; i++) {
        ra_config_t cfg = {0};
        cfg.capacity = RA_TEST_HUGE_SIZE;
        cfg.flags = RA_CFG_HUGEPAGES | RA_CFG_PREFAULT;
        ra_region_t* r = ra_create(&cfg);
        assert(r != NULL);
        ra_warmup(r);
        assert(ra_alloc(r, RA_TEST_HUGE_SIZE, 1u) != NULL);
        assert(ra_alloc(r, RA_TEST_HUGE_SIZE, 1u) != NULL);
        ra_destroy(r);
    }
    unsigned long vm_before = read_vmsize_kb();
    for (int i = 0; i < 200; i++) {
        ra_config_t cfg = {0};
        cfg.capacity = RA_TEST_HUGE_SIZE;
        cfg.flags = RA_CFG_HUGEPAGES | RA_CFG_PREFAULT;
        ra_region_t* r = ra_create(&cfg);
        assert(r != NULL);
        ra_warmup(r);
        unsigned char* p1 = ra_alloc(r, RA_TEST_HUGE_SIZE, 1u);
        unsigned char* p2 = ra_alloc(r, RA_TEST_HUGE_SIZE, 1u);
        assert(p1 != NULL && p2 != NULL);
        p1[0] = (unsigned char)i;
        p2[0] = (unsigned char)i;
        g_sink = p1[0] ^ p2[0];
        ra_destroy(r);
    }
    unsigned long vm_after = read_vmsize_kb();
#if !RA_TEST_SANITIZED
    if (vm_before > 0ul) {
        assert(vm_after <= vm_before + 4096ul);
    }
    printf("[PASS] hugepage_no_leak_loop (VmSize before=%lu kB after=%lu kB)\n",
           vm_before, vm_after);
#else
    printf("[PASS] hugepage_no_leak_loop (sanitizer build, before=%lu after=%lu kB)\n",
           vm_before, vm_after);
#endif
}

int main(void) {
    test_capabilities();
    test_prefault_preserves_partial_page_and_idempotent();
    test_prefault_zero_faults();
    test_hugepage_alignment_and_smaps();
    test_hugepage_sub2m_and_cap_rounding();
    test_hugepage_rewind_spares_and_mlock();
    test_hugepage_no_leak_loop();
    puts("ALL FEATURE TESTS PASSED");
    return 0;
}
