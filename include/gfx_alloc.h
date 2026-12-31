#ifndef GFX_ALLOC_H
#define GFX_ALLOC_H

#include "types.h"

/* Budgeted, page-contiguous GUI memory (PMM backed, identity mapped). */

#define GFX_ALLOC_LIMIT_MAX (64u * 1024u * 1024u)
#define GFX_ALLOC_LIMIT_MIN (2u * 1024u * 1024u)

typedef struct gfx_alloc_stats {
    uint64 budget;
    uint64 current;
    uint64 peak;
    uint32 alloc_count;
    uint32 fail_count;
    uint32 page_count;
} gfx_alloc_stats_t;

int gfx_alloc_init(void);
void* gfx_alloc_pages(uint64 bytes);
void gfx_free_pages(void* ptr, uint64 bytes);
void gfx_alloc_get_stats(gfx_alloc_stats_t* out);
void gfx_alloc_log(const char* op);

#endif /* GFX_ALLOC_H */
