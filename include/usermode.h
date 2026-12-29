#ifndef USERMODE_H
#define USERMODE_H

#include "types.h"

// User space memory region (kept below 2 GiB)
#define USER_SPACE_START 0x00200000ULL  // 2MB (after kernel)
#define USER_SPACE_END   0x003FFFFFULL  // Just before 4MB

// Initialize user mode subsystem
void usermode_init(void);

// Allocate user space memory
void* allocate_user_memory(size_t size);

// Switch to user mode and execute code at given address
void switch_to_user_mode(uint64_t entry_point, uint64_t user_stack);

#endif
