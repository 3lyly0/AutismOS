#include "memory.h"
#include "types.h"
#include "string.h"
#include "video.h"
#include "io_ports.h"
#include "kernel.h"
#include "multiboot.h"
#include "multiboot2.h"
#include "pmm.h"

/* ============================================================================
 * x86-64 four-level paging (PML4 -> PDPT -> PD -> PT)
 *
 * Kernel mappings are identity mappings (virt == phys) for available RAM and
 * for the special kernel/runtime ranges.  MMIO is mapped explicitly through
 * mmio_map_phys() with uncached (PCD|PWT) 4 KiB pages, splitting any existing
 * 2 MiB identity page that covers the requested range.
 * ============================================================================ */

#define PAGE_SIZE          4096ULL
#define PAGE_SHIFT         12
#define HUGE_PAGE_SIZE     (2ULL * 1024ULL * 1024ULL)
#define HUGE_PAGE_SHIFT    21
#define PAGE_ENTRIES       512

/* Physical address field of a paging-structure entry (bits 51:12). */
#define PAGE_ADDR_MASK     0x000FFFFFFFFFF000ULL
/* Attribute bits (everything except the physical address field). */
#define PAGE_ATTR_MASK     (~PAGE_ADDR_MASK)

/* Lower-half canonical identity-map limit (4-level paging: 128 TiB). */
#define PAGING_MAX_IDENTITY (1ULL << 47)

struct page_directory {
    uint64_t entries[PAGE_ENTRIES];
} __attribute__((aligned(4096)));

typedef struct page_directory page_directory_t;

static page_directory_t kernel_pml4 __attribute__((aligned(4096)));

static uint8_t memory_initialized = 0;
static uint8_t paging_initialized = 0;
static uint8_t g_paging_active = 0;
static page_directory_t* g_current_dir = NULL;

/* Ranges that must be mapped with 4 KiB pages (kernel image, heap, bitmap,
 * Multiboot2 info block, boot modules). */
#define MAX_SPECIAL_RANGES 64
static uint64_t special_ranges[MAX_SPECIAL_RANGES][2];
static int special_range_count = 0;

static uint64_t g_huge_page_count = 0;
static uint64_t g_4k_page_count = 0;

static inline uint64_t align_down_u64(uint64_t value, uint64_t align) {
    return value & ~(align - 1);
}

static inline uint64_t align_up_u64(uint64_t value, uint64_t align) {
    return (value + align - 1) & ~(align - 1);
}

static inline void tlb_invalidate(uint64_t virt) {
    asm volatile("invlpg (%0)" : : "r"(virt) : "memory");
}

static inline void load_cr3(uint64_t phys) {
    asm volatile("mov %0, %%cr3" : : "r"(phys) : "memory");
}

