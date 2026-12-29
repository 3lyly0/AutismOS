#include "vmm.h"
#include "pmm.h"
#include "kheap.h"
#include "string.h"
#include "video.h"
#include "kernel.h"

/* Global VMM state */
static struct {
    page_directory_t* kernel_dir;
    page_directory_t* current_dir;
    vmm_stats_t stats;
    uint8_t initialized;
} g_vmm;

/* Per-directory VMA bookkeeping.  The page directory itself stays a bare
 * 4 KiB PML4 frame owned by memory.c; metadata lives here. */
#define MAX_VMM_SPACES 32
typedef struct {
    page_directory_t* dir;
    vma_t* vma_list;
    uint32_t ref_count;
    uint8_t used;
} vmm_space_t;
static vmm_space_t g_spaces[MAX_VMM_SPACES];

/* User-space scan window for vmm_find_free_region. */
#define VMM_USER_START 0x100000ULL
#define VMM_USER_END   0xC0000000ULL

static vmm_space_t* find_space(page_directory_t* dir, int create) {
    if (!dir) {
        return NULL;
    }
    for (int i = 0; i < MAX_VMM_SPACES; i++) {
        if (g_spaces[i].used && g_spaces[i].dir == dir) {
            return &g_spaces[i];
        }
    }
    if (!create) {
        return NULL;
    }
    for (int i = 0; i < MAX_VMM_SPACES; i++) {
        if (!g_spaces[i].used) {
            g_spaces[i].used = 1;
            g_spaces[i].dir = dir;
            g_spaces[i].vma_list = NULL;
            g_spaces[i].ref_count = 1;
            return &g_spaces[i];
        }
    }
    return NULL;
}

int vmm_init(void) {
    if (g_vmm.initialized) {
        return 0;
    }

    g_vmm.kernel_dir = get_kernel_page_directory();
    if (!g_vmm.kernel_dir) {
        return -1;
    }
    if (!find_space(g_vmm.kernel_dir, 1)) {
        return -1;
    }

    g_vmm.current_dir = g_vmm.kernel_dir;
    memset(&g_vmm.stats, 0, sizeof(g_vmm.stats));
    g_vmm.initialized = 1;

    debug_print("VMM: initialized with kernel directory at ");
    debug_print_hex64((uint64_t)(uintptr_t)g_vmm.kernel_dir);
    debug_print("\n");
    return 0;
}

page_directory_t* vmm_create_directory(void) {
    page_directory_t* dir = create_page_directory();
    if (!dir) {
        return NULL;
    }
    if (!find_space(dir, 1)) {
        free_page(dir);
        return NULL;
    }

    debug_print("VMM: created directory at ");
    debug_print_hex64((uint64_t)(uintptr_t)dir);
    debug_print("\n");
    return dir;
}

void vmm_destroy_directory(page_directory_t* dir) {
    if (!dir || dir == g_vmm.kernel_dir) {
        return;
    }

    vmm_space_t* space = find_space(dir, 0);
    if (space) {
        vma_t* vma = space->vma_list;
        while (vma) {
            vma_t* next = vma->next;
            kfree(vma);
            if (g_vmm.stats.vma_count > 0) {
                g_vmm.stats.vma_count--;
            }
            vma = next;
        }
        space->vma_list = NULL;
        space->used = 0;
        space->dir = NULL;
    }
    free_page(dir);
}

void vmm_switch_directory(page_directory_t* dir) {
    if (!dir) {
        return;
    }
    g_vmm.current_dir = dir;
    switch_page_directory(dir);
}

page_directory_t* vmm_get_current_directory(void) {
    return g_vmm.current_dir;
}

int vmm_map_page(page_directory_t* dir, uint64_t virt, uint64_t phys, uint64_t flags) {
    if (!dir) {
        dir = g_vmm.current_dir;
    }
    if (!dir) {
        return -1;
    }

    if (map_page_in_directory(dir, virt, phys, flags) != 0) {
        return -1;
    }

    g_vmm.stats.total_pages++;
    if (dir == g_vmm.kernel_dir) {
        g_vmm.stats.kernel_pages++;
    } else {
        g_vmm.stats.user_pages++;
    }
    return 0;
}

void vmm_unmap_page(page_directory_t* dir, uint64_t virt) {
    if (!dir) {
        dir = g_vmm.current_dir;
    }
    if (!dir) {
        return;
    }

    if (unmap_page_in_directory(dir, virt) == 0) {
        if (g_vmm.stats.total_pages > 0) {
            g_vmm.stats.total_pages--;
        }
        if (dir == g_vmm.kernel_dir) {
            if (g_vmm.stats.kernel_pages > 0) {
                g_vmm.stats.kernel_pages--;
            }
        } else if (g_vmm.stats.user_pages > 0) {
            g_vmm.stats.user_pages--;
        }
    }
}

int vmm_get_physical(page_directory_t* dir, uint64_t virt, uint64_t* phys_out) {
    if (!dir) {
        dir = g_vmm.current_dir;
    }
    if (!dir || !phys_out) {
        return 0;
    }

    uint64_t phys = virt_to_phys_in_directory(dir, virt);
    if (phys == 0) {
        return 0;
    }
    *phys_out = phys & VMM_PAGE_MASK;
    return 1;
}

int vmm_is_mapped(page_directory_t* dir, uint64_t virt) {
    uint64_t phys;
    return vmm_get_physical(dir, virt, &phys);
}

