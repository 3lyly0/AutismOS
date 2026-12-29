#include "syscall.h"
#include "video.h"
#include "idt.h"
#include "isr.h"
#include "usermode.h"
#include "process.h"
#include "ipc.h"
#include "task.h"
#include "shm.h"

/* Compile-time check that the fixed 64-bit REGISTERS layout matches the
 * push order in asm/syscall.asm and asm/exception.asm. */
#define STATIC_ASSERT(name, cond) typedef char static_assert_##name[(cond) ? 1 : -1]
STATIC_ASSERT(registers_size, sizeof(REGISTERS) == 22 * sizeof(uint64_t));
STATIC_ASSERT(registers_r15, offsetof(REGISTERS, r15) == 0 * 8);
STATIC_ASSERT(registers_rax, offsetof(REGISTERS, rax) == 14 * 8);
STATIC_ASSERT(registers_int_no, offsetof(REGISTERS, int_no) == 15 * 8);
STATIC_ASSERT(registers_err_code, offsetof(REGISTERS, err_code) == 16 * 8);
STATIC_ASSERT(registers_rip, offsetof(REGISTERS, rip) == 17 * 8);
STATIC_ASSERT(registers_cs, offsetof(REGISTERS, cs) == 18 * 8);
STATIC_ASSERT(registers_rflags, offsetof(REGISTERS, rflags) == 19 * 8);
STATIC_ASSERT(registers_rsp, offsetof(REGISTERS, rsp) == 20 * 8);
STATIC_ASSERT(registers_ss, offsetof(REGISTERS, ss) == 21 * 8);
#undef STATIC_ASSERT

/* Lower-half canonical user address limit: addresses below 2^47 are canonical
 * when upper bits are zero. */
#define USER_CANONICAL_LIMIT 0x0000800000000000ULL

static inline int is_canonical_user_addr(uintptr_t addr) {
    return addr < (uintptr_t)USER_CANONICAL_LIMIT;
}

/* Validate that [ptr, ptr+size) lies entirely inside the user address window. */
static int is_user_range(const void *ptr, size_t size) {
    if (!ptr) {
        return 0;
    }
    uintptr_t addr = (uintptr_t)ptr;
    if (!is_canonical_user_addr(addr)) {
        return 0;
    }
    if (addr < (uintptr_t)USER_SPACE_START || addr >= (uintptr_t)USER_SPACE_END) {
        return 0;
    }
    if (size > (size_t)((uintptr_t)USER_SPACE_END - addr)) {
        return 0;
    }
    return 1;
}

/* Validate a user pointer, its range, and optional power-of-two alignment. */
static inline int is_valid_pointer(const void *ptr, size_t size, size_t align) {
    if (!is_user_range(ptr, size)) {
        return 0;
    }
    if (align && (((uintptr_t)ptr & (align - 1)) != 0)) {
        return 0;
    }
    return 1;
}

