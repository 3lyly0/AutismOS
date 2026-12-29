#ifndef MEMORY_H
#define MEMORY_H

#include <stddef.h>
#include <stdint.h>
#include "multiboot.h"
#include "kheap.h"

/* Page directory type (opaque; owned by memory.c). */
typedef struct page_directory page_directory_t;

/* Page-table entry flags (64-bit). */
#ifndef PAGE_PRESENT
#define PAGE_PRESENT       0x001ULL
#endif
#ifndef PAGE_WRITE
#define PAGE_WRITE         0x002ULL
#endif
#ifndef PAGE_USER
#define PAGE_USER          0x004ULL
#endif
#ifndef PAGE_PWT
#define PAGE_PWT           0x008ULL
#endif
#ifndef PAGE_PCD
#define PAGE_PCD           0x010ULL
#endif
#ifndef PAGE_ACCESSED
#define PAGE_ACCESSED      0x020ULL
#endif
#ifndef PAGE_DIRTY
#define PAGE_DIRTY         0x040ULL
#endif
#ifndef PAGE_HUGE
#define PAGE_HUGE          0x080ULL
#endif
#ifndef PAGE_GLOBAL
#define PAGE_GLOBAL        0x100ULL
#endif
#ifndef PAGE_NX
#define PAGE_NX            (1ULL << 63)
#endif

void memory_init(multiboot_info_t *mbi);
void *allocate_page(void);
void free_page(void *ptr);

/* Build/enable the 64-bit kernel page tables from the Multiboot2 info block. */
void paging_init(const void *mb2_info);
void paging_enable(void);

/* Page directory management for processes. */
page_directory_t* create_page_directory(void);
void switch_page_directory(page_directory_t* dir);
page_directory_t* get_kernel_page_directory(void);
int map_page_in_directory(page_directory_t* dir, uint64_t virt_addr,
                          uint64_t phys_addr, uint64_t flags);
int map_page(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags);
void unmap_page(uint64_t virt_addr);
int unmap_page_in_directory(page_directory_t* dir, uint64_t virt_addr);
uint64_t get_physical_addr(uint64_t virt_addr);
uint64_t virt_to_phys(uint64_t virt_addr);
uint64_t virt_to_phys_in_directory(page_directory_t* dir, uint64_t virt_addr);

/*
 * Explicitly identity-map MMIO (PCD|PWT, uncached) with 4 KiB pages.
 * Splits any existing 2 MiB identity page covering the range.
 * Returns the page-aligned base address, or 0 on failure.
 */
uint64_t mmio_map_phys(uint64_t phys, uint64_t size, uint64_t flags);

/* Memory info functions. */
uint64_t memory_get_end(void);
int memory_is_initialized(void);

/* Multiboot2 (UEFI/BIOS) boot path. */
void memory_init_mb2(void *mbi);
uint64_t get_pte(uint64_t virt_addr);

#endif
