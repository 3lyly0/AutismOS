#ifndef VMM_H
#define VMM_H

#include <stdint.h>
#include <stddef.h>
#include "memory.h"

/**
 * Virtual Memory Manager
 *
 * Thin 64-bit compatibility layer over the authoritative paging
 * implementation in memory.c.  Page-directory allocation, mapping,
 * unmapping, and translation all delegate to memory.c; this module adds
 * VMA bookkeeping and VMM statistics.
 */

/* Page sizes */
#define VMM_PAGE_SIZE       4096ULL
#define VMM_PAGE_SHIFT      12
#define VMM_PAGE_MASK       (~(VMM_PAGE_SIZE - 1))

/* 4-level paging indices */
#define VMM_PML4_INDEX(addr) (((uint64_t)(addr) >> 39) & 0x1FF)
#define VMM_DIR_INDEX(addr)  (((uint64_t)(addr) >> 30) & 0x1FF)
#define VMM_PAGE_DIR_INDEX(addr) (((uint64_t)(addr) >> 21) & 0x1FF)
#define VMM_TABLE_INDEX(addr) (((uint64_t)(addr) >> 12) & 0x1FF)
#define VMM_OFFSET(addr)     ((uint64_t)(addr) & 0xFFF)

/* Page table entry flags (aliases of the memory.h flags). */
#define VMM_FLAG_PRESENT    PAGE_PRESENT
#define VMM_FLAG_WRITABLE   PAGE_WRITE
#define VMM_FLAG_USER       PAGE_USER
#define VMM_FLAG_WRITETHRU  PAGE_PWT
#define VMM_FLAG_CACHE_DIS  PAGE_PCD
#define VMM_FLAG_ACCESSED   PAGE_ACCESSED
#define VMM_FLAG_DIRTY      PAGE_DIRTY
#define VMM_FLAG_4MB        PAGE_HUGE
#define VMM_FLAG_GLOBAL     PAGE_GLOBAL
#define VMM_FLAG_COW        0x200ULL   /* Custom: copy-on-write (software) */

/* Default protection flags */
#define VMM_PROT_NONE       0
#define VMM_PROT_READ       VMM_FLAG_PRESENT
#define VMM_PROT_WRITE      (VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE)
#define VMM_PROT_EXEC       VMM_FLAG_PRESENT
#define VMM_PROT_USER       (VMM_FLAG_PRESENT | VMM_FLAG_USER)
#define VMM_PROT_RWX        (VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER)

/* Virtual memory area types */
typedef enum {
    VMA_TYPE_FREE = 0,
    VMA_TYPE_CODE,
    VMA_TYPE_DATA,
    VMA_TYPE_STACK,
    VMA_TYPE_HEAP,
    VMA_TYPE_MMAP,
    VMA_TYPE_SHARED
} vma_type_t;

/* Virtual Memory Area structure */
typedef struct vma {
    uint64_t start;
    uint64_t end;
    uint64_t flags;
    vma_type_t type;
    struct vma* next;
} vma_t;

/* VMM statistics */
typedef struct {
    uint64_t total_pages;
    uint64_t user_pages;
    uint64_t kernel_pages;
    uint64_t vma_count;
    uint8_t initialized;
} vmm_stats_t;

/* ============== Public API (delegates to memory.c) ============== */

int vmm_init(void);
page_directory_t* vmm_create_directory(void);
void vmm_destroy_directory(page_directory_t* dir);
void vmm_switch_directory(page_directory_t* dir);
page_directory_t* vmm_get_current_directory(void);

int vmm_map_page(page_directory_t* dir, uint64_t virt, uint64_t phys, uint64_t flags);
void vmm_unmap_page(page_directory_t* dir, uint64_t virt);
int vmm_get_physical(page_directory_t* dir, uint64_t virt, uint64_t* phys_out);
int vmm_is_mapped(page_directory_t* dir, uint64_t virt);
int vmm_alloc_page(page_directory_t* dir, uint64_t virt, uint64_t flags);
int vmm_alloc_pages(page_directory_t* dir, uint64_t virt, uint64_t count, uint64_t flags);
void vmm_free_pages(page_directory_t* dir, uint64_t virt, uint64_t count);

/* ============== VMA Management ============== */
vma_t* vmm_create_vma(page_directory_t* dir, uint64_t start, uint64_t size,
                      uint64_t flags, vma_type_t type);
uint64_t vmm_find_free_region(page_directory_t* dir, uint64_t size, uint64_t hint);
void vmm_dump(void);
void vmm_get_stats(vmm_stats_t* stats);

#endif /* VMM_H */
