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
#define MEMORY_SIZE 0x400000  // 4MB - limited by single page table (1024 entries * 4KB)
#define BITMAP_SIZE (MEMORY_SIZE / PAGE_SIZE / 8)
#define TOTAL_PAGES (MEMORY_SIZE / PAGE_SIZE)

#define PAGE_DIRECTORY_SIZE 1024
#define PAGE_TABLE_SIZE 1024

#define PAGE_PRESENT    0x1
#define PAGE_WRITE      0x2
#define PAGE_USER       0x4

// Page directory structure
struct page_directory {
    uint32_t entries[PAGE_DIRECTORY_SIZE];
    uint32_t* tables[PAGE_DIRECTORY_SIZE];  // Physical addresses of page tables
} __attribute__((aligned(4096)));

typedef struct page_directory page_directory_t;

static uint8_t memory_bitmap[BITMAP_SIZE];
static page_directory_t kernel_page_directory __attribute__((aligned(4096)));

/* Spare 4KB-aligned page tables for runtime mappings (framebuffer etc.).
 * The CPU requires page tables to be 4KB-aligned; kmalloc() does not
 * guarantee that, so we keep a dedicated aligned pool instead. */
#define MAX_EXTRA_PAGE_TABLES 16
static uint32_t g_extra_page_tables[MAX_EXTRA_PAGE_TABLES][PAGE_TABLE_SIZE] __attribute__((aligned(4096)));
static int g_extra_table_count = 0;
uint32_t first_page_table[PAGE_TABLE_SIZE] __attribute__((aligned(4096)));

static uint32_t memory_end = 0;
static uint8_t memory_initialized = 0;
static uint8_t paging_initialized = 0;


void multiboot_parse_memory_map(const multiboot_info_t *mbi) {
    if (!(mbi->flags & (1 << 6))) {
        debug_print("Memory map not available from bootloader\n");
        return;
    }

    debug_print("\n=== Memory Map ===\n");
    
    uintptr_t mmap_addr = (uintptr_t)mbi->mmap_addr;
    uintptr_t mmap_end_addr = mmap_addr + mbi->mmap_length;
    multiboot_mmap_entry_t *mmap = (multiboot_mmap_entry_t *)mmap_addr;
    
    while ((uintptr_t)mmap < mmap_end_addr) {
        debug_print("Base: 0x");
        debug_print_hex64(mmap->base_addr);
        debug_print(" Length: 0x");
        debug_print_hex64(mmap->length);
        debug_print(" Type: ");
        
        if (mmap->type == MULTIBOOT_MEMORY_AVAILABLE) {
            debug_print("Available\n");
            uint64 end = mmap->base_addr + mmap->length;
            if (end > memory_end && end < 0x100000000ULL) {
                memory_end = (uint32_t)end;
            }
        } else {
            debug_print("Reserved\n");
        }
        
        mmap = (multiboot_mmap_entry_t *)((uintptr_t)mmap + mmap->size + sizeof(mmap->size));
    }
    
    debug_print("Detected memory end: 0x");
    debug_print_hex64(memory_end);
    debug_print("\n");
    debug_print("Kernel start: 0x");
    debug_print_hex64((uintptr_t)&__kernel_section_start);
    debug_print("\n");
    debug_print("Kernel end: 0x");
    debug_print_hex64((uintptr_t)&__kernel_section_end);
    debug_print("\n\n");
}

int is_page_used(size_t page) {
    return memory_bitmap[page / 8] & (1 << (page % 8));
}

int no_free_pages() {
    for (int i = 0; i < TOTAL_PAGES; i++) {
        if (!is_page_used(i)) {
            return 0;
        }
    }
    return 1;
}

void set_page_used(size_t page) {
    memory_bitmap[page / 8] |= (1 << (page % 8));
}

void set_page_free(size_t page) {
    memory_bitmap[page / 8] &= ~(1 << (page % 8));
}

void *get_free_page() {
    for (int i = 1; i < TOTAL_PAGES; i++) {
        if (!is_page_used(i)) {
            set_page_used(i);
            return (void *)(uintptr_t)((size_t)i * PAGE_SIZE);
        }
    }
    return NULL;
}

void *allocate_page() {
    if (no_free_pages()) {
        debug_print("ERROR: No free pages available - OOM\n");
        return NULL;
    }

    void *page = get_free_page();
    if (page == NULL) {
        debug_print("ERROR: Failed to get a free page - OOM\n");
        return NULL;
    }

    return page;
}

