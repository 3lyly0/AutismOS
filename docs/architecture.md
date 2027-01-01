# AutismOS — System Architecture

## Overview

AutismOS is a freestanding, monolithic operating system for x86-64 PCs. It boots
through GRUB's Multiboot2 path on both BIOS and UEFI systems, enters 64-bit Long
Mode, and runs a single kernel/desktop environment with no hosted C library or
underlying OS. The kernel is linked as an ELF64 executable at physical address
`0x100000`; the boot entry is `_start` in `boot/bootloader.asm`.

The current tree builds on `v0.64-vfs-baseline` and provides the 64-bit
platform, interrupts and timer, a 64-bit physical/virtual memory model,
read-only block/filesystem support (USTAR ramdisk and FAT12/16/32), PS/2 and
USB HID input, and a native 1280x800x32 in-kernel desktop GUI. The GUI uses
retained 32bpp surfaces, a dirty-rectangle compositor with timer-paced frames,
a software cursor overlay, a window manager, reusable widgets/themes, File
Manager, and System/Debug Viewer. Legacy 8-bit VGA Mode 13h drawing remains
only as an isolated boot fallback. Scaffolding for processes, syscalls, IPC,
and networking still compiles into the kernel but is not active at runtime;
see [Scope and limitations](#scope-and-limitations).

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
    K3 --> K4["GUI allocator/display backbuffer + GFX selftests\nscene root + timed compositor"]
    K4 --> K5["VFS/block/ramdisk init + selftests\nATA probe, FAT mount, VFS demo, display selftest"]
    K5 --> K6["Input manager, theme, apps, WM selftests\nxHCI init, clean boot status splash"]
    K6 --> K7["Desktop shell + compositor/widget\npointer selftests"]
    K7 --> LOOP["Main loop: usb_poll, input_pump,\ndesktop_draw, hlt, gui_pump"]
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

### Graphics, surfaces, and compositor

- **Color/surface model:** CPU-side pixels are 32bpp `0xAARRGGBB` (`gfx.h`).
  All UI drawing targets retained surfaces (`gfx_surface_t`), never VRAM
  directly. `kernel/gui/gfx_surface.c` allocates page-backed pixel buffers
  through the GUI allocator and tracks clipping and damage rectangles.
- **Display backend:** `kernel/gui/gfx_display.c` requires a 32bpp linear
  framebuffer, records the 64-bit physical base and channel shifts, and
  allocates a full native shadow backbuffer. The baseline 1280x800x32 mode uses
  a 5120-byte pitch and a 4,096,000-byte (1,000-page) backbuffer. Framebuffer
  MMIO is mapped uncached after paging; mapping is capped at 2560x1440. The
  XRGB8888 present path batches 8-byte-aligned destination pixels into masked
  64-bit stores with scalar head/tail edges. The legacy 8-bit VGA Mode 13h path
  in `drivers/video/graphics.c` and `boot_animation.c` is retained only as an
  isolated boot/fallback path; the old 320x200 GUI backbuffer/scaling path and
  duplicate UI/theme/widget helpers are removed.
- **GUI allocator:** `kernel/gui/gfx_alloc.c` manages page-contiguous PMM
  frames (large buffers never depend on `kmalloc`) with a budget of
  `clamp(total_RAM / 8, 2 MiB, 64 MiB)`. At boot it logs
  `GFX: alloc budget=...`. Every surface lifecycle/failure logs one parseable
  line: `[gfx] alloc op=<tag> current=<bytes> pages=<n> peak=<bytes>
  allocs=<n> fails=<n>`. If the backbuffer cannot fit, boot logs
  `[gfx] backbuffer allocation failed ...; GUI disabled` and continues without
  panic (VFS/WM selftests still run).
- **Scene and compositor:** `gfx_scene.c` keeps a bounded z-ordered retained
  scene (64 nodes) of borrowed surfaces/solid rectangles with clip rects,
  opacity, hit testing, and edit damage. `gfx_compositor.c` collects explicit
  invalidations plus scene and per-surface damage into a bounded merged/clipped
  rectangle list (32 rects), composites only those rectangles into the shadow
  backbuffer, overlays the software cursor last, and presents the same
  rectangles to the framebuffer. Idle frames with no damage perform no present.
- **Frame pacing:** `gfx_frame.c` is driven by the 1 kHz PIT and caps presents
  at 60 Hz using a 16/17 ms schedule; missed deadlines are coalesced rather
  than queued. Periodic serial stats report
  `[gui] frame=<n> fps=<n> avg_ms=<n> max_ms=<n> rects=<n> px=<n> full=<n>`.
- **Window manager and themes:** `gfx_widget.c` provides retained panels,
  labels, buttons, list/scroll/text/hex previews, tabs, and window controls;
  `gfx_theme.c` provides `default-dark`, `default-light`, and `high-contrast`
  metrics/colors (`F2` cycles themes). `wm.c` owns retained window chrome and
  client surfaces, supports up to 16 windows with focus/z-order, titlebar drag,
  grip resize, maximize/restore, close, and invalidation of only affected
  regions. Reusable app code registers through `kernel/apps/app_registry.c`.
- **Applications:** `file_manager.c` is a read-only browser for the ramdisk `/`
  and `/mnt/fat` mounts, capped at 256 entries per listing and 4096 preview
  bytes with explicit truncation status, text/hex modes, and per-preview fd
  close. `sysmon.c` is the System/Debug Viewer with live Frame, Memory, Input,
  Windows, VFS, and Display tabs plus refresh and theme-cycle controls.
- **Software cursor:** `gfx_cursor.c`/`gfx_pointer.c` implement a 12x19 ARGB
  arrow (integer 2x on large displays) composited as an overlay rather than a
  scene node. Moving it damages both old and new rectangles, so the retained
  scene restores the old area with no trails. The pointer state machine handles
  hover, press/capture, drag after a 4 px threshold, release, click,
  double-click within 400 ms, wheel, and cancellation.

### Input and main loop

- **Input pipeline:** PS/2 keyboard/mouse IRQs and polling xHCI USB HID
  inject events into the central input manager; producers only enqueue, and
  the main-loop `input_pump()` dispatches listeners. No UI or window-manager
  code runs in IRQ context. Mouse coordinates are native pixels with corner
  clamping; multiple input sources share the same path without duplicate
  delivery.
- **Boot UI and diagnostics:** the native boot splash shows six clean status
  lines (CPU/mode, memory, display, storage/VFS, USB/input, starting desktop);
  selftest output, VFS/FAT detail, and xHCI controller/mouse-report diagnostics
  are serial-only via `debug_print()`. The desktop has no xHCI status overlay,
  and Start-menu open/close only invalidates the Start button plus menu bounds.
- **Main loop:** after `sti`, the kernel repeatedly calls `usb_poll()`,
  `usb_draw_status()`, `input_pump()`, and `desktop_draw()`, then executes
  `hlt` until the next interrupt and runs `gui_pump()` to render/present when
  the paced frame deadline and damage are due.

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

## Verified Results

Measured in QEMU 10.2.1 with the automated QMP matrix (`tools/qmp_gui.py`) at
1280x800x32 (pitch 5120, shadow backbuffer 4,096,000 bytes / 1,000 pages,
1,024 MiB RAM unless noted):

- **Display and budget:** `GFX: alloc budget=67108864` at 1 GiB RAM,
  `33538048` at 256 MiB (`-m 256`), and `2097152` (clamped minimum) at
  `-m 16`. The backbuffer allocates at `0x487000` on BIOS and `0x900000` on
  OVMF UEFI (`bytes=0x3E8000`); `-m 256` places it at `0x486000`.
- **Allocation baseline:** `[gfx] alloc op=baseline current=11530240
  pages=2815 peak=11530240 allocs=20 fails=0` on both 1 GiB and 256 MiB runs.
  Opening File Manager and System/Debug Viewer raises live usage to
  `18538496` bytes; resizing/maximizing peaks at `20332544` bytes during the
  soak. Closing both apps returns exactly to the boot baseline (`current=
  11530240`) with zero allocation failures.
- **Budget refusal:** at `-m 16` boot logs
  `[gfx] backbuffer allocation failed width=1280 height=800 bytes=4096000 budget=2097152; GUI disabled`
  and `[gfx] alloc op=backbuffer-failed current=0 pages=0 peak=0 allocs=0 fails=1`,
  then completes `VFS: PASS` and `WM: selftest PASS` without panic.
- **Frame pacing and idle:** startup steady state logs `fps=60 avg_ms=16
  max_ms=17`; a solo rapid-drag probe logged `fps=41 avg_ms=24 max_ms=220`
  (1 px QMP movement steps with host sleeps); scripted/soak runs report lower
  average FPS because the harness sleeps between generated events. With an
  idle desktop and no damage, the compositor logs no `[gui] frame=` presents
  (`count-same` passes).
- **Regression matrix:** `final-smoke` passes on BIOS, xHCI (`[xHCI] ctrls=1
  active=1 rdy=2 kbd=1 mse=1`, `[input] source=XHCI`), and OVMF UEFI;
  `final_file_manager` passes on FAT12, FAT16, and FAT32; `low_memory.qmp`
  passes at `-m 256`; `budget_refusal.qmp` passes at `-m 16`. The 5-minute
  mixed soak (`soak_5m.qmp`) passes on BIOS/FAT32 in 343.48 s (~5.7 min) and
  OVMF UEFI/FAT32 in 346.77 s (~5.8 min) with no faults, allocation failures,
  or cursor trails; both preserve the boot allocation baseline
  (`current=11530240`, peak `20332544`) and present zero frames while idle.
  See [README.md](../README.md#verified-results) for the summary table.

## Scope and Limitations

- **Secure Boot:** the dual-boot ISO builds the signed shim and MOK-signed GRUB
  chain, but with Secure Boot ON stock GRUB 2.14 enforces `shim_lock` and
  rejects the unsigned ELF kernel; OVMF's Secure Boot strict-NX relocator also
  faults on the unpatched GRUB. Use Secure Boot OFF (unsigned OVMF UEFI works).
- **Stability caveat:** BIOS ATA/FAT boots can log one
  `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary). ATA PIO
  is polled and bounded and IRQ14 has no handler, so the warning is harmless and
  never an IRQ storm; non-ATA, UEFI, and soak logs are clean.
- **QMP input timing:** QEMU's 16-byte PS/2 queue drops large single relative
  mouse moves; scripts split moves into short chunks with sleeps before clicks
  and drags (see [building.md](building.md)).
- **Deferred:** real-hardware B450 re-tests and legacy/CSM boot, 30-minute QEMU
  and hardware soaks, physical reboot/hotplug cycles, AHCI/USB-MSC real-hardware
  storage, ISO9660/ATAPI, FAT writes, ring-3 process runtime/per-process page
  tables/ELF loader, higher-half kernel, a userspace graphics service/protocol,
  scheduler context switching beyond the current scaffold, and network
  initialization. See [building.md](building.md) for build/run caveats.
