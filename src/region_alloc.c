#define _GNU_SOURCE
#include "region_alloc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define RA_HUGE_PAGE_SIZE ((size_t)2u * 1024u * 1024u)

typedef struct ra_chunk {
    unsigned char*   data;       /* starts at raw + page_size (page-aligned) */
    size_t           mmap_len;
    size_t           header_mmap_len;
    size_t           cap;        /* usable bytes in data */
    size_t           used;
    size_t           touch_step;
    struct ra_chunk* next;
    bool             prefaulted;
    bool             mlocked;
    bool             header_mlocked;
} ra_chunk_t;

struct ra_region {
    /* Cache line 0 (bytes 0x00..0x1F): hot bump state */
    unsigned char* cur_ptr;          /* next free byte in active chunk */
    unsigned char* cur_end;          /* exclusive limit (min of chunk end and cap limit) */
    uint64_t       bytes_requested;  /* exact sum of live requested sizes */
    uint64_t       cur_base;         /* bytes_used at start of active chunk */

    /* Cold metadata and accounting */
    ra_chunk_t*    head;
    ra_chunk_t*    cur;
    ra_chunk_t*    spares;
    size_t         region_mmap_len;
    size_t         page_size;
    size_t         init_cap;
    size_t         next_chunk_cap;
    uint64_t       max_cap;          /* 0 = unbounded */
    uint64_t       bytes_reserved;
    uint64_t       peak_bytes_used;
    uint64_t       slow_path_count;
    uint64_t       chunk_count;
    uint32_t       cfg_flags;
    bool           region_mlocked;
};

typedef struct ra_marker_payload {
    ra_chunk_t* chunk;
    size_t      offset;
    uint64_t    bytes_requested;
    uint64_t    bytes_used;
} ra_marker_payload_t;

_Static_assert(sizeof(ra_chunk_t) <= 4096u, "ra_chunk_t must fit in one page");
_Static_assert(sizeof(struct ra_region) <= 4096u, "ra_region must fit in one page");
_Static_assert(sizeof(ra_marker_payload_t) <= sizeof(ra_marker_t),
               "ra_marker_payload_t must fit in ra_marker_t");
_Static_assert(offsetof(struct ra_region, cur_base) + sizeof(uint64_t) <= 64u,
               "hot bump fields must fit in first cache line");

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

static void ra_sync_cur_end(ra_region_t* r) {
    ra_chunk_t* c = r->cur;
    size_t cap = c->cap;
    uint64_t limit = (r->max_cap != 0u) ? r->max_cap : UINT64_MAX;
    if (r->cur_base >= limit) {
        cap = 0u;
    } else {
        uint64_t avail = limit - r->cur_base;
        if (avail < (uint64_t)cap) {
            cap = (size_t)avail;
        }
    }
    r->cur_end = c->data + cap;
}

