#include "memory.h"
#include "types.h"
#include "string.h"
#include "video.h"
#include "io_ports.h"
#include "kernel.h"
#include "multiboot.h"
#include "multiboot2.h"
#include "pmm.h"


#define PAGE_SIZE 4096
/* Bootstrap 4 MiB identity map retained until Step 1.9 replaces it. */
#define LEGACY_PAGING_SIZE 0x400000

#define PAGE_DIRECTORY_SIZE 1024
#define PAGE_TABLE_SIZE 1024

#define PAGE_PRESENT    0x1
#define PAGE_WRITE      0x2
#define PAGE_USER       0x4

// Page directory structure (legacy 32-bit bootstrap tables until Step 1.9)
struct page_directory {
    uint32_t entries[PAGE_DIRECTORY_SIZE];
    uint32_t* tables[PAGE_DIRECTORY_SIZE];  // Physical addresses of page tables
} __attribute__((aligned(4096)));

typedef struct page_directory page_directory_t;

static page_directory_t kernel_page_directory __attribute__((aligned(4096)));

/* Spare 4KB-aligned page tables for runtime mappings (framebuffer etc.).
 * The CPU requires page tables to be 4KB-aligned; kmalloc() does not
 * guarantee that, so we keep a dedicated aligned pool instead. */
#define MAX_EXTRA_PAGE_TABLES 16
static uint32_t g_extra_page_tables[MAX_EXTRA_PAGE_TABLES][PAGE_TABLE_SIZE] __attribute__((aligned(4096)));
static int g_extra_table_count = 0;
uint32_t first_page_table[PAGE_TABLE_SIZE] __attribute__((aligned(4096)));

static uint8_t memory_initialized = 0;
static uint8_t paging_initialized = 0;

/* Physical frame allocation is delegated to the authoritative 64-bit PMM. */
void *allocate_page(void) {
    uint64_t frame = pmm_alloc_frame64();
    if (frame == PMM_NO_FRAME) {
        debug_print("ERROR: No free physical frames available - OOM\n");
        return NULL;
    }
    return (void *)(uintptr_t)PMM_FRAME_TO_ADDR(frame);
}

void free_page(void *ptr) {
    if (!ptr) {
        return;
    }
    uint64_t frame = PMM_ADDR_TO_FRAME((uint64_t)(uintptr_t)ptr);
    pmm_free_frame64(frame);
}

void paging_init() {
    debug_print("Initializing paging...\n");
    
    debug_print("Page directory at: ");
    debug_print_hex64((uintptr_t)&kernel_page_directory);
    debug_print("\n");
    debug_print("Page table at: ");
    debug_print_hex64((uintptr_t)first_page_table);
    debug_print("\n");
    
    memset(&kernel_page_directory, 0, sizeof(kernel_page_directory));
    memset(first_page_table, 0, sizeof(first_page_table));
    
    // Map enough memory for the heap and kernel code
    // The heap is limited to MEMORY_SIZE, so we need to map at least that much
    uint32_t pages_to_map = LEGACY_PAGING_SIZE / PAGE_SIZE;
    
    // Can't map more than one page table can handle (1024 entries = 4MB)
    if (pages_to_map > PAGE_TABLE_SIZE) {
        pages_to_map = PAGE_TABLE_SIZE;
    }
    
    debug_print("Mapping ");
    debug_print_hex(pages_to_map);
    debug_print(" pages\n");
    
    for (uint32_t i = 0; i < pages_to_map; i++) {
        uintptr_t phys_addr = (uintptr_t)i * PAGE_SIZE;
        first_page_table[i] = (uint32_t)phys_addr | PAGE_PRESENT | PAGE_WRITE;
    }
    
    kernel_page_directory.entries[0] = (uint32_t)(uintptr_t)first_page_table | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    kernel_page_directory.tables[0] = first_page_table;
    
    paging_initialized = 1;
    debug_print("Paging structures initialized\n");
}