// Syscall handler - called when user mode executes int 0x80
void syscall_handler(REGISTERS *regs) {
    // Get current process for context
    process_t* current = process_get_current();

    // Get syscall number from RAX
    uint64_t syscall_num = regs->rax;

    switch (syscall_num) {
        case SYS_WRITE: {
            // SYS_WRITE: Print a string
            // RBX = pointer to string
            char *str = (char *)(uintptr_t)regs->rbx;

            // Validate pointer is in user space
            if (!is_user_range(str, 1)) {
                print("Syscall error: Invalid pointer (PID=");
                if (current) {
                    print_hex(current->pid);
                } else {
                    print("?");
                }
                print(")\n");
                regs->rax = (uint64_t)-1;
                return;
            }

            // Additional safety: limit string length to prevent reading past user space
            size_t max_len = (size_t)((uintptr_t)USER_SPACE_END - (uintptr_t)str);
            if (max_len > 1024) max_len = 1024;  // Reasonable limit

            // Print with length check
            for (size_t i = 0; i < max_len && str[i] != '\0'; i++) {
                char c[2] = {str[i], '\0'};
                print(c);
            }

            regs->rax = 0; // Return success
            break;
        }

        case SYS_SEND: {
            // SYS_SEND: Send IPC message to another process
            // RBX = target PID
            // RCX = pointer to message_t structure
            uint32 target_pid = (uint32)regs->rbx;
            message_t* msg = (message_t *)(uintptr_t)regs->rcx;

            // Validate pointer before dereferencing
            if (!is_valid_pointer(msg, sizeof(message_t), 4)) {
                regs->rax = (uint64_t)-1;  // Invalid pointer
                break;
            }

            // Find target process
            process_t* target = process_find_by_pid(target_pid);
            if (!target) {
                regs->rax = (uint64_t)-1;  // Process not found
                break;
            }

            // Set sender PID
            msg->sender_pid = current ? current->pid : 0;

            // Enqueue message to target's inbox
            int result = message_queue_enqueue(&target->inbox, msg);

            // Wake up target if it's waiting for messages
            if (result == 0 && target->main_thread &&
                target->main_thread->state == TASK_WAITING) {
                target->main_thread->state = TASK_READY;
            }

            regs->rax = (uint64_t)(int64_t)result;  // 0 on success, -1 if queue full
            break;
        }

        case SYS_RECV: {
            // SYS_RECV: Receive IPC message (blocking)
            // RBX = pointer to message_t structure to fill
            message_t* msg = (message_t *)(uintptr_t)regs->rbx;

            // Validate pointer before writing to it
            if (!is_valid_pointer(msg, sizeof(message_t), 4)) {
                regs->rax = (uint64_t)-1;  // Invalid pointer
                break;
            }

            if (!current) {
                regs->rax = (uint64_t)-1;
                break;
            }

            // Try to dequeue a message
            int result = message_queue_dequeue(&current->inbox, msg);

            if (result == 0) {
                // Message received
                regs->rax = 0;
            } else {
                // No message available - block the task
                if (current->main_thread) {
                    current->main_thread->state = TASK_WAITING;
                }
                regs->rax = (uint64_t)-1;  // Will be retried when task wakes
            }
            break;
        }

        case SYS_POLL: {
            // SYS_POLL: Check for IPC message (non-blocking)
            // RBX = pointer to message_t structure to fill
            message_t* msg = (message_t *)(uintptr_t)regs->rbx;

            // Validate pointer before writing to it
            if (!is_valid_pointer(msg, sizeof(message_t), 4)) {
                regs->rax = (uint64_t)-1;  // Invalid pointer
                break;
            }

            if (!current) {
                regs->rax = (uint64_t)-1;
                break;
            }

            // Try to dequeue a message (non-blocking)
            int result = message_queue_dequeue(&current->inbox, msg);
            regs->rax = (uint64_t)(int64_t)result;  // 0 if message received, -1 if no message
            break;
        }

        case SYS_SHM_CREATE: {
            // SYS_SHM_CREATE: Create a shared memory region
            // RBX = size in bytes
            size_t size = (size_t)regs->rbx;

            // Create the shared memory region
            uint32 shm_id = shm_create(size);
            regs->rax = (uint64_t)shm_id;  // Return shared memory ID, or 0 on failure
            break;
        }

        case SYS_SHM_MAP: {
            // SYS_SHM_MAP: Map a shared memory region
            // RBX = shared memory ID
            // RCX = pointer to store virtual address
            uint32 shm_id = (uint32)regs->rbx;
            void** vaddr_out = (void **)(uintptr_t)regs->rcx;

            // Validate output pointer
            if (!is_valid_pointer(vaddr_out, sizeof(void*), sizeof(void*))) {
                regs->rax = (uint64_t)-1;  // Invalid pointer
                break;
            }

            // Map the shared memory region
            int result = shm_map(shm_id, vaddr_out);
            regs->rax = (uint64_t)(int64_t)result;  // 0 on success, -1 on failure
            break;
        }

        case SYS_SHM_UNMAP: {
            // SYS_SHM_UNMAP: Unmap a shared memory region
            // RBX = shared memory ID
            uint32 shm_id = (uint32)regs->rbx;

            // Unmap the shared memory region
            int result = shm_unmap(shm_id);
            regs->rax = (uint64_t)(int64_t)result;  // 0 on success, -1 on failure
            break;
        }

        default:
            // Unknown syscall
            print("Unknown syscall: ");
            print_hex64(syscall_num);
            print("\n");
            regs->rax = (uint64_t)-1; // Return error
            break;
    }
}

// Initialize syscall subsystem
void syscall_init(void) {
    // Register syscall handler for interrupt 0x80
    isr_register_interrupt_handler(0x80, syscall_handler);
    debug_print("Syscall subsystem initialized (int 0x80)\n");
}
