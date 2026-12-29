#include "pmm.h"
#include "string.h"
#include "video.h"
#include "kernel.h"
#include "multiboot2.h"

/* Global PMM state (all frame counts/addresses are 64-bit). */
static struct {
    uint8_t* bitmap;          /* Bitmap: 1 = used, 0 = free */
    uint64_t total_frames;    /* Total tracked frames */
    uint64_t free_frames;     /* Number of free frames */
    uint64_t used_frames;     /* Number of used frames */
    uint64_t bitmap_size;     /* Size of bitmap in bytes */
    uint64_t highest_addr;    /* Highest available physical address end */
    uint64_t bitmap_addr;     /* Physical address of the bitmap */
    uint64_t heap_start;      /* Kernel heap physical/virtual base */
    uint64_t heap_size;       /* Kernel heap size in bytes */
    uint64_t next_hint;       /* Allocation search hint */
    uint8_t initialized;      /* Is PMM initialized? */
} g_pmm;

/* Sanity ceiling for tracked physical address space (256 TiB). */
#define PMM_MAX_TRACKED_ADDR (1ULL << 48)

typedef struct {
    uint64_t start;
    uint64_t end;
} pmm_range_t;

static inline uint64_t pmm_align_down(uint64_t value, uint64_t align) {
    return value & ~(align - 1);
}

static inline uint64_t pmm_align_up(uint64_t value, uint64_t align) {
    return (value + align - 1) & ~(align - 1);
}

static inline int pmm_bit_test(uint64_t frame) {
    if (frame >= g_pmm.total_frames) {
        return 1;
    }
    return (g_pmm.bitmap[frame >> 3] >> (frame & 7)) & 1;
}

static inline void pmm_bit_set_raw(uint64_t frame) {
    g_pmm.bitmap[frame >> 3] |= (uint8_t)(1u << (frame & 7));
}

static inline void pmm_bit_clear_raw(uint64_t frame) {
    g_pmm.bitmap[frame >> 3] &= (uint8_t)~(1u << (frame & 7));
}

/* Does [start, end) overlap any reserved range? Returns end of overlap or 0. */
static uint64_t pmm_overlap_end(const pmm_range_t* ranges, int count,
                                uint64_t start, uint64_t size) {
    uint64_t end = start + size;
    if (end < start) {
        return ~(uint64_t)0;
    }
    for (int i = 0; i < count; i++) {
        if (start < ranges[i].end && end > ranges[i].start) {
            return ranges[i].end;
        }
    }
    return 0;
}

/* Add a page-aligned reserved range if it is non-empty. */
static void pmm_add_reserved(pmm_range_t* ranges, int* count, int max,
                             uint64_t start, uint64_t end) {
    if (end <= start || *count >= max) {
        return;
    }
    uint64_t a_start = pmm_align_down(start, PMM_PAGE_SIZE);
    uint64_t a_end = pmm_align_up(end, PMM_PAGE_SIZE);
    if (a_end < a_start) {
        return;
    }
    ranges[*count].start = a_start;
    ranges[*count].end = a_end;
    (*count)++;
}

static void pmm_mark_reserved_range(const pmm_range_t* range) {
    uint64_t start_frame = range->start >> PMM_PAGE_SHIFT;
    uint64_t end_frame = range->end >> PMM_PAGE_SHIFT;
    if (end_frame <= start_frame) {
        return;
    }
    pmm_mark_range_used64(start_frame, end_frame - start_frame);
}