static inline uint64_t read_cr3(void) {
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

static inline void reload_cr3(void) {
    load_cr3((uint64_t)(uintptr_t)&kernel_pml4);
}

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

/* Allocate and zero a 4 KiB page-table frame.
 *
 * While the bootstrap bootloader page tables are still active only the first
 * 4 GiB are identity mapped, so a frame above 4 GiB cannot be initialized
 * before the final CR3 is loaded.  The PMM never allocates there first (it
 * starts at the lowest free frames), but guard against it explicitly.
 */
static uint64_t* alloc_table_page(void) {
    uint64_t frame = pmm_alloc_frame64();
    if (frame == PMM_NO_FRAME) {
        return NULL;
    }
    uint64_t phys = PMM_FRAME_TO_ADDR(frame);
    if (!g_paging_active && phys >= 0x100000000ULL) {
        pmm_free_frame64(frame);
        return NULL;
    }
    uint64_t* table = (uint64_t*)(uintptr_t)phys;
    memset(table, 0, PAGE_SIZE);
    return table;
}

/* Return an existing next-level table or allocate and install a new one. */
static uint64_t* get_or_create_table(uint64_t* parent, uint64_t index) {
    uint64_t entry = parent[index];
    if (entry & PAGE_PRESENT) {
        if (entry & PAGE_HUGE) {
            return NULL; /* 1 GiB pages are not used by this kernel */
        }
        return (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);
    }

    uint64_t* table = alloc_table_page();
    if (!table) {
        return NULL;
    }
    parent[index] = ((uint64_t)(uintptr_t)table & PAGE_ADDR_MASK) |
                    PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    return table;
}

/* Split a 2 MiB PD huge page into 512 4 KiB PTEs, preserving leaf flags. */
static int split_huge_pd(page_directory_t* dir, uint64_t* pd, uint64_t index) {
    uint64_t old = pd[index];
    if (!(old & PAGE_PRESENT) || !(old & PAGE_HUGE)) {
        return 0;
    }

    uint64_t* pt = alloc_table_page();
    if (!pt) {
        return -1;
    }

    uint64_t base = old & PAGE_ADDR_MASK;
    uint64_t flags = (old & PAGE_ATTR_MASK) & ~PAGE_HUGE;
    for (uint64_t i = 0; i < PAGE_ENTRIES; i++) {
        pt[i] = (base + i * PAGE_SIZE) | flags | PAGE_PRESENT;
    }

    pd[index] = ((uint64_t)(uintptr_t)pt & PAGE_ADDR_MASK) |
                PAGE_PRESENT | PAGE_WRITE | PAGE_USER;

    if (g_paging_active && dir == g_current_dir) {
        reload_cr3();
    }
    return 0;
}

/* Install a 2 MiB identity page if the slot is still empty. */
static int map_huge_identity(uint64_t virt, uint64_t flags) {
    if (virt >= PAGING_MAX_IDENTITY || (virt & (HUGE_PAGE_SIZE - 1)) != 0) {
        return -1;
    }

    uint64_t i4 = (virt >> 39) & 0x1FF;
    uint64_t i3 = (virt >> 30) & 0x1FF;
    uint64_t i2 = (virt >> 21) & 0x1FF;

    uint64_t* pdpt = get_or_create_table(kernel_pml4.entries, i4);
    if (!pdpt) {
        return -1;
    }
    uint64_t* pd = get_or_create_table(pdpt, i3);
    if (!pd) {
        return -1;
    }
    if (pd[i2] & PAGE_PRESENT) {
        return -1;
    }

    pd[i2] = (virt & PAGE_ADDR_MASK) |
             ((flags | PAGE_PRESENT | PAGE_WRITE | PAGE_HUGE) & PAGE_ATTR_MASK);
    return 0;
}

/* ============================================================================
 * Public paging API
 * ============================================================================ */

int map_page_in_directory(page_directory_t* dir, uint64_t virt_addr,
                          uint64_t phys_addr, uint64_t flags) {
    if (!dir) {
        return -1;
    }
    if (virt_addr >= PAGING_MAX_IDENTITY) {
        return -1;
    }

    uint64_t virt = align_down_u64(virt_addr, PAGE_SIZE);
    uint64_t phys = align_down_u64(phys_addr, PAGE_SIZE);
    if (phys > PAGE_ADDR_MASK) {
        return -1;
    }

    uint64_t i4 = (virt >> 39) & 0x1FF;
    uint64_t i3 = (virt >> 30) & 0x1FF;
    uint64_t i2 = (virt >> 21) & 0x1FF;
    uint64_t i1 = (virt >> 12) & 0x1FF;

    uint64_t* pdpt = get_or_create_table(dir->entries, i4);
    if (!pdpt) {
        return -1;
    }
    uint64_t* pd = get_or_create_table(pdpt, i3);
    if (!pd) {
        return -1;
    }

    uint64_t pde = pd[i2];
    if ((pde & PAGE_PRESENT) && (pde & PAGE_HUGE)) {
        if (split_huge_pd(dir, pd, i2) != 0) {
            return -1;
        }
        pde = pd[i2];
    }
    if (!(pde & PAGE_PRESENT)) {
        uint64_t* new_pt = alloc_table_page();
        if (!new_pt) {
            return -1;
        }
        pd[i2] = ((uint64_t)(uintptr_t)new_pt & PAGE_ADDR_MASK) |
                 PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        pde = pd[i2];
    }
    if (!(pde & PAGE_PRESENT) || (pde & PAGE_HUGE)) {
        return -1;
    }

    uint64_t* pt = (uint64_t*)(uintptr_t)(pde & PAGE_ADDR_MASK);
    uint64_t leaf_flags = ((flags | PAGE_PRESENT) & PAGE_ATTR_MASK) & ~PAGE_HUGE;
    pt[i1] = (phys & PAGE_ADDR_MASK) | leaf_flags;

    if (g_paging_active && dir == g_current_dir) {
        tlb_invalidate(virt);
    }
    return 0;
}

int map_page(uint64_t virt_addr, uint64_t phys_addr, uint64_t flags) {
    return map_page_in_directory(&kernel_pml4, virt_addr, phys_addr, flags);
}

int unmap_page_in_directory(page_directory_t* dir, uint64_t virt_addr) {
    if (!dir) {
        return -1;
    }
    if (virt_addr >= PAGING_MAX_IDENTITY) {
        return -1;
    }

    uint64_t virt = align_down_u64(virt_addr, PAGE_SIZE);
    uint64_t i4 = (virt >> 39) & 0x1FF;
    uint64_t i3 = (virt >> 30) & 0x1FF;
    uint64_t i2 = (virt >> 21) & 0x1FF;
    uint64_t i1 = (virt >> 12) & 0x1FF;

    uint64_t pml4e = dir->entries[i4];
    if (!(pml4e & PAGE_PRESENT) || (pml4e & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(pml4e & PAGE_ADDR_MASK);

    uint64_t pdpte = pdpt[i3];
    if (!(pdpte & PAGE_PRESENT) || (pdpte & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pd = (uint64_t*)(uintptr_t)(pdpte & PAGE_ADDR_MASK);

    uint64_t pde = pd[i2];
    if (!(pde & PAGE_PRESENT)) {
        return 0;
    }
    if (pde & PAGE_HUGE) {
        if (split_huge_pd(dir, pd, i2) != 0) {
            return -1;
        }
        pde = pd[i2];
    }
    if (!(pde & PAGE_PRESENT) || (pde & PAGE_HUGE)) {
        return 0;
    }

    uint64_t* pt = (uint64_t*)(uintptr_t)(pde & PAGE_ADDR_MASK);
    pt[i1] = 0;

    if (g_paging_active && dir == g_current_dir) {
        tlb_invalidate(virt);
    }
    return 0;
}

void unmap_page(uint64_t virt_addr) {
    (void)unmap_page_in_directory(&kernel_pml4, virt_addr);
}

uint64_t virt_to_phys_in_directory(page_directory_t* dir, uint64_t virt_addr) {
    if (!dir || virt_addr >= PAGING_MAX_IDENTITY) {
        return 0;
    }

    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;
    uint64_t i1 = (virt_addr >> 12) & 0x1FF;

    uint64_t entry = dir->entries[i4];
    if (!(entry & PAGE_PRESENT) || (entry & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);

    entry = pdpt[i3];
    if (!(entry & PAGE_PRESENT) || (entry & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pd = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);

    entry = pd[i2];
    if (!(entry & PAGE_PRESENT)) {
        return 0;
    }
    if (entry & PAGE_HUGE) {
        return (entry & PAGE_ADDR_MASK) | (virt_addr & (HUGE_PAGE_SIZE - 1));
    }
    uint64_t* pt = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);

    entry = pt[i1];
    if (!(entry & PAGE_PRESENT)) {
        return 0;
    }
    return (entry & PAGE_ADDR_MASK) | (virt_addr & (PAGE_SIZE - 1));
}

uint64_t virt_to_phys(uint64_t virt_addr) {
    page_directory_t* dir = g_current_dir ? g_current_dir : &kernel_pml4;
    return virt_to_phys_in_directory(dir, virt_addr);
}

uint64_t get_physical_addr(uint64_t virt_addr) {
    return virt_to_phys(virt_addr);
}

/* Return the leaf PTE (or the 2 MiB PDE for huge mappings); 0 if unmapped. */
uint64_t get_pte(uint64_t virt_addr) {
    if (virt_addr >= PAGING_MAX_IDENTITY) {
        return 0;
    }
    page_directory_t* dir = g_current_dir ? g_current_dir : &kernel_pml4;
    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;
    uint64_t i1 = (virt_addr >> 12) & 0x1FF;

    uint64_t entry = dir->entries[i4];
    if (!(entry & PAGE_PRESENT) || (entry & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);

    entry = pdpt[i3];
    if (!(entry & PAGE_PRESENT) || (entry & PAGE_HUGE)) {
        return 0;
    }
    uint64_t* pd = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);

    entry = pd[i2];
    if (!(entry & PAGE_PRESENT)) {
        return 0;
    }
    if (entry & PAGE_HUGE) {
        return entry;
    }
    uint64_t* pt = (uint64_t*)(uintptr_t)(entry & PAGE_ADDR_MASK);
    return pt[i1];
}

uint64_t mmio_map_phys(uint64_t phys, uint64_t size, uint64_t flags) {
    if (size == 0) {
        return 0;
    }
    if (phys >= PAGING_MAX_IDENTITY || size > PAGING_MAX_IDENTITY - phys) {
        return 0;
    }

    uint64_t start = align_down_u64(phys, PAGE_SIZE);
    uint64_t end = align_up_u64(phys + size, PAGE_SIZE);
    if (end > PAGING_MAX_IDENTITY || end < start) {
        return 0;
    }

    uint64_t map_flags = (flags | PAGE_PRESENT | PAGE_WRITE | PAGE_PCD | PAGE_PWT) &
                         PAGE_ATTR_MASK & ~PAGE_HUGE;

    for (uint64_t addr = start; addr < end; addr += PAGE_SIZE) {
        if (map_page_in_directory(&kernel_pml4, addr, addr, map_flags) != 0) {
            debug_print("MMIO: mapping failed at ");
            debug_print_hex64(addr);
            debug_print("\n");
            return 0;
        }
    }

    if (g_paging_active) {
        reload_cr3();
    }

    debug_print("MMIO: mapped phys=");
    debug_print_hex64(start);
    debug_print(" end=");
    debug_print_hex64(end);
    debug_print(" flags=");
    debug_print_hex64(map_flags);
    debug_print("\n");
    return start;
}

page_directory_t* get_kernel_page_directory(void) {
    return &kernel_pml4;
}

page_directory_t* create_page_directory(void) {
    uint64_t frame = pmm_alloc_frame64();
    if (frame == PMM_NO_FRAME) {
        debug_print("ERROR: Failed to allocate page directory frame\n");
        return NULL;
    }

    uint64_t phys = PMM_FRAME_TO_ADDR(frame);
    if (!g_paging_active && phys >= 0x100000000ULL) {
        pmm_free_frame64(frame);
        debug_print("ERROR: Page directory frame not reachable before paging init\n");
        return NULL;
    }

    page_directory_t* dir = (page_directory_t*)(uintptr_t)phys;
    memset(dir, 0, sizeof(page_directory_t));
    /* Copy kernel mappings so kernel code/data/heap/identity RAM stay visible. */
    for (int i = 0; i < PAGE_ENTRIES; i++) {
        dir->entries[i] = kernel_pml4.entries[i];
    }
    return dir;
}

void switch_page_directory(page_directory_t* dir) {
    if (!dir) {
        kernel_panic("Attempted to switch to NULL page directory");
    }
    uint64_t phys = (uint64_t)(uintptr_t)dir;
    load_cr3(phys);
    g_current_dir = dir;
}

void paging_enable(void) {
    if (!paging_initialized) {
        kernel_panic("Attempted to enable paging before initialization");
    }

    uint64_t pml4_phys = (uint64_t)(uintptr_t)&kernel_pml4;
    g_current_dir = &kernel_pml4;
    load_cr3(pml4_phys);
    g_paging_active = 1;

    uint64_t cr3 = read_cr3();
    debug_print("PAGING: CR3=");
    debug_print_hex64(cr3);
    debug_print(" PML4=");
    debug_print_hex64(pml4_phys);
    debug_print(" enabled\n");
}

/* ============================================================================
 * Kernel identity map construction (from Multiboot2 mmap)
 * ============================================================================ */

static void add_special_range(uint64_t start, uint64_t end) {
    if (end <= start) {
        return;
    }
    uint64_t a_start = align_down_u64(start, PAGE_SIZE);
    uint64_t a_end = align_up_u64(end, PAGE_SIZE);
    if (a_end <= a_start) {
        return;
    }
    if (special_range_count >= MAX_SPECIAL_RANGES) {
        debug_print("PAGING: too many special ranges, ignoring\n");
        return;
    }
    special_ranges[special_range_count][0] = a_start;
    special_ranges[special_range_count][1] = a_end;
    special_range_count++;
}

static int overlaps_special(uint64_t start, uint64_t end) {
    for (int i = 0; i < special_range_count; i++) {
        if (start < special_ranges[i][1] && end > special_ranges[i][0]) {
            return 1;
        }
    }
    return 0;
}

static void map_available_range(uint64_t start, uint64_t end) {
    uint64_t addr = start;
    while (addr < end) {
        if ((addr & (HUGE_PAGE_SIZE - 1)) == 0 &&
            addr >= HUGE_PAGE_SIZE &&
            addr + HUGE_PAGE_SIZE <= end &&
            addr + HUGE_PAGE_SIZE >= addr &&
            !overlaps_special(addr, addr + HUGE_PAGE_SIZE)) {
            if (map_huge_identity(addr, PAGE_PRESENT | PAGE_WRITE) == 0) {
                g_huge_page_count++;
                addr += HUGE_PAGE_SIZE;
                continue;
            }
        }

        if (map_page_in_directory(&kernel_pml4, addr, addr,
                                  PAGE_PRESENT | PAGE_WRITE) != 0) {
            kernel_panic("Paging: failed to map available RAM page");
        }
        g_4k_page_count++;
        addr += PAGE_SIZE;
    }
}

void paging_init(const void *mb2_info) {
    if (!mb2_info) {
        kernel_panic("Paging: missing Multiboot2 info");
    }
    if (paging_initialized) {
        return;
    }

    pmm_stats_t pmm_stats;
    pmm_get_stats(&pmm_stats);
    if (!pmm_stats.initialized) {
        kernel_panic("Paging: PMM not initialized");
    }

    memset(&kernel_pml4, 0, sizeof(kernel_pml4));
    special_range_count = 0;
    g_huge_page_count = 0;
    g_4k_page_count = 0;
    g_paging_active = 0;
    g_current_dir = NULL;

    const uint8_t* info = (const uint8_t*)mb2_info;
    uint32_t total_size = MB2_INFO_TOTAL_SIZE(info);
    if (total_size < sizeof(mb2_info_t)) {
        kernel_panic("Paging: invalid Multiboot2 info size");
    }
    const uint8_t* info_end = info + total_size;

    /* Special ranges: kernel image, heap, PMM bitmap, MB2 info, modules. */
    add_special_range((uint64_t)(uintptr_t)&__kernel_section_start,
                      (uint64_t)(uintptr_t)&__kernel_section_end);
    add_special_range(pmm_get_heap_start(),
                      pmm_get_heap_start() + pmm_get_heap_size());
    add_special_range(pmm_stats.bitmap_addr,
                      pmm_stats.bitmap_addr + pmm_stats.bitmap_size);
    add_special_range((uint64_t)(uintptr_t)mb2_info,
                      (uint64_t)(uintptr_t)mb2_info + total_size);

    const mb2_mmap_tag_t* mmap_tag = NULL;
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
            }
        } else if (tag->type == MB2_TAG_MODULE && tag->size >= sizeof(mb2_module_tag_t)) {
            const mb2_module_tag_t* mod = (const mb2_module_tag_t*)tag_ptr;
            if (mod->mod_end > mod->mod_start) {
                add_special_range((uint64_t)mod->mod_start, (uint64_t)mod->mod_end);
            }
        }

        const mb2_tag_t* next = mb2_next_tag(tag);
        if ((const uint8_t*)next <= tag_ptr) {
            break;
        }
        tag_ptr = (const uint8_t*)next;
    }

    if (!mmap_tag) {
        kernel_panic("Paging: no Multiboot2 memory map tag");
    }

    /* Low 1 MiB: RAM/VGA-ish lower 640 KiB WB, VGA/ROM/EBDA uncached. */
    for (uint64_t addr = 0; addr < 0x100000ULL; addr += PAGE_SIZE) {
        uint64_t flags = PAGE_PRESENT | PAGE_WRITE;
        if (addr >= 0xA0000ULL) {
            flags |= PAGE_PCD | PAGE_PWT;
        }
        if (map_page_in_directory(&kernel_pml4, addr, addr, flags) != 0) {
            kernel_panic("Paging: failed to map low memory");
        }
        g_4k_page_count++;
    }

    /* Identity-map only type-1 available RAM (2 MiB pages where possible). */
    const uint8_t* p = (const uint8_t*)mmap_tag + sizeof(mb2_mmap_tag_t);
    const uint8_t* mmap_end = (const uint8_t*)mmap_tag + mmap_tag->tag.size;
    while (p + mmap_tag->entry_size <= mmap_end) {
        const mb2_mmap_entry_t* entry = (const mb2_mmap_entry_t*)p;
        p += mmap_tag->entry_size;
        if (entry->type != MB2_MEMORY_AVAILABLE || entry->length == 0) {
            continue;
        }
        if (entry->length > ~(uint64_t)0 - entry->base) {
            continue;
        }
        uint64_t region_end = entry->base + entry->length;
        uint64_t region_start = align_up_u64(entry->base, PAGE_SIZE);
        region_end = align_down_u64(region_end, PAGE_SIZE);
        if (region_end > PAGING_MAX_IDENTITY) {
            region_end = PAGING_MAX_IDENTITY;
        }
        if (region_end > region_start) {
            map_available_range(region_start, region_end);
        }
    }

    /* Explicitly map special ranges with 4 KiB pages (even if not type-1). */
    for (int i = 0; i < special_range_count; i++) {
        uint64_t start = special_ranges[i][0];
        uint64_t end = special_ranges[i][1];
        if (end > PAGING_MAX_IDENTITY) {
            end = PAGING_MAX_IDENTITY;
        }
        for (uint64_t addr = start; addr < end; addr += PAGE_SIZE) {
            if (map_page_in_directory(&kernel_pml4, addr, addr,
                                      PAGE_PRESENT | PAGE_WRITE) != 0) {
                kernel_panic("Paging: failed to map special range");
            }
            g_4k_page_count++;
        }
    }

    debug_print("PAGING: PML4=");
    debug_print_hex64((uint64_t)(uintptr_t)&kernel_pml4);
    debug_print(" huge2M=");
    debug_print_hex64(g_huge_page_count);
    debug_print(" pages4K=");
    debug_print_hex64(g_4k_page_count);
    debug_print(" specials=");
    debug_print_hex64((uint64_t)special_range_count);
    debug_print("\n");

    paging_initialized = 1;
}

/* Get the detected memory end address (64-bit safe) */
uint64_t memory_get_end(void) {
    pmm_stats_t stats;
    pmm_get_stats(&stats);
    return stats.highest_addr;
}

/* Check if memory is initialized */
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

/* ============================================================================
 * Early boot-module snapshot (Multiboot2 module tags, type 3)
 * ============================================================================ */

static boot_module_t g_boot_modules[BOOT_MAX_MODULES];
static int g_boot_module_count = 0;

static int boot_streq(const char *a, const char *b) {
    if (!a || !b)
        return 0;
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

void boot_modules_init(const void *mb2_info) {
    memset(g_boot_modules, 0, sizeof(g_boot_modules));
    g_boot_module_count = 0;

    int total_modules = 0;

    if (mb2_info) {
        const uint8_t *info = (const uint8_t *)mb2_info;
        uint32_t total_size = MB2_INFO_TOTAL_SIZE(info);
        if (total_size >= sizeof(mb2_info_t)) {
            const uint8_t *info_end = info + (size_t)total_size;
            const uint8_t *tag_ptr = info + sizeof(mb2_info_t);

            while (tag_ptr + sizeof(mb2_tag_t) <= info_end) {
                const mb2_tag_t *tag = (const mb2_tag_t *)tag_ptr;
                if (tag->type == MB2_TAG_END || tag->size < sizeof(mb2_tag_t))
                    break;
                if ((uint64_t)tag->size > (uint64_t)(info_end - tag_ptr))
                    break;

                if (tag->type == MB2_TAG_MODULE &&
                    tag->size >= MB2_MODULE_TAG_MIN_SIZE) {
                    const mb2_module_tag_t *mod =
                        (const mb2_module_tag_t *)tag_ptr;
                    if (mod->mod_end > mod->mod_start) {
                        total_modules++;
                        if (g_boot_module_count < BOOT_MAX_MODULES) {
                            boot_module_t *dst =
                                &g_boot_modules[g_boot_module_count++];
                            dst->start = (uint64_t)mod->mod_start;
                            dst->end = (uint64_t)mod->mod_end;
                            dst->size = dst->end - dst->start;

                            /* Inline NUL-terminated cmdline; first token is name. */
                            const uint8_t *cs = tag_ptr + MB2_MODULE_TAG_MIN_SIZE;
                            const uint8_t *tag_end = tag_ptr + tag->size;
                            size_t ni = 0;
                            while (cs < tag_end &&
                                   (*cs == ' ' || *cs == '\t'))
                                cs++;
                            while (cs < tag_end && *cs != '\0' &&
                                   *cs != ' ' && *cs != '\t' &&
                                   *cs != '\r' && *cs != '\n') {
                                if (ni + 1 < BOOT_MODULE_NAME_MAX)
                                    dst->name[ni++] = (char)*cs;
                                cs++;
                            }
                            dst->name[ni] = '\0';
                        }
                    }
                }

                const mb2_tag_t *next = mb2_next_tag(tag);
                if ((const uint8_t *)next <= tag_ptr)
                    break;
                tag_ptr = (const uint8_t *)next;
            }
        }
    }

    char num[12];
    itoa(num, 'd', total_modules);
    debug_print("MB2 modules: ");
    debug_print(num);
    if (g_boot_module_count > 0) {
        debug_print(" (");
        for (int i = 0; i < g_boot_module_count; i++) {
            const boot_module_t *m = &g_boot_modules[i];
            if (i > 0)
                debug_print(", ");
            debug_print(m->name[0] ? m->name : "<noname>");
            debug_print(" ");
            debug_print_hex64(m->start);
            debug_print("-");
            debug_print_hex64(m->end);
        }
        debug_print(")");
    }
    if (total_modules > g_boot_module_count)
        debug_print(" [snapshot truncated]");
    debug_print("\n");
}

int boot_module_count(void) {
    return g_boot_module_count;
}

const boot_module_t *boot_module_get(int index) {
    if (index < 0 || index >= g_boot_module_count)
        return NULL;
    return &g_boot_modules[index];
}

const boot_module_t *boot_module_find(const char *name) {
    if (!name || name[0] == '\0')
        return NULL;
    for (int i = 0; i < g_boot_module_count; i++) {
        if (g_boot_modules[i].name[0] != '\0' &&
            boot_streq(g_boot_modules[i].name, name))
            return &g_boot_modules[i];
    }
    return NULL;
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
