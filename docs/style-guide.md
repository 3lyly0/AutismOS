# AutismOS — Code Style Guide

This document defines coding conventions for AutismOS. All new code should
follow these rules; update existing code to match when modifying it.

## Language and Environment

- **Language:** C99 with GNU extensions where needed (`-std=gnu99`), plus NASM
  assembly (`[BITS 64]`, `-f elf64`).
- **Target:** x86-64 Long Mode, little-endian, ELF64, kernel loaded at
  `0x100000`.
- **Freestanding:** `-ffreestanding -fno-pie -fno-pic -fno-stack-protector
  -fno-builtin -mcmodel=small -mno-red-zone -mgeneral-regs-only`.
  Do not use hosted libc headers (`<stdio.h>`, `<stdlib.h>`, `<string.h>`, etc.)
  or floating point/SSE in kernel code. Compiler freestanding headers such as
  `<stdint.h>`/`<stddef.h>` are included through `include/types.h`; use
  `lib/string.c` for memory/string helpers.
- **Warnings are errors:** builds use `-Wall -Wextra -Werror`. Keep the tree
  warning-clean.
- **64-bit correctness:** pointers and physical/virtual addresses use
  `uintptr`, `uint64_t`, `phys_addr_t`, or `virt_addr_t` — never truncate them
  into 32-bit integer types. 32-bit types are only for genuine 32-bit hardware
  fields, registers, colors, coordinates, or protocol fields.

## File Organization

```text
boot/       → Multiboot2 entry trampoline, GRUB config, linker scripts
asm/        → 64-bit exception/IRQ/syscall stubs, GDT/IDT loaders
kernel/     → Core kernel code
  apps/     → in-kernel File Manager, System/Debug Viewer, app registry
  arch/     → GDT/TSS, IDT, ISR, PIC, I/O ports, PCI
  core/     → kernel entry, PMM/paging, heap, VMM, scheduler/tasks/processes
  fs/       → VFS, block-device registry, ramdisk, FAT, VFS demo
  gui/      → 32bpp surfaces, allocator, compositor, widgets, WM, cursor
  input/    → central input manager
  ipc/      → IPC and shared memory scaffolding
  syscall/  → syscall dispatcher and user-mode scaffolding
  ux/       → boot UX and desktop shell
drivers/    → Hardware drivers (input, usb, video, storage, audio, network, timer)
lib/        → Freestanding string helpers
include/    → Public headers (one header per module, matching names)
tools/      → Ramdisk/FAT fixture helpers, QMP harness and scripts, fixtures
docs/       → Project documentation
```

### Naming

- Files: lowercase with underscores (`io_ports.c`, `blockdev.c`, `vfs_demo.c`).
- One header in `include/` per module, same base name as the `.c` file.
- Functions, locals, globals: `snake_case` (`pmm_alloc_frame64`,
  `vfs_boot_demo`).
- Constants/macros: `UPPER_SNAKE_CASE` (`PAGE_SIZE`, `VFS_MAX_FDS`).
- Types: lowercase with `_t` suffix (`uint64_t`, `vfs_node_t`, `blkdev_t`);
  legacy typedefs in `types.h` (`uint32`, `uint8`, `BOOL`) are kept for
  compatibility.
- Structs/unions: `PascalCase` or `snake_case` matching the surrounding module;
  fields are `snake_case`.

## Formatting

- **Indentation:** 4 spaces, no tabs.
- **Braces:** opening brace on the same line for functions and control flow.
- **Line length:** soft limit 100 characters, hard limit 120.
- **Spacing:** spaces around binary operators and after keywords; no space
  between a function name and its argument list.
- **Comments:** use `//` or `/* ... */`; file headers briefly describe the
  module's purpose and constraints. Keep hardware/ABI comments precise.

```c
void example_function(uint64_t phys, size_t len) {
    if (len == 0) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        // ...
    }
}
```

## Headers and Includes

- Use include guards in every header (`#ifndef VFS_H` / `#define VFS_H`).
- Include project headers with `#include "..."` (makefiles add `-Iinclude`);
  order own module header/project headers first, then compiler freestanding
  headers if needed.
- Keep internal helpers `static`; avoid exposing implementation structures in
  public headers unless callers need them.
- Shared constants and error codes belong in headers (`include/errno.h`,
  `include/kernel.h`, module headers).

## Inline Assembly and Assembly Files

- Use GCC extended inline assembly with `volatile` for I/O/control-register
  operations; document clobbers and constraints.
- Use `asm volatile("..." : ... : ...)` and explicit width suffixes (`movq`,
  `wrmsr`, etc.) where appropriate.
- Assembly stubs (`asm/*.asm`) use `BITS 64`, follow the 64-bit register frame
  layout in `include/isr.h`, and align the stack to 16 bytes before calling C.
- System V AMD64 argument order (`rdi`, `rsi`, `rdx`, ...) applies to C calls
  from assembly.
- Update the compile-time layout assertions in `kernel/syscall/syscall.c` when
  the `REGISTERS` frame or syscall stubs change.

## Error Handling

- **VFS/block-device/newer APIs:** return `VFS_OK` (0) on success or a negative
  errno (`include/errno.h`), such as `-EINVAL`, `-ENOENT`, `-EIO`, `-EROFS`,
  `-ENOMEM`, `-ENOTSUP`, `-ENOSPC`, `-EMFILE`, `-EOVERFLOW`. Validate pointers,
  sizes, alignment, and arithmetic overflow at API boundaries.
- **Legacy/helper APIs:** some older helper functions return 0 on success and
  `-1`/nonzero on failure; match the surrounding module's established contract
  and document it.
- **Fatal kernel errors:** use `kernel_panic("message")` for unrecoverable boot
  or invariant failures (it prints diagnostics and halts with interrupts
  disabled). Do not panic for recoverable conditions such as a missing ramdisk
  module, missing ATA disk, malformed disk image, or failed VFS demo.
- **Hardware I/O:** polling loops must be bounded or have clear timeout/error
  paths; never introduce unbounded waits in IRQ context or boot paths.

## Logging and Diagnostics

- `debug_print()` / `debug_print_hex64()` write serial diagnostics to COM1;
  use them for boot/driver logs. `print()` mirrors to the graphical display and
  COM1 for user-visible status.
- Use `print_hex64`/`debug_print_hex64` for 64-bit addresses/values instead of
  32-bit hex printers.
- Keep one-line markers like `VFS: PASS`, `FAT32 mount ok`, `diff` diagnostics
  stable where tests rely on them; avoid noisy per-tick logging.

## Git Commit Messages

Use a short `type: description` subject line:

```text
fix: correct a defect
feat: new capability
clean: cleanup/refactor without behavior change
docs: documentation changes
build: build system changes
```

Examples:

```text
docs: refresh README and docs for v0.64-vfs-baseline
mm: add 64-bit Multiboot2 PMM and retire legacy bitmap
vfs: add boot-time file demo and persistent status overlay
```

Keep commits focused; do not commit generated artifacts, keys, ISOs, or the
local roadmap file.