void paging_enable() {
    if (!paging_initialized) {
        kernel_panic("Attempted to enable paging before initialization");
    }
    
    debug_print("Enabling paging...\n");
    
    uintptr_t cr3 = (uintptr_t)&kernel_page_directory;
    uint64_t cr0;
    asm volatile(
        "mov %1, %%cr3\n\t"
        "mov %%cr0, %0\n\t"
        "btsq $31, %0\n\t"
        "mov %0, %%cr0\n\t"
        : "=&r"(cr0)
        : "r"(cr3)
        : "memory"
    );
    (void)cr0;
    
    debug_print("Paging enabled successfully\n");
}

// Get kernel page directory
page_directory_t* get_kernel_page_directory(void) {
    return &kernel_page_directory;
}

// Create a new page directory for a process
page_directory_t* create_page_directory(void) {
    // Allocate page directory structure
    // Note: kmalloc is provided by kheap.c
    extern void* kmalloc(size_t size);
    page_directory_t* dir = (page_directory_t*)kmalloc(sizeof(page_directory_t));
    if (!dir) {
        debug_print("ERROR: Failed to allocate page directory\n");
        return NULL;
    }
    
    debug_print("Creating page directory at ");
    debug_print_hex64((uintptr_t)dir);
    debug_print("\n");
    
    memset(dir, 0, sizeof(page_directory_t));
    
    // Copy kernel mappings from the kernel page directory
    // This ensures kernel code is accessible from all processes
    // Important: Only copy the entries (which contain physical addresses),
    // NOT the virtual pointers in tables[]
    int entries_copied = 0;
    for (int dir_index = 0; dir_index < PAGE_DIRECTORY_SIZE; dir_index++) {
        if (kernel_page_directory.entries[dir_index] != 0) {
            // Copy kernel page directory entries (these contain physical addresses)
            dir->entries[dir_index] = kernel_page_directory.entries[dir_index];
            // Extract the physical address from the entry and get its virtual pointer
            uint32_t phys_addr = kernel_page_directory.entries[dir_index] & 0xFFFFF000;
            dir->tables[dir_index] = (uint32_t*)(uintptr_t)phys_addr;
            entries_copied++;
        }
    }
    
    debug_print("Copied ");
    debug_print_hex(entries_copied);
    debug_print(" page directory entries\n");
    
    return dir;
}

// Switch to a different page directory
void switch_page_directory(page_directory_t* dir) {
    if (!dir) {
        kernel_panic("Attempted to switch to NULL page directory");
    }
    
    // Get physical address of the page directory
    // With identity paging (virt=phys), cast pointer to physical address
    uintptr_t phys_addr = (uintptr_t)dir;
    
    // Load the physical address into CR3
    asm volatile(
        "mov %0, %%cr3\n"
        :
        : "r" (phys_addr)
        : "memory"
    );
}

// Map a page in a specific directory
void map_page_in_directory(page_directory_t* dir, uint32_t virt_addr, uint32_t phys_addr, uint32_t flags) {
    if (!dir) {
        kernel_panic("Attempted to map page in NULL directory");
    }
    
    uint32_t dir_index = virt_addr / (PAGE_SIZE * PAGE_TABLE_SIZE);
    uint32_t table_index = (virt_addr / PAGE_SIZE) % PAGE_TABLE_SIZE;
    
    // Check if page table exists
    // Invariant: dir->tables[dir_index] and dir->entries[dir_index] should be consistent
    // Either both NULL/zero or both set
    if (dir->tables[dir_index] == NULL) {
        // Verify consistency - entry should also be empty
        if (dir->entries[dir_index] != 0) {
            kernel_panic("Page directory inconsistent: entry set but table NULL");
        }
        
        // Allocate a new page table from a static pool.
        // Page tables MUST be 4KB-aligned (the CPU indexes them by page
        // number), and kmalloc() does not guarantee alignment.
        if (g_extra_table_count >= MAX_EXTRA_PAGE_TABLES) {
            kernel_panic("Out of spare page tables");
        }
        uint32_t* new_table = g_extra_page_tables[g_extra_table_count++];
        memset(new_table, 0, PAGE_TABLE_SIZE * sizeof(uint32_t));
        memset(new_table, 0, PAGE_TABLE_SIZE * sizeof(uint32_t));
        
        // Update directory entry
        dir->entries[dir_index] = (uint32_t)(uintptr_t)new_table | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        dir->tables[dir_index] = new_table;
    }
    
    // Map the page in the table
    dir->tables[dir_index][table_index] = phys_addr | flags;
}