int pmm_init_mb2(const void *mbi) {
    if (!mbi) {
        debug_print("PMM: missing Multiboot2 info block\n");
        return -1;
    }
    if (g_pmm.initialized) {
        return 0;
    }

    const uint8_t* info = (const uint8_t*)mbi;
    uint32_t total_size = MB2_INFO_TOTAL_SIZE(info);
    if (total_size < sizeof(mb2_info_t)) {
        debug_print("PMM: invalid Multiboot2 info size\n");
        return -1;
    }
    const uint8_t* info_end = info + total_size;

    const mb2_mmap_tag_t* mmap_tag = NULL;
    uint64_t highest_addr = 0;

    /* Pass 1: locate the mmap tag and find the highest available address. */
    const uint8_t* tag_ptr = info + sizeof(mb2_info_t);
    while (tag_ptr + sizeof(mb2_tag_t) <= info_end) {
        const mb2_tag_t* tag = (const mb2_tag_t*)tag_ptr;
        if (tag->type == MB2_TAG_END || tag->size < sizeof(mb2_tag_t)) {
            break;
        }
        if (tag_ptr + tag->size > info_end) {
            break;
        }

        if (tag->type == MB2_TAG_MMAP) {
            const mb2_mmap_tag_t* mt = (const mb2_mmap_tag_t*)tag_ptr;
            if (mt->entry_size >= sizeof(mb2_mmap_entry_t)) {
                mmap_tag = mt;
                const uint8_t* p = tag_ptr + sizeof(mb2_mmap_tag_t);
                const uint8_t* end = tag_ptr + tag->size;
                while (p + mt->entry_size <= end) {
                    const mb2_mmap_entry_t* entry = (const mb2_mmap_entry_t*)p;
                    if (entry->type == MB2_MEMORY_AVAILABLE && entry->length > 0) {
                        if (entry->length <= ~(uint64_t)0 - entry->base) {
                            uint64_t region_end = entry->base + entry->length;
                            if (region_end > highest_addr) {
                                highest_addr = region_end;
                            }
                        }
                    }
                    p += mt->entry_size;
                }
            }
        }

        const mb2_tag_t* next = mb2_next_tag(tag);
        if ((const uint8_t*)next <= tag_ptr) {
            break;
        }
        tag_ptr = (const uint8_t*)next;
    }

    if (!mmap_tag) {
        debug_print("PMM: no Multiboot2 memory map tag\n");
        return -1;
    }
    if (highest_addr > PMM_MAX_TRACKED_ADDR) {
        highest_addr = PMM_MAX_TRACKED_ADDR;
    }
    if (highest_addr < 0x100000) {
        debug_print("PMM: no usable memory reported\n");
        return -1;
    }

    uint64_t total_frames = highest_addr >> PMM_PAGE_SHIFT;
    uint64_t bitmap_size = (total_frames + 7) / 8;
    uint64_t bitmap_alloc_size = pmm_align_up(bitmap_size, PMM_PAGE_SIZE);

    /* Reserved regions that must not host the bitmap. */
    uint64_t kernel_start = (uint64_t)(uintptr_t)&__kernel_section_start;
    uint64_t kernel_end = (uint64_t)(uintptr_t)&__kernel_section_end;
    uint64_t heap_start = pmm_align_up(kernel_end, PMM_PAGE_SIZE);
    uint64_t heap_size = (uint64_t)PMM_KERNEL_HEAP_PAGES * PMM_PAGE_SIZE;

    pmm_range_t reserved[64];
    int reserved_count = 0;
    pmm_add_reserved(reserved, &reserved_count, 64, kernel_start, kernel_end);
    pmm_add_reserved(reserved, &reserved_count, 64,
                     (uint64_t)(uintptr_t)mbi, (uint64_t)(uintptr_t)mbi + total_size);

    /* Collect boot module ranges (may reside anywhere in RAM, including >4 GiB). */
    tag_ptr = info + sizeof(mb2_info_t);
    while (tag_ptr + sizeof(mb2_tag_t) <= info_end) {
        const mb2_tag_t* tag = (const mb2_tag_t*)tag_ptr;
        if (tag->type == MB2_TAG_END || tag->size < sizeof(mb2_tag_t)) {
            break;
        }
        if (tag_ptr + tag->size > info_end) {
            break;
        }
        if (tag->type == MB2_TAG_MODULE && tag->size >= MB2_MODULE_TAG_MIN_SIZE) {
            const mb2_module_tag_t* mod = (const mb2_module_tag_t*)tag_ptr;
            if (mod->mod_end > mod->mod_start) {
                debug_print("PMM: reserve module ");
                debug_print_hex64((uint64_t)mod->mod_start);
                debug_print("-");
                debug_print_hex64((uint64_t)mod->mod_end);
                debug_print("\n");
                pmm_add_reserved(reserved, &reserved_count, 64,
                                 (uint64_t)mod->mod_start, (uint64_t)mod->mod_end);
            }
        }
        const mb2_tag_t* next = mb2_next_tag(tag);
        if ((const uint8_t*)next <= tag_ptr) {
            break;
        }
        tag_ptr = (const uint8_t*)next;
    }

    /*
     * Place the kernel heap after the kernel image but skip boot modules
     * (GRUB commonly loads modules just after the kernel, inside the range
     * where the heap would otherwise live).
     */
    int heap_moved = 1;
    while (heap_moved) {
        heap_moved = 0;
        for (int i = 0; i < reserved_count; i++) {
            uint64_t r_start = reserved[i].start;
            uint64_t r_end = reserved[i].end;
            if (r_end <= heap_start || r_start >= heap_start + heap_size) {
                continue;
            }
            if (r_end > ~(uint64_t)0 - PMM_PAGE_SIZE) {
                debug_print("PMM: no room for kernel heap\n");
                return -1;
            }
            heap_start = pmm_align_up(r_end, PMM_PAGE_SIZE);
            heap_moved = 1;
            break;
        }
    }
    if (heap_start + heap_size < heap_start) {
        debug_print("PMM: kernel heap range overflow\n");
        return -1;
    }
    pmm_add_reserved(reserved, &reserved_count, 64, heap_start, heap_start + heap_size);

    /* Pass 2: choose a page-aligned spot in available RAM for the bitmap. */
    uint64_t bitmap_addr = 0;
    {
        const uint8_t* p = (const uint8_t*)mmap_tag + sizeof(mb2_mmap_tag_t);
        const uint8_t* end = (const uint8_t*)mmap_tag + mmap_tag->tag.size;
        while (p + mmap_tag->entry_size <= end && bitmap_addr == 0) {
            const mb2_mmap_entry_t* entry = (const mb2_mmap_entry_t*)p;
            p += mmap_tag->entry_size;
            if (entry->type != MB2_MEMORY_AVAILABLE || entry->length == 0) {
                continue;
            }
            if (entry->length > ~(uint64_t)0 - entry->base) {
                continue;
            }
            uint64_t region_start = pmm_align_up(entry->base, PMM_PAGE_SIZE);
            uint64_t region_end = pmm_align_down(entry->base + entry->length, PMM_PAGE_SIZE);
            if (region_start < 0x100000) {
                region_start = 0x100000;
            }
            if (region_end <= region_start || region_end > highest_addr) {
                region_end = pmm_align_down(highest_addr, PMM_PAGE_SIZE);
            }
            if (region_end <= region_start) {
                continue;
            }

            uint64_t cand = region_start;
            while (cand + bitmap_alloc_size <= region_end) {
                uint64_t overlap = pmm_overlap_end(reserved, reserved_count,
                                                    cand, bitmap_alloc_size);
                if (overlap == ~(uint64_t)0) {
                    break;
                }
                if (overlap != 0) {
                    uint64_t next = pmm_align_up(overlap, PMM_PAGE_SIZE);
                    if (next <= cand) {
                        break;
                    }
                    cand = next;
                    continue;
                }
                bitmap_addr = cand;
                break;
            }
        }
    }

    if (bitmap_addr == 0) {
        debug_print("PMM: failed to place bitmap in available RAM\n");
        return -1;
    }

    /* Initialize state and bitmap (all frames used until mmap frees them). */
    g_pmm.bitmap = (uint8_t*)(uintptr_t)bitmap_addr;
    g_pmm.total_frames = total_frames;
    g_pmm.free_frames = 0;
    g_pmm.used_frames = total_frames;
    g_pmm.bitmap_size = bitmap_size;
    g_pmm.highest_addr = highest_addr;
    g_pmm.bitmap_addr = bitmap_addr;
    g_pmm.heap_start = heap_start;
    g_pmm.heap_size = heap_size;
    g_pmm.next_hint = 0;
    g_pmm.initialized = 1;

    memset(g_pmm.bitmap, 0xFF, (size_t)bitmap_size);

    /* Pass 3: free only page-aligned portions of type-1 available ranges. */
    {
        const uint8_t* p = (const uint8_t*)mmap_tag + sizeof(mb2_mmap_tag_t);
        const uint8_t* end = (const uint8_t*)mmap_tag + mmap_tag->tag.size;
        while (p + mmap_tag->entry_size <= end) {
            const mb2_mmap_entry_t* entry = (const mb2_mmap_entry_t*)p;
            p += mmap_tag->entry_size;
            if (entry->type != MB2_MEMORY_AVAILABLE || entry->length == 0) {
                continue;
            }
            if (entry->length > ~(uint64_t)0 - entry->base) {
                continue;
            }
            uint64_t region_start = pmm_align_up(entry->base, PMM_PAGE_SIZE);
            uint64_t region_end = pmm_align_down(entry->base + entry->length, PMM_PAGE_SIZE);
            if (region_end > highest_addr) {
                region_end = pmm_align_down(highest_addr, PMM_PAGE_SIZE);
            }
            if (region_end <= region_start) {
                continue;
            }
            uint64_t start_frame = region_start >> PMM_PAGE_SHIFT;
            uint64_t end_frame = region_end >> PMM_PAGE_SHIFT;
            if (end_frame > total_frames) {
                end_frame = total_frames;
            }
            if (end_frame > start_frame) {
                pmm_mark_range_free64(start_frame, end_frame - start_frame);
            }
        }
    }

    /* Reserve low 1 MiB (BIOS/VGA/EBDA/real-mode areas). */
    pmm_mark_range_used64(0, 0x100000 >> PMM_PAGE_SHIFT);

    /* Reserve kernel image, kernel heap, MB2 info block, modules, bitmap. */
    for (int i = 0; i < reserved_count; i++) {
        pmm_mark_reserved_range(&reserved[i]);
    }
    pmm_range_t bitmap_range;
    bitmap_range.start = pmm_align_down(bitmap_addr, PMM_PAGE_SIZE);
    bitmap_range.end = pmm_align_up(bitmap_addr + bitmap_size, PMM_PAGE_SIZE);
    pmm_mark_reserved_range(&bitmap_range);

    debug_print("PMM: highest_addr=");
    debug_print_hex64(highest_addr);
    debug_print(" total=");
    debug_print_hex64(g_pmm.total_frames);
    debug_print(" free=");
    debug_print_hex64(g_pmm.free_frames);
    debug_print(" used=");
    debug_print_hex64(g_pmm.used_frames);
    debug_print("\n");
    debug_print("PMM: bitmap=");
    debug_print_hex64(bitmap_addr);
    debug_print(" size=");
    debug_print_hex64(bitmap_size);
    debug_print(" heap=");
    debug_print_hex64(heap_start);
    debug_print("-");
    debug_print_hex64(heap_start + heap_size);
    debug_print("\n");

    return 0;
}

