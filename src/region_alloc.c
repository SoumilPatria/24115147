#define _GNU_SOURCE
#include "region_alloc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct ra_chunk {
    unsigned char*   data;      /* starts at raw + page_size (page-aligned) */
    size_t           mmap_len;  /* exact length passed to mmap/munmap */
    size_t           cap;       /* usable bytes in data */
    size_t           used;      /* bytes consumed in data */
    struct ra_chunk* next;
} ra_chunk_t;

struct ra_region {
    ra_chunk_t* head;
    ra_chunk_t* cur;
    ra_chunk_t* spares;
    size_t      region_mmap_len;
    size_t      page_size;
    size_t      init_cap;
    uint64_t    max_cap;        /* 0 = unbounded */
    uint64_t    bytes_requested;
    uint64_t    bytes_used;
    uint64_t    bytes_reserved;
    uint64_t    peak_bytes_used;
    uint64_t    slow_path_count;
    uint64_t    chunk_count;
};

_Static_assert(sizeof(ra_chunk_t) <= 4096u, "ra_chunk_t must fit in one page");
_Static_assert(sizeof(struct ra_region) <= 4096u, "ra_region must fit in one page");

/* Valid, 4096-byte-aligned pointer for size == 0 requests (never dereferenced). */
static _Alignas(RA_MAX_ALIGN) unsigned char ra_zero_sentinel[1];

static size_t ra_page_size(void) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0 || ((size_t)ps & ((size_t)ps - 1u)) != 0u) {
        return 4096u;
    }
    return (size_t)ps;
}

static bool ra_round_up_checked(size_t n, size_t align, size_t* out) {
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return false;
    }
    if (n > SIZE_MAX - (align - 1u)) {
        return false;
    }
    *out = (n + (align - 1u)) & ~(align - 1u);
    return true;
}

static ra_chunk_t* ra_chunk_map(size_t usable_cap, size_t page_size) {
    if (usable_cap == 0u) {
        usable_cap = page_size;
    }
    size_t aligned_cap = 0u;
    if (!ra_round_up_checked(usable_cap, page_size, &aligned_cap)) {
        return NULL;
    }
    if (aligned_cap > SIZE_MAX - page_size) {
        return NULL;
    }
    size_t mmap_len = page_size + aligned_cap;
    void* raw = mmap(NULL, mmap_len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) {
        return NULL;
    }
    ra_chunk_t* c = (ra_chunk_t*)raw;
    c->data = (unsigned char*)raw + page_size;
    c->mmap_len = mmap_len;
    c->cap = aligned_cap;
    c->used = 0u;
    c->next = NULL;
    return c;
}

static void ra_chunk_unmap_list(ra_chunk_t* c) {
    while (c != NULL) {
        ra_chunk_t* next = c->next;
        (void)munmap(c, c->mmap_len);
        c = next;
    }
}

const char* ra_name(void) { return "arenix_24115147"; }
uint32_t ra_api_version(void) { return RA_API_VERSION; }
uint32_t ra_capabilities(void) { return 0u; }

ra_region_t* ra_create(const ra_config_t* cfg) {
    uint64_t req_cap = 0u;
    uint64_t max_cap = 0u;
    if (cfg != NULL) {
        req_cap = cfg->capacity;
        max_cap = cfg->max_capacity;
    }

    if (max_cap != 0u && max_cap < req_cap) {
        return NULL;
    }
    if (req_cap > (uint64_t)SIZE_MAX) {
        return NULL;
    }

    size_t page_size = ra_page_size();
    size_t init_cap = (size_t)req_cap;
    if (init_cap == 0u) {
        const size_t default_cap = 65536u;
        init_cap = (max_cap != 0u && max_cap < (uint64_t)default_cap)
                       ? (size_t)max_cap
                       : default_cap;
    }

    size_t region_mmap_len = 0u;
    if (!ra_round_up_checked(sizeof(struct ra_region), page_size, &region_mmap_len)) {
        return NULL;
    }

    void* r_raw = mmap(NULL, region_mmap_len, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r_raw == MAP_FAILED) {
        return NULL;
    }

    ra_chunk_t* ch = ra_chunk_map(init_cap, page_size);
    if (ch == NULL) {
        (void)munmap(r_raw, region_mmap_len);
        return NULL;
    }

    ra_region_t* r = (ra_region_t*)r_raw;
    r->head = ch;
    r->cur = ch;
    r->spares = NULL;
    r->region_mmap_len = region_mmap_len;
    r->page_size = page_size;
    r->init_cap = ch->cap;
    r->max_cap = max_cap;
    r->bytes_requested = 0u;
    r->bytes_used = 0u;
    r->bytes_reserved = (uint64_t)region_mmap_len + (uint64_t)ch->mmap_len;
    r->peak_bytes_used = 0u;
    r->slow_path_count = 0u;
    r->chunk_count = 1u;
    return r;
}

void ra_destroy(ra_region_t* r) {
    if (r == NULL) {
        return;
    }
    ra_chunk_unmap_list(r->head);
    ra_chunk_unmap_list(r->spares);
    size_t len = r->region_mmap_len;
    (void)munmap(r, len);
}

void ra_warmup(ra_region_t* r) { (void)r; }

void* ra_alloc(ra_region_t* r, size_t size, size_t align) {
    if (align == 0u) {
        align = 1u;
    }
    if (align > RA_MAX_ALIGN || (align & (align - 1u)) != 0u) {
        return NULL;
    }
    if (size == 0u) {
        return ra_zero_sentinel;
    }

    ra_chunk_t* c = r->cur;
    uintptr_t cur_addr = (uintptr_t)c->data + (uintptr_t)c->used;
    size_t mis = (size_t)(cur_addr & (align - 1u));
    size_t pad = mis ? (align - mis) : 0u;
    size_t rem = c->cap - c->used;

    if (pad <= rem && size <= rem - pad) {
        size_t need = pad + size;
        if (r->max_cap != 0u &&
            (r->bytes_used > r->max_cap || (uint64_t)need > r->max_cap - r->bytes_used)) {
            return NULL;
        }
        unsigned char* p = c->data + c->used + pad;
        c->used += need;
        r->bytes_requested += (uint64_t)size;
        r->bytes_used += (uint64_t)need;
        if (r->bytes_used > r->peak_bytes_used) {
            r->peak_bytes_used = r->bytes_used;
        }
        return p;
    }

    /* Slice 3 will add ra_alloc_slow(r, size, align) here. */
    return NULL;
}

void* ra_alloc_ex(ra_region_t* r, const ra_request_t* req) {
    if (req == NULL) {
        return NULL;
    }
    return ra_alloc(r, (size_t)req->size, (size_t)req->align);
}

void ra_free(ra_region_t* r, void* p, size_t size) {
    (void)r; (void)p; (void)size;
}

ra_marker_t ra_mark(ra_region_t* r) {
    (void)r;
    ra_marker_t m;
    memset(&m, 0, sizeof(m));
    return m;
}

void ra_rewind(ra_region_t* r, ra_marker_t m) { (void)r; (void)m; }
void ra_reset(ra_region_t* r) { (void)r; }
void ra_epoch_advance(ra_region_t* r) { (void)r; }

void ra_get_stats(const ra_region_t* r, ra_stats_t* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (r == NULL) {
        return;
    }
    out->bytes_requested = r->bytes_requested;
    out->bytes_used      = r->bytes_used;
    out->bytes_reserved  = r->bytes_reserved;
    out->peak_bytes_used = r->peak_bytes_used;
    out->slow_path_count = r->slow_path_count;
    out->chunk_count     = r->chunk_count;
}