int vmm_alloc_page(page_directory_t* dir, uint64_t virt, uint64_t flags) {
    uint64_t frame = pmm_alloc_frame64();
    if (frame == PMM_NO_FRAME) {
        return -1;
    }
    uint64_t phys = PMM_FRAME_TO_ADDR(frame);

    if (vmm_map_page(dir, virt, phys, flags) != 0) {
        pmm_free_frame64(frame);
        return -1;
    }
    return 0;
}

int vmm_alloc_pages(page_directory_t* dir, uint64_t virt, uint64_t count, uint64_t flags) {
    for (uint64_t i = 0; i < count; i++) {
        if (vmm_alloc_page(dir, virt + i * VMM_PAGE_SIZE, flags) != 0) {
            for (uint64_t j = 0; j < i; j++) {
                uint64_t phys;
                if (vmm_get_physical(dir, virt + j * VMM_PAGE_SIZE, &phys)) {
                    pmm_free_frame64(PMM_ADDR_TO_FRAME(phys));
                }
                vmm_unmap_page(dir, virt + j * VMM_PAGE_SIZE);
            }
            return -1;
        }
    }
    return 0;
}

void vmm_free_pages(page_directory_t* dir, uint64_t virt, uint64_t count) {
    for (uint64_t i = 0; i < count; i++) {
        uint64_t addr = virt + i * VMM_PAGE_SIZE;
        uint64_t phys;
        if (vmm_get_physical(dir, addr, &phys)) {
            pmm_free_frame64(PMM_ADDR_TO_FRAME(phys));
        }
        vmm_unmap_page(dir, addr);
    }
}

vma_t* vmm_create_vma(page_directory_t* dir, uint64_t start, uint64_t size,
                      uint64_t flags, vma_type_t type) {
    if (!dir) {
        return NULL;
    }

    vmm_space_t* space = find_space(dir, 1);
    if (!space) {
        return NULL;
    }

    start = (start + VMM_PAGE_SIZE - 1) & VMM_PAGE_MASK;
    size = (size + VMM_PAGE_SIZE - 1) & VMM_PAGE_MASK;
    if (size == 0 || start + size < start) {
        return NULL;
    }

    vma_t* vma = (vma_t*)kmalloc(sizeof(vma_t));
    if (!vma) {
        return NULL;
    }
    vma->start = start;
    vma->end = start + size;
    vma->flags = flags;
    vma->type = type;
    vma->next = NULL;

    if (!space->vma_list) {
        space->vma_list = vma;
    } else {
        vma_t* current = space->vma_list;
        while (current->next) {
            current = current->next;
        }
        current->next = vma;
    }
    g_vmm.stats.vma_count++;
    return vma;
}

uint64_t vmm_find_free_region(page_directory_t* dir, uint64_t size, uint64_t hint) {
    if (!dir) {
        return 0;
    }
    size = (size + VMM_PAGE_SIZE - 1) & VMM_PAGE_MASK;
    if (size == 0 || size > VMM_USER_END - VMM_USER_START) {
        return 0;
    }

    if (hint != 0 && hint + size >= hint && hint + size <= VMM_USER_END) {
        int free = 1;
        for (uint64_t off = 0; off < size; off += VMM_PAGE_SIZE) {
            if (vmm_is_mapped(dir, hint + off)) {
                free = 0;
                break;
            }
        }
        if (free) {
            return hint;
        }
    }

    for (uint64_t addr = VMM_USER_START; addr + size <= VMM_USER_END; addr += VMM_PAGE_SIZE) {
        int free = 1;
        for (uint64_t off = 0; off < size; off += VMM_PAGE_SIZE) {
            if (vmm_is_mapped(dir, addr + off)) {
                free = 0;
                break;
            }
        }
        if (free) {
            return addr;
        }
    }
    return 0;
}

void vmm_get_stats(vmm_stats_t* stats) {
    if (!stats) {
        return;
    }
    *stats = g_vmm.stats;
    stats->initialized = g_vmm.initialized;
}

void vmm_dump(void) {
    debug_print("\n=== Virtual Memory Manager ===\n");
    debug_print("Kernel directory: ");
    debug_print_hex64((uint64_t)(uintptr_t)g_vmm.kernel_dir);
    debug_print("\nCurrent directory: ");
    debug_print_hex64((uint64_t)(uintptr_t)g_vmm.current_dir);
    debug_print("\nTotal pages: ");
    debug_print_hex64(g_vmm.stats.total_pages);
    debug_print("\nUser pages: ");
    debug_print_hex64(g_vmm.stats.user_pages);
    debug_print("\nKernel pages: ");
    debug_print_hex64(g_vmm.stats.kernel_pages);
    debug_print("\nVMA count: ");
    debug_print_hex64(g_vmm.stats.vma_count);
    debug_print("\n");

    vmm_space_t* space = find_space(g_vmm.current_dir, 0);
    if (space && space->vma_list) {
        debug_print("VMAs:\n");
        vma_t* vma = space->vma_list;
        while (vma) {
            debug_print("  ");
            debug_print_hex64(vma->start);
            debug_print(" - ");
            debug_print_hex64(vma->end);
            debug_print(" type ");
            debug_print_hex64((uint64_t)vma->type);
            debug_print("\n");
            vma = vma->next;
        }
    }
    debug_print("===============================\n");
}
