#ifndef TASK_H
#define TASK_H

#include "types.h"

// Task states
typedef enum {
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,
    TASK_WAITING    // Waiting for IPC message (Step 5)
} task_state_t;

// Minimum viable task structure (64-bit context)
typedef struct task {
    uint64 rsp;       // Saved kernel stack / interrupt frame pointer
    uint64 rbp;       // Base pointer
    uint64 rip;       // Entry / instruction pointer
    uint64 rflags;    // Saved RFLAGS for the task
    uint64 id;        // Task ID
    task_state_t state;
    void* process;    // Pointer to parent process (opaque to avoid circular dependency)
    struct task* next; // Next task in circular list
    void* sched_data; // Scheduler-private data (pointer to sched_task_t)
} task_t;

// Task management functions
void task_init(void);
task_t* task_create(void (*entry_point)(void));
task_t* task_get_current(void);
uint64 task_scheduler_tick(uint64 current_rsp);

#endif