void pmm_mark_used64(uint64_t frame) {
    if (!g_pmm.initialized || frame >= g_pmm.total_frames) {
        return;
    }
    if (!pmm_bit_test(frame)) {
        pmm_bit_set_raw(frame);
        g_pmm.used_frames++;
        g_pmm.free_frames--;
    }
}

void pmm_mark_free64(uint64_t frame) {
    if (!g_pmm.initialized || frame >= g_pmm.total_frames) {
        return;
    }
    if (pmm_bit_test(frame)) {
        pmm_bit_clear_raw(frame);
        g_pmm.used_frames--;
        g_pmm.free_frames++;
    }
}

void pmm_mark_range_used64(uint64_t start, uint64_t count) {
    if (!g_pmm.initialized || count == 0) {
        return;
    }
    if (start >= g_pmm.total_frames) {
        return;
    }
    if (count > g_pmm.total_frames - start) {
        count = g_pmm.total_frames - start;
    }
    for (uint64_t i = 0; i < count; i++) {
        pmm_mark_used64(start + i);
    }
}

void pmm_mark_range_free64(uint64_t start, uint64_t count) {
    if (!g_pmm.initialized || count == 0) {
        return;
    }
    if (start >= g_pmm.total_frames) {
        return;
    }
    if (count > g_pmm.total_frames - start) {
        count = g_pmm.total_frames - start;
    }
    for (uint64_t i = 0; i < count; i++) {
        pmm_mark_free64(start + i);
    }
}

