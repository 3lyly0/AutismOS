#ifndef USERMODE_H
#define USERMODE_H

#include "types.h"

/* User space memory region (kept below 2 GiB).  Range is [START, END):
 * 4 MiB sits above the kernel image and bootstrap heap (~3.2 MiB currently)
 * so the identity-mapped user allocator cannot overwrite kernel memory. */
#define USER_SPACE_START 0x00400000ULL  // 4 MiB
#define USER_SPACE_END   0x00800000ULL  // 8 MiB, exclusive; below 2 GiB

/* Initialize user mode subsystem */
void usermode_init(void);

/* Allocate user space memory (maps pages with PAGE_USER). */
void* allocate_user_memory(size_t size);

/* Switch to user mode and execute code at given address.
 *
 * Compile-only ring-3 scaffolding for Phase 1: not called from kmain.  Runtime
 * ring-3 entry is deferred until per-process address spaces / loader and
 * a valid TSS rsp0 kernel stack are wired up.  Caller must pass entry/stack
 * addresses inside [USER_SPACE_START, USER_SPACE_END). */
void switch_to_user_mode(uint64_t entry_point, uint64_t user_stack);

#endif