// Get the detected memory end address (64-bit safe)
uint64_t memory_get_end(void) {
    pmm_stats_t stats;
    pmm_get_stats(&stats);
    return stats.highest_addr;
}

// Debug: read back a page table entry from the kernel directory
uint32_t get_pte(uint32_t virt_addr) {
    uint32_t dir_index = virt_addr / (PAGE_SIZE * PAGE_TABLE_SIZE);
    uint32_t table_index = (virt_addr / PAGE_SIZE) % PAGE_TABLE_SIZE;
    if (!kernel_page_directory.tables[dir_index]) {
        return 0;
    }
    return kernel_page_directory.tables[dir_index][table_index];
}

// Check if memory is initialized
int memory_is_initialized(void) {
    return memory_initialized;
}

/* Common post-PMM initialization: hand the reserved kernel heap to kheap. */
static void memory_init_finalize(void) {
    uint64_t heap_start = pmm_get_heap_start();
    uint64_t heap_size = pmm_get_heap_size();

    kheap_init((void *)(uintptr_t)heap_start, (size_t)heap_size);

    debug_print("Memory initialized\n");
    debug_print("Kernel heap: ");
    debug_print_hex64(heap_start);
    debug_print(" - ");
    debug_print_hex64(heap_start + heap_size);
    debug_print("\n");

    memory_initialized = 1;
}

/* Legacy Multiboot1 boot path is no longer supported (boot is MB2-only). */
void memory_init(multiboot_info_t *mbi) {
    (void)mbi;
    kernel_panic("Legacy Multiboot1 boot is not supported; use Multiboot2");
}

/* ---------------------------------------------------------------
   Multiboot2 (BIOS + UEFI boot path). The PMM owns memory-map parsing,
   frame accounting, and reservation of kernel/heap/MB2/modules/bitmap.
   --------------------------------------------------------------- */
void memory_init_mb2(void *mbi) {
    if (pmm_init_mb2(mbi) != 0) {
        kernel_panic("Physical memory manager initialization failed");
    }
    memory_init_finalize();
}

void map_page(uint32_t virt_addr, uint32_t phys_addr, uint32_t flags) {
    map_page_in_directory(&kernel_page_directory, virt_addr, phys_addr, flags);
}

void unmap_page(uint32_t virt_addr) {
    uint32_t dir_index = virt_addr / (PAGE_SIZE * PAGE_TABLE_SIZE);
    uint32_t table_index = (virt_addr / PAGE_SIZE) % PAGE_TABLE_SIZE;
    if (kernel_page_directory.tables[dir_index]) {
        kernel_page_directory.tables[dir_index][table_index] = 0;
        asm volatile("invlpg (%0)" : : "r"(virt_addr) : "memory");
    }
}

uint32_t get_physical_addr(uint32_t virt_addr) {
    uint32_t dir_index = virt_addr / (PAGE_SIZE * PAGE_TABLE_SIZE);
    uint32_t table_index = (virt_addr / PAGE_SIZE) % PAGE_TABLE_SIZE;
    if (!kernel_page_directory.tables[dir_index]) {
        return 0;
    }
    uint32_t entry = kernel_page_directory.tables[dir_index][table_index];
    if (!(entry & PAGE_PRESENT)) {
        return 0;
    }
    return (entry & 0xFFFFF000) | (virt_addr & 0xFFF);
}
