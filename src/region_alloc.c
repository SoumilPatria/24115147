#define _GNU_SOURCE
#include "region_alloc.h"

#include <string.h>

struct ra_region {
    int placeholder;
};

const char* ra_name(void) { return "arenix_24115147"; }
uint32_t ra_api_version(void) { return RA_API_VERSION; }
uint32_t ra_capabilities(void) { return 0u; }

ra_region_t* ra_create(const ra_config_t* cfg) { (void)cfg; return NULL; }
void ra_destroy(ra_region_t* r) { (void)r; }
void ra_warmup(ra_region_t* r) { (void)r; }

void* ra_alloc(ra_region_t* r, size_t size, size_t align) {
    (void)r; (void)size; (void)align;
    return NULL;
}

void* ra_alloc_ex(ra_region_t* r, const ra_request_t* req) {
    (void)r; (void)req;
    return NULL;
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
    (void)r;
    if (out) memset(out, 0, sizeof(*out));
}