static void* ra_mmap_thp_aligned(size_t hp_cap) {
    void* data = NULL;
    void* thp = mmap(NULL, hp_cap, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (thp != MAP_FAILED &&
        (((uintptr_t)thp & (uintptr_t)(RA_HUGE_PAGE_SIZE - 1u)) == 0u)) {
        data = thp;
    } else {
        if (thp != MAP_FAILED) (void)munmap(thp, hp_cap);
        if (hp_cap <= SIZE_MAX - RA_HUGE_PAGE_SIZE) {
            size_t extra = hp_cap + RA_HUGE_PAGE_SIZE;
            void* raw = mmap(NULL, extra, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (raw != MAP_FAILED) {
                unsigned char* base = (unsigned char*)raw;
                uintptr_t mask = (uintptr_t)(RA_HUGE_PAGE_SIZE - 1u);
                size_t mis = (size_t)((uintptr_t)base & mask);
                size_t lead = mis ? (RA_HUGE_PAGE_SIZE - mis) : 0u;
                size_t trail = extra - lead - hp_cap;
                unsigned char* aligned_ptr = base + lead;
                if (lead != 0u) (void)munmap(base, lead);
                if (trail != 0u) (void)munmap(aligned_ptr + hp_cap, trail);
                data = aligned_ptr;
            }
        }
    }
#ifdef MADV_HUGEPAGE
    if (data != NULL) (void)madvise(data, hp_cap, MADV_HUGEPAGE);
#endif
    return data;
}

static ra_chunk_t* ra_chunk_map(size_t usable_cap, size_t page_size,
                                uint32_t cfg_flags, bool allow_grow_over_cap) {
    if (usable_cap == 0u) usable_cap = page_size;
    size_t aligned_cap = 0u;
    if (!ra_round_up_checked(usable_cap, page_size, &aligned_cap)) return NULL;

    bool try_huge = ((cfg_flags & RA_CFG_HUGEPAGES) != 0u) &&
                    (aligned_cap >= RA_HUGE_PAGE_SIZE) &&
                    (page_size <= RA_HUGE_PAGE_SIZE);
    if (try_huge) {
        size_t hp_cap = 0u;
        if (ra_round_up_checked(aligned_cap, RA_HUGE_PAGE_SIZE, &hp_cap)) {
            void* hdr_raw = mmap(NULL, page_size, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (hdr_raw != MAP_FAILED) {
                void* data = NULL;
                size_t touch_step = page_size;
#ifdef MAP_HUGETLB
                int ht_flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB;
#ifdef MAP_HUGE_2MB
                ht_flags |= (int)MAP_HUGE_2MB;
#endif
                void* ht = mmap(NULL, hp_cap, PROT_READ | PROT_WRITE, ht_flags, -1, 0);
                if (ht != MAP_FAILED) { data = ht; touch_step = RA_HUGE_PAGE_SIZE; }
#endif
                if (data == NULL) data = ra_mmap_thp_aligned(hp_cap);
                if (data != NULL) {
                    ra_chunk_t* c = (ra_chunk_t*)hdr_raw;
                    c->data = (unsigned char*)data;
                    c->mmap_len = hp_cap;
                    c->header_mmap_len = page_size;
                    c->cap = allow_grow_over_cap ? hp_cap : aligned_cap;
                    c->used = 0u;
                    c->touch_step = touch_step;
                    c->next = NULL;
                    c->prefaulted = false;
                    c->mlocked = false;
                    c->header_mlocked = false;
                    return c;
                }
                (void)munmap(hdr_raw, page_size);
            }
        }
    }

    if (aligned_cap > SIZE_MAX - page_size) return NULL;
    size_t mmap_len = page_size + aligned_cap;
    void* raw = mmap(NULL, mmap_len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    ra_chunk_t* c = (ra_chunk_t*)raw;
    c->data = (unsigned char*)raw + page_size;
    c->mmap_len = mmap_len;
    c->header_mmap_len = 0u;
    c->cap = aligned_cap;
    c->used = 0u;
    c->touch_step = page_size;
    c->next = NULL;
    c->prefaulted = false;
    c->mlocked = false;
    c->header_mlocked = false;
    return c;
}

static void ra_chunk_unmap_list(ra_chunk_t* c) {
    while (c != NULL) {
        ra_chunk_t* next = c->next;
        size_t hdr_len = c->header_mmap_len;
        if (hdr_len != 0u) {
            void* data = c->data;
            size_t data_len = c->mmap_len;
            (void)munmap(data, data_len);
            (void)munmap(c, hdr_len);
        } else {
            (void)munmap(c, c->mmap_len);
        }
        c = next;
    }
}

static void ra_prefault_chunk(ra_chunk_t* c) {
    if (c->prefaulted) return;
    size_t step = c->touch_step;
    size_t off = c->used;
    if (off < c->cap) {
        volatile unsigned char* data = c->data;
        data[off] = 0u;
        size_t rem_to_step = step - (off & (step - 1u));
        if (rem_to_step <= c->cap - off) {
            off += rem_to_step;
            while (off < c->cap) {
                data[off] = 0u;
                if (step >= c->cap - off) break;
                off += step;
            }
        }
    }
    c->prefaulted = true;
}

static void ra_warmup_list(ra_chunk_t* c, uint32_t cfg_flags) {
    bool do_prefault = (cfg_flags & RA_CFG_PREFAULT) != 0u;
    bool do_mlock = (cfg_flags & RA_CFG_MLOCK) != 0u;
    while (c != NULL) {
        if (do_prefault) ra_prefault_chunk(c);
        if (do_mlock) {
            if (c->header_mmap_len != 0u) {
                if (!c->header_mlocked && mlock(c, c->header_mmap_len) == 0)
                    c->header_mlocked = true;
                if (!c->mlocked && mlock(c->data, c->mmap_len) == 0)
                    c->mlocked = true;
            } else if (!c->mlocked && mlock(c, c->mmap_len) == 0) {
                c->mlocked = true;
            }
        }
        c = c->next;
    }
}

static void ra_spares_push_chain(ra_region_t* r, ra_chunk_t* c) {
    while (c != NULL) {
        ra_chunk_t* next = c->next;
        c->used = 0u;
        c->next = r->spares;
        r->spares = c;
        c = next;
    }
}

static ra_chunk_t* ra_spares_pop_fit(ra_region_t* r, size_t min_cap) {
    ra_chunk_t** best_link = NULL;
    ra_chunk_t*  best = NULL;
    for (ra_chunk_t** link = &r->spares; *link != NULL; link = &(*link)->next) {
        ra_chunk_t* c = *link;
        if (c->cap >= min_cap && (best == NULL || c->cap < best->cap)) {
            best = c;
            best_link = link;
            if (c->cap == min_cap) {
                break;
            }
        }
    }
    if (best != NULL) {
        *best_link = best->next;
        best->next = NULL;
        best->used = 0u;
    }
    return best;
}

static __attribute__((noinline)) void* ra_alloc_slow(ra_region_t* r,
                                                     size_t size,
                                                     size_t align) {
    (void)align; /* chunk data starts page-aligned (>= RA_MAX_ALIGN) */
    ra_chunk_t* old = r->cur;
    size_t old_chunk_used = (size_t)(r->cur_ptr - old->data);
    size_t tail = old->cap - old_chunk_used;
    uint64_t old_used = r->cur_base + (uint64_t)old_chunk_used;

    if (old_used > UINT64_MAX - (uint64_t)tail ||
        (uint64_t)size > UINT64_MAX - old_used - (uint64_t)tail) {
        return NULL;
    }
    if (r->max_cap != 0u) {
        if (old_used > r->max_cap) {
            return NULL;
        }
        uint64_t budget = r->max_cap - old_used;
        if ((uint64_t)tail > budget || (uint64_t)size > budget - (uint64_t)tail) {
            return NULL;
        }
    }

    ra_chunk_t* ch = ra_spares_pop_fit(r, size);
    if (ch == NULL) {
        const size_t max_growth_cap = 4u * 1024u * 1024u;
        size_t new_cap = r->next_chunk_cap;
        if (r->max_cap != 0u) {
            uint64_t avail = r->max_cap - old_used - (uint64_t)tail;
            if ((uint64_t)new_cap > avail) {
                new_cap = (size_t)avail;
            }
        }
        if (new_cap < size) {
            new_cap = size;
        }

        ch = ra_chunk_map(new_cap, r->page_size, r->cfg_flags, r->max_cap == 0u);
        if (ch == NULL) {
            return NULL;
        }
        r->bytes_reserved += (uint64_t)ch->header_mmap_len + (uint64_t)ch->mmap_len;
        r->chunk_count += 1u;

        if (r->next_chunk_cap < max_growth_cap) {
            size_t doubled = (r->next_chunk_cap > SIZE_MAX / 2u)
                                 ? max_growth_cap
                                 : r->next_chunk_cap * 2u;
            r->next_chunk_cap = (doubled > max_growth_cap) ? max_growth_cap : doubled;
        }
    }

    old->used = old->cap;
    old->next = ch;
    r->cur = ch;
    ch->used = size;

    uint64_t new_base = old_used + (uint64_t)tail;
    uint64_t new_used = new_base + (uint64_t)size;
    r->cur_base = new_base;
    r->cur_ptr = ch->data + size;
    ra_sync_cur_end(r);

    r->bytes_requested += (uint64_t)size;
    if (new_used > r->peak_bytes_used) {
        r->peak_bytes_used = new_used;
    }
    r->slow_path_count += 1u;
    return ch->data;
}

const char* ra_name(void) { return "arenix_24115147"; }
uint32_t ra_api_version(void) { return RA_API_VERSION; }
uint32_t ra_capabilities(void) { return RA_CAP_PREFAULT | RA_CAP_HUGEPAGES; }

ra_region_t* ra_create(const ra_config_t* cfg) {
    uint64_t req_cap = 0u;
    uint64_t max_cap = 0u;
    uint32_t flags = 0u;
    if (cfg != NULL) {
        req_cap = cfg->capacity;
        max_cap = cfg->max_capacity;
        flags = cfg->flags;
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

    ra_chunk_t* ch = ra_chunk_map(init_cap, page_size, flags, max_cap == 0u);
    if (ch == NULL) {
        (void)munmap(r_raw, region_mmap_len);
        return NULL;
    }

    ra_region_t* r = (ra_region_t*)r_raw;
    r->cur_ptr = ch->data;
    r->bytes_requested = 0u;
    r->cur_base = 0u;
    r->head = ch;
    r->cur = ch;
    r->spares = NULL;
    r->region_mmap_len = region_mmap_len;
    r->page_size = page_size;
    r->init_cap = ch->cap;
    r->next_chunk_cap = ch->cap;
    r->max_cap = max_cap;
    r->bytes_reserved = (uint64_t)region_mmap_len + (uint64_t)ch->header_mmap_len + (uint64_t)ch->mmap_len;
    r->peak_bytes_used = 0u;
    r->slow_path_count = 0u;
    r->chunk_count = 1u;
    r->cfg_flags = flags;
    r->region_mlocked = false;
    ra_sync_cur_end(r);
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

void ra_warmup(ra_region_t* r) {
    if (r == NULL) {
        return;
    }
    /* Sync active chunk usage so pre-faulting preserves live bytes. */
    r->cur->used = (size_t)(r->cur_ptr - r->cur->data);
    ra_warmup_list(r->head, r->cfg_flags);
    ra_warmup_list(r->spares, r->cfg_flags);
    if ((r->cfg_flags & RA_CFG_MLOCK) != 0u && !r->region_mlocked) {
        if (mlock(r, r->region_mmap_len) == 0) {
            r->region_mlocked = true;
        }
    }
}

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

    unsigned char* cur = r->cur_ptr;
    unsigned char* end = r->cur_end;
    size_t mask = align - 1u;
    size_t pad = ((size_t)0 - (size_t)(uintptr_t)cur) & mask;
    size_t rem = (size_t)(end - cur);

    if (__builtin_expect(pad <= rem && size <= rem - pad, 1)) {
        unsigned char* p = cur + pad;
        r->cur_ptr = p + size;
        r->bytes_requested += (uint64_t)size;
        return p;
    }

    return ra_alloc_slow(r, size, align);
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
    ra_marker_t m;
    memset(&m, 0, sizeof(m));
    if (r == NULL) {
        return m;
    }
    size_t off = (size_t)(r->cur_ptr - r->cur->data);
    ra_marker_payload_t p;
    p.chunk = r->cur;
    p.offset = off;
    p.bytes_requested = r->bytes_requested;
    p.bytes_used = r->cur_base + (uint64_t)off;
    memcpy(&m, &p, sizeof(p));
    return m;
}

void ra_rewind(ra_region_t* r, ra_marker_t m) {
    if (r == NULL) {
        return;
    }
    ra_marker_payload_t p;
    memcpy(&p, &m, sizeof(p));
    if (p.chunk == NULL) {
        return;
    }
    uint64_t cur_used = r->cur_base + (uint64_t)(r->cur_ptr - r->cur->data);
    if (cur_used > r->peak_bytes_used) {
        r->peak_bytes_used = cur_used;
    }
    ra_chunk_t* target = p.chunk;
    if (target->next != NULL) {
        ra_spares_push_chain(r, target->next);
        target->next = NULL;
    }
    target->used = p.offset;
    r->cur = target;
    r->cur_ptr = target->data + p.offset;
    r->cur_base = p.bytes_used - (uint64_t)p.offset;
    r->bytes_requested = p.bytes_requested;
    ra_sync_cur_end(r);
}

void ra_reset(ra_region_t* r) {
    if (r == NULL) {
        return;
    }
    uint64_t cur_used = r->cur_base + (uint64_t)(r->cur_ptr - r->cur->data);
    if (cur_used > r->peak_bytes_used) {
        r->peak_bytes_used = cur_used;
    }
    if (r->head->next != NULL) {
        ra_spares_push_chain(r, r->head->next);
        r->head->next = NULL;
    }
    r->head->used = 0u;
    r->cur = r->head;
    r->cur_ptr = r->head->data;
    r->cur_base = 0u;
    r->next_chunk_cap = r->init_cap;
    r->bytes_requested = 0u;
    ra_sync_cur_end(r);
}

void ra_epoch_advance(ra_region_t* r) { (void)r; }

void ra_get_stats(const ra_region_t* r, ra_stats_t* out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (r == NULL) {
        return;
    }
    uint64_t used = r->cur_base + (uint64_t)(r->cur_ptr - r->cur->data);
    uint64_t peak = (used > r->peak_bytes_used) ? used : r->peak_bytes_used;
    out->bytes_requested = r->bytes_requested;
    out->bytes_used      = used;
    out->bytes_reserved  = r->bytes_reserved;
    out->peak_bytes_used = peak;
    out->slow_path_count = r->slow_path_count;
    out->chunk_count     = r->chunk_count;
}
