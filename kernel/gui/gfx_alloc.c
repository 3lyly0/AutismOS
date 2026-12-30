#include "gfx_alloc.h"
#include "pmm.h"
#include "string.h"
#include "video.h"

#define GUI_PAGE_SIZE 4096u

static struct {
    uint8 initialized;
    uint64 budget;
    uint64 current;
    uint64 peak;
    uint32 alloc_count;
    uint32 fail_count;
    uint32 page_count;
} g_alloc;

static uint64 alloc_align_up(uint64 v, uint64 a) {
    return (v + a - 1u) & ~(a - 1u);
}

int gfx_alloc_init(void) {
    if (g_alloc.initialized) {
        return 0;
    }
    pmm_stats_t stats;
    pmm_get_stats(&stats);
    uint64 total_bytes = stats.total_memory * 1024u;
    uint64 budget = total_bytes / 8u;
    if (budget > GFX_ALLOC_LIMIT_MAX) {
        budget = GFX_ALLOC_LIMIT_MAX;
    }
    if (budget < GFX_ALLOC_LIMIT_MIN) {
        budget = GFX_ALLOC_LIMIT_MIN;
    }
    memset(&g_alloc, 0, sizeof(g_alloc));
    g_alloc.budget = budget;
    g_alloc.initialized = 1;
    debug_print("GFX: alloc budget=");
    debug_print_hex64(budget);
    debug_print(" bytes\n");
    return 0;
}

void* gfx_alloc_pages(uint64 bytes) {
    if (!g_alloc.initialized || bytes == 0) {
        return NULL;
    }
    uint64 rounded = alloc_align_up(bytes, GUI_PAGE_SIZE);
    if (rounded < bytes || rounded > g_alloc.budget ||
        rounded > g_alloc.budget - g_alloc.current) {
        g_alloc.fail_count++;
        return NULL;
    }
    uint64 pages = rounded / GUI_PAGE_SIZE;
    if (pages > 0xFFFFFFFFu) {
        g_alloc.fail_count++;
        return NULL;
    }
    uint64 frame = pmm_alloc_frames64(pages);
    if (frame == PMM_NO_FRAME) {
        g_alloc.fail_count++;
        return NULL;
    }
    void* ptr = (void*)(uintptr)(frame << PMM_PAGE_SHIFT);
    memset(ptr, 0, (size_t)rounded);
    g_alloc.current += rounded;
    if (g_alloc.current > g_alloc.peak) {
        g_alloc.peak = g_alloc.current;
    }
    g_alloc.alloc_count++;
    g_alloc.page_count += (uint32)pages;
    return ptr;
}

void gfx_free_pages(void* ptr, uint64 bytes) {
    if (!g_alloc.initialized || !ptr || bytes == 0) {
        return;
    }
    uint64 rounded = alloc_align_up(bytes, GUI_PAGE_SIZE);
    uint64 pages = rounded / GUI_PAGE_SIZE;
    uint64 frame = ((uint64)(uintptr)ptr) >> PMM_PAGE_SHIFT;
    pmm_free_frames64(frame, pages);
    if (g_alloc.current >= rounded) {
        g_alloc.current -= rounded;
    } else {
        g_alloc.current = 0;
    }
    if (g_alloc.page_count >= pages) {
        g_alloc.page_count -= (uint32)pages;
    } else {
        g_alloc.page_count = 0;
    }
}

void gfx_alloc_get_stats(gfx_alloc_stats_t* out) {
    if (!out) {
        return;
    }
    out->budget = g_alloc.budget;
    out->current = g_alloc.current;
    out->peak = g_alloc.peak;
    out->alloc_count = g_alloc.alloc_count;
    out->fail_count = g_alloc.fail_count;
    out->page_count = g_alloc.page_count;
}
