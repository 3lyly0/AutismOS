#ifndef SYSCALL_H
#define SYSCALL_H

#include "types.h"
#include "isr.h"

// int 0x80 user ABI (64-bit): number in RAX, args in RBX/RCX/..., result in RAX.
// asm/syscall.asm saves the full REGISTERS frame; DPL3 callers enter via a
// 64-bit iretq return path. Runtime ring-3 execution is compile-only/deferred.
#define SYS_WRITE      1
#define SYS_SEND       2  // Send IPC message (Step 5)
#define SYS_RECV       3  // Receive IPC message - blocking (Step 5)
#define SYS_POLL       4  // Poll for IPC message - non-blocking (Step 5)
#define SYS_SHM_CREATE 5  // Create shared memory region (Step 6)
#define SYS_SHM_MAP    6  // Map shared memory region (Step 6)
#define SYS_SHM_UNMAP  7  // Unmap shared memory region (Step 6)

// Syscall handler
void syscall_handler(REGISTERS *regs);
void syscall_init(void);

#endif