uint64_t pmm_alloc_frame64(void) {
    if (!g_pmm.initialized || g_pmm.free_frames == 0) {
        return PMM_NO_FRAME;
    }

    uint64_t start = g_pmm.next_hint;
    if (start >= g_pmm.total_frames) {
        start = 0;
    }

    for (uint64_t pass = 0; pass < 2; pass++) {
        uint64_t begin = (pass == 0) ? start : 0;
        uint64_t finish = (pass == 0) ? g_pmm.total_frames : start;
        for (uint64_t i = begin; i < finish; i++) {
            if (!pmm_bit_test(i)) {
                pmm_bit_set_raw(i);
                g_pmm.used_frames++;
                g_pmm.free_frames--;
                g_pmm.next_hint = i + 1;
                return i;
            }
        }
    }
    return PMM_NO_FRAME;
}

uint64_t pmm_alloc_frames64(uint64_t count) {
    if (!g_pmm.initialized || count == 0 || g_pmm.free_frames < count) {
        return PMM_NO_FRAME;
    }

    uint64_t run_start = 0;
    uint64_t run_len = 0;
    for (uint64_t i = 0; i < g_pmm.total_frames; i++) {
        if (!pmm_bit_test(i)) {
            if (run_len == 0) {
                run_start = i;
            }
            run_len++;
            if (run_len == count) {
                for (uint64_t j = 0; j < count; j++) {
                    pmm_bit_set_raw(run_start + j);
                }
                g_pmm.used_frames += count;
                g_pmm.free_frames -= count;
                g_pmm.next_hint = run_start + count;
                return run_start;
            }
        } else {
            run_len = 0;
        }
    }
    return PMM_NO_FRAME;
}

