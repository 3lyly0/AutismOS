#include "task.h"
#include "memory.h"
#include "kheap.h"
#include "string.h"
#include "kernel.h"
#include "video.h"
#include "gdt.h"
#include "isr.h"

// Forward declaration for process functions
typedef struct process process_t;
extern process_t* process_get_current(void);
extern void process_switch(process_t* next);

#define TASK_STACK_SIZE 4096
#define MAX_TASKS 32
#define TASK_YIELD_DELAY 100000  // Busy-wait iterations before yielding

static task_t* current_task = NULL;
static task_t* task_list_head = NULL;
static uint64 next_task_id = 0;
static int scheduler_started = 0;  // Flag to track if we've started scheduling

// Get current task
task_t* task_get_current(void) {
    return current_task;
}

// Scheduler tick - called from timer IRQ0
// Receives and returns the saved interrupt-frame pointer (REGISTERS *) in
// 64-bit form so the IRQ0 return path can switch to another task if needed.
// Tick counting and the single PIC EOI are performed by the IRQ0 dispatch
// path (isr_irq_handler -> timer_interrupt_handler -> EOI), not here.
uint64 task_scheduler_tick(uint64 current_rsp) {
    // If no tasks or only one task, return current frame pointer
    if (!current_task || !current_task->next || current_task->next == current_task) {
        return current_rsp;
    }

    // On first scheduler tick, we're not in a task context yet
    // So don't save the frame pointer - just switch to the first task
    if (!scheduler_started) {
        scheduler_started = 1;
        current_task->state = TASK_RUNNING;
        return current_task->rsp;  // Return the first task's prepared frame
    }

    // Save current task's frame pointer
    current_task->rsp = current_rsp;
    current_task->state = TASK_READY;

    // Get next task (round-robin)
    task_t* next_task = current_task->next;
    task_t* start_task = current_task;

    // Skip blocked tasks if any (basic implementation)
    while (next_task->state != TASK_READY && next_task->state != TASK_RUNNING) {
        next_task = next_task->next;
        if (next_task == start_task) break; // Went full circle, stay on current
    }

    // Check if we need to switch processes (address spaces)
    // NOTE: For Step 4, we're keeping all processes in the same address space
    // but the infrastructure is ready for per-process page directories
    if (next_task->process != NULL && current_task->process != NULL &&
        next_task->process != current_task->process) {
        // Would switch to the next task's process here
        // process_switch((process_t*)next_task->process);
        // For now, we just track that we would switch but don't actually change CR3
    }

    // Switch to next task
    current_task = next_task;
    current_task->state = TASK_RUNNING;

    // Return new task's frame pointer
    return current_task->rsp;
}

// Initialize task system
void task_init(void) {
    current_task = NULL;
    task_list_head = NULL;
    next_task_id = 0;
    scheduler_started = 0;
    debug_print("Task system initialized\n");
}

// Create a new task
task_t* task_create(void (*entry_point)(void)) {
    // Allocate task structure
    task_t* new_task = (task_t*)kmalloc(sizeof(task_t));
    if (!new_task) {
        debug_print("ERROR: Failed to allocate task structure\n");
        return NULL;
    }

    // Allocate stack
    void* stack = kmalloc(TASK_STACK_SIZE);
    if (!stack) {
        kfree(new_task);
        debug_print("ERROR: Failed to allocate task stack\n");
        return NULL;
    }

    // Initialize task structure
    memset(new_task, 0, sizeof(task_t));
    new_task->id = next_task_id++;
    new_task->state = TASK_READY;
    new_task->process = NULL;  // Will be set by process_create if needed

    // Build a 64-bit context compatible with the IRQ0 return path:
    //   [15 GPRs][int_no/err_code][RIP, CS, RFLAGS, RSP, SS]
    // iretq pops the full 5-qword CPU frame (including RSP/SS in long mode).
    uintptr_t stack_start = (uintptr_t)stack;
    uintptr_t stack_top = (stack_start + TASK_STACK_SIZE) & ~(uintptr_t)0xF;
    uint64 initial_rsp = (uint64)(stack_top - 8);       // 16-byte ABI (rsp%16 == 8)
    uint64 frame_addr = (uint64)(stack_top - 48) - sizeof(REGISTERS);

    REGISTERS* frame = (REGISTERS*)(uintptr_t)frame_addr;
    memset(frame, 0, sizeof(REGISTERS));
    frame->rip = (uint64)(uintptr_t)entry_point;
    frame->cs = GDT_KERNEL_CODE_SEL;
    frame->rflags = 0x202;                              // IF set
    frame->rsp = initial_rsp;
    frame->ss = GDT_KERNEL_DATA_SEL;
    frame->int_no = 0;
    frame->err_code = 0;

    new_task->rsp = frame_addr;
    new_task->rbp = 0;
    new_task->rip = (uint64)(uintptr_t)entry_point;
    new_task->rflags = 0x202;

    // Add to task list (circular linked list)
    if (task_list_head == NULL) {
        // First task
        task_list_head = new_task;
        new_task->next = new_task; // Points to itself
        current_task = new_task;
    } else {
        // Insert at end of circular list
        task_t* last = task_list_head;
        while (last->next != task_list_head) {
            last = last->next;
        }
        last->next = new_task;
        new_task->next = task_list_head;
    }

    return new_task;
}