void free_page(void *ptr) {
    size_t page = (size_t)(uintptr_t)ptr / PAGE_SIZE;
    set_page_free(page);
}

void paging_init() {
    debug_print("Initializing paging...\n");
    
    debug_print("Page directory at: 0x");
    debug_print_hex64((uintptr_t)&kernel_page_directory);
    debug_print("\n");
    debug_print("Page table at: 0x");
    debug_print_hex64((uintptr_t)first_page_table);
    debug_print("\n");
    
    memset(&kernel_page_directory, 0, sizeof(kernel_page_directory));
    memset(first_page_table, 0, sizeof(first_page_table));
    
    // Map enough memory for the heap and kernel code
    // The heap is limited to MEMORY_SIZE, so we need to map at least that much
    uint32_t pages_to_map = MEMORY_SIZE / PAGE_SIZE;
    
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
    
    debug_print("Creating page directory at 0x");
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

// Get the detected memory end address
uint32_t memory_get_end(void) {
    return memory_end;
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

/* Common post-mmap initialization shared by BIOS and UEFI boot paths */
static void memory_init_finalize(void) {
    uintptr_t kernel_start = (uintptr_t)&__kernel_section_start;
    uintptr_t kernel_end = (uintptr_t)&__kernel_section_end;

    size_t kernel_start_page = kernel_start / PAGE_SIZE;
    size_t kernel_end_page = (kernel_end + PAGE_SIZE - 1) / PAGE_SIZE;

    for (size_t i = 0; i <= kernel_end_page; i++) {
        set_page_used(i);
    }

    // Reserve 1MB (256 pages) for kernel heap immediately after kernel
    size_t heap_start_page = kernel_end_page + 1;
    size_t heap_page_count = 256;
    for (size_t i = heap_start_page; i < heap_start_page + heap_page_count; i++) {
        set_page_used(i);
    }
    void *heap_start = (void *)(uintptr_t)(heap_start_page * PAGE_SIZE);
    kheap_init(heap_start, heap_page_count * PAGE_SIZE);

    debug_print("Memory initialized\n");
    debug_print("Kernel pages marked as used: ");
    debug_print_hex64((uint64_t)kernel_start_page);
    debug_print(" - ");
    debug_print_hex64((uint64_t)kernel_end_page);
    debug_print("\n");

    memory_initialized = 1;
}

void memory_init(multiboot_info_t *mbi) {
    memset(memory_bitmap, 0, BITMAP_SIZE);

    for (int i = 0; i < TOTAL_PAGES; i++) {
        set_page_free(i);
    }

    multiboot_parse_memory_map(mbi);

    memory_init_finalize();
}

/* ---------------------------------------------------------------
   Multiboot2 (BIOS + UEFI boot path): same result as memory_init() but
   the information block is a tag list instead of the multiboot1 struct.
   Uses 64-bit pointer arithmetic so the MB2 info block can live anywhere.
   --------------------------------------------------------------- */
void multiboot2_parse_memory_map(const void *mbi) {
    debug_print("\n=== Memory Map (Multiboot2) ===\n");

    if (!mbi) {
        debug_print("No Multiboot2 info block\n");
        return;
    }

    const uint8_t* info = (const uint8_t*)mbi;
    uint32_t total_size = MB2_INFO_TOTAL_SIZE(info);
    if (total_size < sizeof(mb2_info_t)) {
        debug_print("Invalid Multiboot2 info size\n");
        return;
    }

    const uint8_t* info_end = info + total_size;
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
                const uint8_t* p = tag_ptr + sizeof(mb2_mmap_tag_t);
                const uint8_t* end = tag_ptr + tag->size;

                while (p + mt->entry_size <= end) {
                    const mb2_mmap_entry_t* entry = (const mb2_mmap_entry_t*)p;

                    if (entry->type == MB2_MEMORY_AVAILABLE) {
                        uint64_t end64 = entry->base + entry->length;
                        if (end64 > memory_end && end64 < 0x100000000ULL) {
                            memory_end = (uint32_t)end64;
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

    debug_print("Detected memory end: 0x");
    debug_print_hex64(memory_end);
    debug_print("\n");
}

void memory_init_mb2(void *mbi) {
    memset(memory_bitmap, 0, BITMAP_SIZE);

    for (int i = 0; i < TOTAL_PAGES; i++) {
        set_page_free(i);
    }

    multiboot2_parse_memory_map(mbi);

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
