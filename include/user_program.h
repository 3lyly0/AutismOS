#ifndef USER_PROGRAM_H
#define USER_PROGRAM_H

#include "types.h"

// User mode program entry point (from assembly)
extern void user_program_start(void);
extern void user_program_end(void);

// Calculate program size (pointer-width safe)
#define user_program_size ((size_t)((uintptr_t)&user_program_end - (uintptr_t)&user_program_start))
#define user_program_code ((void*)&user_program_start)

#endif
