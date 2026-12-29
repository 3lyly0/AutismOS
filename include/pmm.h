#ifndef PMM_H
#define PMM_H

#include <stdint.h>
#include <stddef.h>

/**
 * Physical Memory Manager
 *
 * Authoritative 64-bit physical frame allocator.  Initialized from the
 * Multiboot2 memory map (type 6) and tracks every 4 KiB frame with a bitmap.
 */

/* Page/frame size - 4KB */
#define PMM_PAGE_SIZE      4096
#define PMM_PAGE_SHIFT     12

/* Returned by allocations when no frame is available. */
#define PMM_NO_FRAME       (~(uint64_t)0)

/* Kernel heap reserved immediately after the kernel image. */
#define PMM_KERNEL_HEAP_PAGES 256

/* Convert between byte address and 64-bit frame number. */
#define PMM_ADDR_TO_FRAME(addr)  (((uint64_t)(addr)) >> PMM_PAGE_SHIFT)
#define PMM_FRAME_TO_ADDR(frame) (((uint64_t)(frame)) << PMM_PAGE_SHIFT)

/* Memory region types */
typedef enum {
    PMM_REGION_FREE = 0,      /* Available for allocation */
    PMM_REGION_USED = 1,      /* In use by kernel/hardware */
    PMM_REGION_RESERVED = 2,  /* Reserved (BIOS, hardware) */
    PMM_REGION_KERNEL = 3     /* Kernel code/data */
} pmm_region_type_t;

/* Memory region descriptor */
typedef struct {
    uint64_t base;            /* Base address */
    uint64_t length;          /* Length in bytes */
    pmm_region_type_t type;   /* Region type */
} pmm_region_t;

/* PMM statistics (all frame counts/addresses are 64-bit safe). */
typedef struct {
    uint64_t total_frames;    /* Total number of tracked frames */
    uint64_t free_frames;     /* Number of free frames */
    uint64_t used_frames;     /* Number of used/reserved frames */
    uint64_t reserved_frames; /* Unavailable frames (same as used) */
    uint64_t total_memory;    /* Total tracked memory in KiB */
    uint64_t free_memory;     /* Free memory in KiB */
    uint64_t highest_addr;    /* Highest available physical address end */
    uint64_t bitmap_addr;     /* Physical address of the bitmap */
    uint64_t bitmap_size;     /* Bitmap size in bytes */
    uint8_t initialized;      /* Is PMM initialized? */
} pmm_stats_t;

/* ============== Public API ============== */

/**
 * Initialize the PMM from a Multiboot2 information block.
 *
 * Parses the MB2 memory map (type 6), frees only type-1 available ranges,
 * keeps low 1 MiB / reserved / ACPI / MMIO ranges used, places the bitmap
 * in a reserved available RAM region, and reserves the kernel image,
 * kernel heap, MB2 info block, boot modules, and the bitmap itself.
 *
 * @param mbi   Multiboot2 information block pointer
 * @return      0 on success, -1 on failure
 */
int pmm_init_mb2(const void *mbi);

/** Mark a physical frame as used. */
void pmm_mark_used64(uint64_t frame);

/** Mark a physical frame as free. */
void pmm_mark_free64(uint64_t frame);

/** Mark a range of frames as used. */
void pmm_mark_range_used64(uint64_t start, uint64_t count);

/** Mark a range of frames as free. */
void pmm_mark_range_free64(uint64_t start, uint64_t count);

/**
 * Allocate a single physical frame.
 *
 * @return Physical frame number, or PMM_NO_FRAME if none available.
 */
uint64_t pmm_alloc_frame64(void);

/**
 * Allocate contiguous physical frames.
 *
 * @param count Number of frames to allocate
 * @return Starting frame number, or PMM_NO_FRAME if not available.
 */
uint64_t pmm_alloc_frames64(uint64_t count);

/** Free a single physical frame. */
void pmm_free_frame64(uint64_t frame);

/** Free contiguous physical frames. */
void pmm_free_frames64(uint64_t start, uint64_t count);

/** Check if a frame is free (1 = free, 0 = used/out of range). */
int pmm_is_frame_free64(uint64_t frame);

/** Get PMM statistics. */
void pmm_get_stats(pmm_stats_t *stats);

/** Dump PMM state using 64-bit values to serial. */
void pmm_dump(void);

/** Get the first N free frames (64-bit frame numbers). */
uint64_t pmm_get_free_frames64(uint64_t *frames, uint64_t count);

/** Kernel heap region reserved by the PMM (physical identity address). */
uint64_t pmm_get_heap_start(void);
uint64_t pmm_get_heap_size(void);

/**
 * Gated verification helper: allocates/frees a frame, validates bitmap
 * accounting, and exercises a frame above 4 GiB when high RAM exists.
 * Returns 0 on success, -1 on failure.
 */
int pmm_selftest(void);

/* Backward-compatible aliases; all use the 64-bit implementation. */
static inline uint64_t pmm_alloc_frame(void) { return pmm_alloc_frame64(); }
static inline uint64_t pmm_alloc_frames(uint64_t count) { return pmm_alloc_frames64(count); }
static inline void pmm_free_frame(uint64_t frame) { pmm_free_frame64(frame); }
static inline void pmm_free_frames(uint64_t start, uint64_t count) { pmm_free_frames64(start, count); }
static inline void pmm_mark_used(uint64_t frame) { pmm_mark_used64(frame); }
static inline void pmm_mark_free(uint64_t frame) { pmm_mark_free64(frame); }
static inline void pmm_mark_range_used(uint64_t start, uint64_t count) { pmm_mark_range_used64(start, count); }
static inline void pmm_mark_range_free(uint64_t start, uint64_t count) { pmm_mark_range_free64(start, count); }
static inline int pmm_is_frame_free(uint64_t frame) { return pmm_is_frame_free64(frame); }
static inline uint64_t pmm_get_free_frames(uint64_t *frames, uint64_t count) {
    return pmm_get_free_frames64(frames, count);
}

#endif /* PMM_H */