void pmm_free_frame64(uint64_t frame) {
    pmm_mark_free64(frame);
}

void pmm_free_frames64(uint64_t start, uint64_t count) {
    pmm_mark_range_free64(start, count);
}

int pmm_is_frame_free64(uint64_t frame) {
    if (!g_pmm.initialized || frame >= g_pmm.total_frames) {
        return 0;
    }
    return !pmm_bit_test(frame);
}

void pmm_get_stats(pmm_stats_t* stats) {
    if (!stats) {
        return;
    }
    stats->total_frames = g_pmm.total_frames;
    stats->free_frames = g_pmm.free_frames;
    stats->used_frames = g_pmm.used_frames;
    stats->reserved_frames = g_pmm.used_frames;
    stats->total_memory = (g_pmm.total_frames * PMM_PAGE_SIZE) / 1024;
    stats->free_memory = (g_pmm.free_frames * PMM_PAGE_SIZE) / 1024;
    stats->highest_addr = g_pmm.highest_addr;
    stats->bitmap_addr = g_pmm.bitmap_addr;
    stats->bitmap_size = g_pmm.bitmap_size;
    stats->initialized = g_pmm.initialized;
}

void pmm_dump(void) {
    debug_print("\n=== Physical Memory Manager ===\n");
    debug_print("Highest addr: ");
    debug_print_hex64(g_pmm.highest_addr);
    debug_print("\nTotal frames: ");
    debug_print_hex64(g_pmm.total_frames);
    debug_print("\nFree frames: ");
    debug_print_hex64(g_pmm.free_frames);
    debug_print("\nUsed frames: ");
    debug_print_hex64(g_pmm.used_frames);
    debug_print("\nBitmap: ");
    debug_print_hex64(g_pmm.bitmap_addr);
    debug_print(" (");
    debug_print_hex64(g_pmm.bitmap_size);
    debug_print(" bytes)\n");
    debug_print("================================\n");
}

