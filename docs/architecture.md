# AutismOS — System Architecture

## Overview

AutismOS is a freestanding, monolithic operating system for x86-64 PCs. It boots
through GRUB's Multiboot2 path on both BIOS and UEFI systems, enters 64-bit Long
Mode, and runs a single kernel/desktop environment with no hosted C library or
underlying OS. The kernel is linked as an ELF64 executable at physical address
`0x100000`; the boot entry is `_start` in `boot/bootloader.asm`.

The current baseline (`v0.64-vfs-baseline`) provides the 64-bit platform,
interrupts and timer, a 64-bit physical/virtual memory model, read-only
block/filesystem support (USTAR ramdisk and FAT12/16/32), PS/2 and USB HID
input, a framebuffer-backed desktop shell, and scaffolding for processes,
syscalls, IPC, networking, and a graphics protocol. Some of that scaffolding is
compiled into the kernel but not active at runtime; see
[Scope and limitations](#scope-and-limitations).

## Boot Flow

Both BIOS and UEFI boot use the same Multiboot2 kernel entry and the same
`autismos.bin`. GRUB loads the kernel plus a second module (`initrd.tar` named
`initrd` in the GRUB config).

```mermaid
flowchart TD
    FW["BIOS or UEFI firmware"] --> GRUB["GRUB\nmultiboot2 /boot/autismos.bin\nmodule2 /boot/initrd.tar initrd"]
    GRUB --> START["boot/bootloader.asm :: _start\n32-bit Multiboot2 entry"]

    START --> B1["Clear .bss, save magic + boot_info"]
    B1 --> B2["Build bootstrap 4 GiB identity map\nPAE + EFER.LME + paging"]
    B2 --> B3["Far jump to 64-bit code\n16-byte stack, call kmain"]

    B3 --> K0["kmain: parse MB2 framebuffer + boot modules"]
    K0 --> K1["GDT64, IDT64, PIC, PIT 1 kHz, TSS64 + IST1"]
    K1 --> K2["PMM from MB2 memory map"]
    K2 --> K3["4-level page tables + CR3\nframebuffer mapped uncached"]
    K3 --> K4["VFS/block/ramdisk init + selftests\nATA probe, FAT mount, VFS demo"]
    K4 --> K5["Graphics boot screen, input, xHCI, desktop"]
    K5 --> LOOP["Main loop: draw desktop, poll xHCI,\nupdate status, hlt"]
```

The 32-bit trampoline installs temporary page tables for the first 4 GiB and
enables Long Mode. The kernel immediately replaces them with its own page tables
and maps memory based on the Multiboot2 information: identity-mapped RAM (with
2 MiB huge pages where possible), 4 KiB edges/special ranges, and uncached MMIO
including the linear framebuffer. Only Multiboot2 is supported; the legacy
Multiboot1 path panics during memory initialization.

`kmain` in `kernel/core/kernel.c` is the boot orchestrator. If the Multiboot2
module is absent, the ramdisk mount is skipped with `VFS: no bootfs`, the VFS
demo is skipped, and the desktop still boots. A missing or malformed ATA disk is
likewise non-fatal.

## Memory Model

The memory subsystem is implemented by `kernel/core/pmm.c` (physical frame
allocator) and `kernel/core/memory.c` (4-level paging and MMIO mapping).

- **Address space:** a single kernel identity map is used. RAM is identity
  mapped so virtual addresses equal physical addresses; there is no higher-half
  kernel or per-process address-space isolation at runtime yet.
- **Page tables:** `kernel_pml4` is a static 4 KiB-aligned page in `.bss`; all
  other page-table frames are allocated from the PMM and zeroed. CR3 is loaded
  with the final PML4 after paging initialization.
- **Low memory:** the first 1 MiB is mapped with 4 KiB pages: `0x0`–`0xA0000`
  write-back, and `0xA0000`–`0x100000` uncached (`PCD|PWT`) for VGA/ROM/EBDA.
- **RAM mapping:** type-1 available regions from the Multiboot2 memory map are
  identity mapped with 2 MiB huge pages where alignment and special ranges
  allow, and 4 KiB pages at edges and around special ranges. Physical addresses
  above 4 GiB are supported.
- **Special ranges:** the kernel image, kernel heap, PMM bitmap, Multiboot2
  information block, and boot modules are mapped as 4 KiB write-back ranges and
  reserved in the PMM. Framebuffer, xHCI, and other device MMIO are mapped
  separately as uncached (`PRESENT|WRITE|PCD|PWT`) identity ranges; mapping over
  a 2 MiB huge page splits it into 4 KiB mappings while preserving flags.
- **PMM:** parses the full 64-bit Multiboot2 memory map, frees page-aligned
  portions of available regions only, and sizes a dynamic bitmap from the
  highest tracked address (capped at `1ULL << 48`). It reserves low 1 MiB, the
  kernel image, kernel heap, MB2 info, boot modules, and the bitmap itself.
  Sparse 6 GiB tests verified `highest_addr` above 4 GiB, `total=free+used`, and
  mapped identity regions up to the reported top of RAM on both `pc` and `q35`.
- **Kernel heap:** `kernel/core/kheap.c` provides `kmalloc`/`kfree` over the
  PMM-reserved kernel heap region, with block splitting/coalescing suitable for
  kernel and VFS metadata.

## Interrupts, Privilege, and Time

- **GDT64/TSS64:** `kernel/arch/gdt.c` installs a 64-bit GDT with null, kernel
  code/data, user data/code selectors, and a 16-byte TSS64 descriptor. The TSS
  carries `rsp0` and a dedicated 16 KiB IST1 stack for critical exceptions.
- **IDT64/ISR:** `kernel/arch/idt.c`, `kernel/arch/isr.c`, and
  `asm/exception.asm` handle 64-bit exception frames via `iretq`. IRQ stubs in
  `asm/irq.asm` preserve the full register frame and dispatch registered
  handlers. Spurious IRQ7/15 handling is implemented.
- **PIC and timer:** the 8259 PIC is remapped to vectors 32–47. PIT channel 0
  runs at 1000 Hz and drives a monotonic tick counter plus input manager ticks.
- **Privilege:** the kernel runs in ring 0. User selectors, ring-3 entry code, an
  `int 0x80` syscall frame, and user-range mapping helpers exist, but runtime
  ring-3 process execution is not wired into boot yet.

## Runtime Model

- **Graphics:** all UI drawing targets a 320x200 8-bit software backbuffer with
  a fixed palette and bitmap font. Two presentation backends exist:
  VGA Mode 13h fallback (BIOS) and a Multiboot2 linear framebuffer (24/32 bpp),
  which scales the backbuffer to the firmware mode. The preferred MB2 mode is
  1280x800x32; framebuffer mapping is capped at 2560x1440. The framebuffer
  physical base is a full 64-bit address and is mapped uncached after paging.
- **Desktop:** `kernel/ux/desktop.c` provides a boot animation/shell, taskbar,
  launcher menu, software cursor, and a window manager API (up to 8 windows)
  with focus/z-order, drag, resize, maximize/restore, close, and per-window
  draw/key/mouse callbacks. No applications are bundled and the launcher shows
  status text only. A boot-time VFS result panel is drawn persistently on the
  desktop.
- **Input:** PS/2 keyboard and mouse drivers and a central input manager for
  event queue, listeners, and mouse settings. `drivers/usb/xhci.c` polls an xHCI
  controller for USB HID boot-protocol keyboards and mice and injects their
  events into the same input pipeline. When USB HID is active, the xHCI driver
  disables the PS/2 ports and can re-enumerate devices after unplug/replug.
- **Main loop:** once interrupts are enabled, the kernel loops drawing the
  desktop, polling xHCI, updating its status line, and executing `hlt` until the
  next interrupt.

## Storage and VFS

The storage stack is read-only and layered:

```text
VFS core (kernel/fs/vfs.c)          path normalization, mount table, fd table
  ├── USTAR ramdisk (kernel/fs/ramdisk.c)   boot module, mounted at /
  └── FAT12/16/32 backend (kernel/fs/fat.c) ATA disk, mounted at /mnt/fat
            block-device registry (kernel/fs/blockdev.c)
              └── ATA PIO driver (drivers/storage/ata.c)
```

The block layer registers bounded device names and dispatches checked sector
reads; writes return `-EROFS`. The VFS normalizes absolute paths (`.`/`..`
clamped at root, duplicate slashes collapsed), matches the longest mount prefix,
and exposes `open/read/close/stat/readdir/mount` with negative errno results
and a fixed fd table (`VFS_MAX_FDS=32`, `VFS_MAX_MOUNTS=8`).

At boot, `ramdisk_boot_init()` looks for a Multiboot2 module named `initrd`
(fallback `bootfs`), validates it as a USTAR archive, builds an in-memory tree
that references file content in place inside the reserved module, and mounts it
at `/`. `ata_probe()` probes legacy primary/secondary IDE channels and registers
read-only disks; `fat_boot_init()` mounts the first disk at `/mnt/fat` and runs
bounded read/error self-checks. `vfs_boot_demo()` reads `/hello.txt`,
`/etc/version`, and `/big.bin` from the root filesystem, verifies exact
bytes/pattern, prints `VFS: PASS` or failure details to COM1, and stores lines
for the on-screen panel.

## Scope and Limitations

- **Secure Boot:** the dual-boot ISO builds the signed shim and MOK-signed GRUB
  chain, but with Secure Boot ON stock GRUB 2.14 enforces `shim_lock` and
  rejects the unsigned ELF kernel; OVMF's Secure Boot strict-NX relocator also
  faults on the unpatched GRUB. Use Secure Boot OFF (unsigned OVMF UEFI works).
- **Stability caveat:** BIOS ATA/FAT boots can log one
  `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary). ATA PIO
  is polled and bounded and IRQ14 has no handler, so the warning is harmless and
  never an IRQ storm; non-ATA, UEFI, and soak logs are clean.
- **Deferred:** real-hardware B450 re-tests and legacy/CSM boot, 30-minute QEMU
  and hardware soaks, physical reboot/hotplug cycles, AHCI/USB-MSC real-hardware
  storage, ISO9660/ATAPI, FAT writes, ring-3 process runtime/per-process page
  tables/ELF loader, higher-half kernel, real graphics-server IPC wiring,
  scheduler context switching beyond the current scaffold, and network
  initialization. See [building.md](building.md) for build/run caveats.
