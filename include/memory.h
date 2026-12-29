#ifndef MEMORY_H
#define MEMORY_H

#include <stddef.h>
#include <stdint.h>
#include "multiboot.h"
#include "kheap.h"

// Page directory type (opaque pointer)
typedef struct page_directory page_directory_t;

void memory_init(multiboot_info_t *mbi);
void *allocate_page(void);
void free_page(void *ptr);

void paging_init(void);
void paging_enable(void);

// Page directory management for processes
page_directory_t* create_page_directory(void);
void switch_page_directory(page_directory_t* dir);
page_directory_t* get_kernel_page_directory(void);
void map_page_in_directory(page_directory_t* dir, uint32_t virt_addr, uint32_t phys_addr, uint32_t flags);
void map_page(uint32_t virt_addr, uint32_t phys_addr, uint32_t flags);
void unmap_page(uint32_t virt_addr);
uint32_t get_physical_addr(uint32_t virt_addr);

// Memory info functions
uint32_t memory_get_end(void);
int memory_is_initialized(void);

// Multiboot2 (UEFI) boot path
void memory_init_mb2(uint32_t mbi_addr);
uint32_t get_pte(uint32_t virt_addr);

// Page entry flags (shared with the defines in memory.c)
#ifndef PAGE_PRESENT
#define PAGE_PRESENT 0x1
#endif
#ifndef PAGE_WRITE
#define PAGE_WRITE 0x2
#endif

#endif