uint64_t pmm_get_free_frames64(uint64_t* frames, uint64_t count) {
    if (!frames || count == 0) {
        return 0;
    }
    uint64_t found = 0;
    for (uint64_t i = 0; i < g_pmm.total_frames && found < count; i++) {
        if (!pmm_bit_test(i)) {
            frames[found++] = i;
        }
    }
    return found;
}

uint64_t pmm_get_heap_start(void) {
    return g_pmm.heap_start;
}

uint64_t pmm_get_heap_size(void) {
    return g_pmm.heap_size;
}

int pmm_selftest(void) {
    if (!g_pmm.initialized) {
        debug_print("PMM_SELFTEST_FAIL not_initialized\n");
        return -1;
    }

    uint64_t baseline = g_pmm.free_frames;
    uint64_t frame = pmm_alloc_frame64();
    if (frame == PMM_NO_FRAME || frame >= g_pmm.total_frames) {
        debug_print("PMM_SELFTEST_FAIL no_frame\n");
        return -1;
    }
    if (pmm_is_frame_free64(frame)) {
        debug_print("PMM_SELFTEST_FAIL allocated_frame_still_free\n");
        return -1;
    }
    if (g_pmm.free_frames != baseline - 1) {
        debug_print("PMM_SELFTEST_FAIL alloc_accounting\n");
        return -1;
    }

    uint64_t phys = PMM_FRAME_TO_ADDR(frame);
    if (phys != (frame << PMM_PAGE_SHIFT) || (phys & (PMM_PAGE_SIZE - 1)) != 0) {
        debug_print("PMM_SELFTEST_FAIL phys_math\n");
        return -1;
    }

    /* Exercise the physical frame when it is identity-mapped by the bootloader. */
    if (phys < 0x100000000ULL) {
        volatile uint64_t* p = (volatile uint64_t*)(uintptr_t)phys;
        uint64_t pattern = 0x5A5AA5A55A5AA5A5ULL;
        *p = pattern;
        if (*p != pattern) {
            debug_print("PMM_SELFTEST_FAIL phys_rw\n");
            return -1;
        }
        *p = 0;
    }

    pmm_free_frame64(frame);
    if (!pmm_is_frame_free64(frame)) {
        debug_print("PMM_SELFTEST_FAIL free_bit\n");
        return -1;
    }
    if (g_pmm.free_frames != baseline) {
        debug_print("PMM_SELFTEST_FAIL free_accounting\n");
        return -1;
    }
    debug_print("PMM_SELFTEST_ALLOC_OK frame=");
    debug_print_hex64(frame);
    debug_print(" phys=");
    debug_print_hex64(phys);
    debug_print("\n");

    /* Probe allocator accounting for a frame above 4 GiB when present. */
    uint64_t high_start = (1ULL << 32) >> PMM_PAGE_SHIFT;
    uint64_t high_frame = PMM_NO_FRAME;
    for (uint64_t f = high_start; f < g_pmm.total_frames; f++) {
        if (!pmm_bit_test(f)) {
            high_frame = f;
            break;
        }
    }
    if (high_frame != PMM_NO_FRAME) {
        uint64_t before = g_pmm.free_frames;
        pmm_mark_used64(high_frame);
        if (pmm_is_frame_free64(high_frame) || g_pmm.free_frames != before - 1) {
            debug_print("PMM_SELFTEST_FAIL high_mark_used\n");
            return -1;
        }
        pmm_mark_free64(high_frame);
        if (!pmm_is_frame_free64(high_frame) || g_pmm.free_frames != before) {
            debug_print("PMM_SELFTEST_FAIL high_mark_free\n");
            return -1;
        }
        debug_print("PMM_HIGH_OK frame=");
        debug_print_hex64(high_frame);
        debug_print(" phys=");
        debug_print_hex64(PMM_FRAME_TO_ADDR(high_frame));
        debug_print("\n");
    } else {
        debug_print("PMM_HIGH_SKIP no_free_frame_above_4GiB\n");
    }

    return 0;
}
