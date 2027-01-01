# AutismOS — Kernel Internals

This document describes the current 64-bit kernel implemented under `kernel/`
with support from `asm/`, `include/`, `drivers/`, and `lib/`. The tree builds
on the `v0.64-vfs-baseline` tag and adds the native retained-surface desktop
GUI, window manager, reusable widget/theme toolkit, and File Manager and
System/Debug Viewer applications.

## 1. Boot Entry and Kernel Initialization

**Files:** `boot/bootloader.asm`, `kernel/core/kernel.c`, `boot/linker.ld`

The kernel is an ELF64 executable linked at `0x100000`, with a Multiboot2
header at the front of `.text`. GRUB loads it in 32-bit protected mode on both
BIOS and UEFI systems. `_start` clears `.bss`, saves the Multiboot2 magic and
information pointer, builds a bootstrap identity map of the first 4 GiB, enables
PAE, Long Mode (`EFER.LME`), and paging, then far-jumps to 64-bit code and calls
`kmain(uint64_t magic, void* boot_info)` on a 16-byte-aligned 128 KiB stack.

`kmain` performs the boot sequence:

1. Walk the Multiboot2 tags for a usable linear framebuffer (preferring
   1280x800x32) and snapshot boot modules (`MB2 modules: N`). If no linear
   framebuffer exists, the legacy VGA path is recorded as a fallback.
2. Install the runtime GDT64, IDT64, ISR table, PIT timer (1000 Hz), and timer
   IRQ handler.
3. Initialize the 64-bit PMM from the Multiboot2 memory map, then build and
   enable the kernel page tables. Map the framebuffer uncached if present.
4. Initialize the GUI allocator (`GFX: alloc budget=...`), allocate the native
   32bpp shadow backbuffer in `gfx_display_init()`, run the surface/raster/text
   selftest, and create the retained scene root and paced compositor. A missing
   framebuffer or over-budget backbuffer logs `GUI disabled` and continues
   without panic.
5. Initialize the VFS, block-device registry, and USTAR ramdisk; run their
   in-kernel selftests. Probe ATA disks, attempt a read-only FAT mount, and run
   the boot VFS demo (non-fatal if root filesystem or disk is absent).
6. When the native display is active, run the display backend selftest on
   serial before any visible shell so its diagnostic pattern is replaced.
7. Initialize keyboard/syscall/user-mode scaffolding, TSS `rsp0`/IST1, shared
   memory, raw input helpers, and the central input manager (with selftest),
   then the theme, app registry (File Manager and System/Debug Viewer
   selftests), and window-manager selftest.
8. Initialize the PS/2 mouse, task/process scaffolding, and xHCI USB, then draw
   the clean boot status splash (CPU/mode, memory, display, storage/VFS, USB/input,
   starting desktop) with a legacy VGA fallback. Initialize the desktop shell
   and run the compositor damage, widget, and pointer/cursor selftests.
9. Enable interrupts (`sti`), play the startup beep, and enter the main loop:
   `usb_poll()`, `usb_draw_status()`, `input_pump()`, `desktop_draw()`, `hlt`,
   then `gui_pump()` to composite/present when a paced frame deadline and
   damage are due.

Legacy Multiboot1 boot is not supported: `memory_init()` panics with a message
to use Multiboot2.

## 2. GDT64, TSS64, and IST

**Files:** `kernel/arch/gdt.c`, `asm/load_gdt.asm`, `include/gdt.h`

The runtime GDT holds 64-bit descriptors:

| Selector | Purpose |
|----------|---------|
| `0x00` | Null descriptor |
| `0x08` | Kernel code, L=1, DPL0 |
| `0x10` | Kernel data, DPL0 |
| `0x18` | User data, DPL3 |
| `0x20` | User code, L=1, DPL3 |
| `0x28` | 16-byte TSS64 descriptor (two GDT slots) |

`gdt_init()` fills the entries, loads the GDTR, and reloads segments through
`load_gdt()`. `tss_init(rsp0)` later clears and fills a static `TSS64`, points
`ist1` at the top of a 16 KiB-aligned static IST1 stack in `.bss` (for critical
faults such as double fault/NMI/MCE), installs the 16-byte TSS descriptor, and
executes `ltr`. The kernel stack captured in `kmain` becomes `rsp0`.

## 3. IDT64, Exceptions, and IRQs

**Files:** `kernel/arch/idt.c`, `kernel/arch/isr.c`, `asm/exception.asm`,
`asm/irq.asm`, `asm/syscall.asm`, `include/isr.h`

- Vectors 0–31 are CPU exceptions, 32–47 are hardware IRQs, and `0x80` is the
  DPL3 syscall gate. All handler addresses are full 64-bit offsets.
- `exception.asm` builds a uniform 64-bit `REGISTERS` frame. Error-code
  exceptions do not double-push; non-error exceptions push a dummy error code.
  The return path restores registers and uses `iretq`. Vector 8 (double fault)
  uses IST1.
- `isr_exception_handler()` dispatches registered handlers or prints diagnostic
  state (vector, error code, RIP, CS, RSP, CR2/CR3 as applicable) and panics on
  fatal faults such as page faults.
- `kernel/arch/isr.c` retains spurious IRQ7/15 detection and EOI handling.
  `irq.asm` saves the full 15-GPR frame and calls the registered handler;
  the PIT IRQ also invokes the scheduler tick hook.

The syscall ABI is documented in `include/syscall.h`: syscall number in `RAX`,
arguments in `RBX`/`RCX`/..., result in `RAX`; `REGISTERS` layout is checked
against the assembly frame with compile-time size/offset assertions.

## 4. PIC and Timer

**Files:** `kernel/arch/8259_pic.c`, `drivers/timer.c`, `include/timer.h`

Two cascaded 8259 PICs are remapped so IRQs 0–7 use vectors 32–39 and IRQs 8–15
use vectors 40–47. Handlers acknowledge interrupts through the PIC; spurious
IRQ7/15 do not send a spurious EOI. Both PS/2 IRQ1/IRQ12 are unmasked by the
PIC initialization so UEFI firmware cannot leave them masked.

PIT channel 0 is programmed in mode 3 for a 1000 Hz tick. `g_timer_ticks` is a
64-bit monotonically incremented counter. `timer_get_ticks()` reads it, and
`sleep_ms()` uses `hlt` while interrupts are enabled (falling back to a bounded
pause loop if called with interrupts disabled). Measured rates in QEMU are
roughly 920–990 Hz depending on host scheduling.

## 5. Physical Memory Manager (PMM)

**Files:** `kernel/core/pmm.c`, `include/pmm.h`, `kernel/core/memory.c`

`pmm_init()`/`memory_init_mb2()` parse the Multiboot2 memory map:

- Iterates map entries using the variable `entry_size`, handling 64-bit
  `base_addr`/`length` and skipping overflow or malformed ranges.
- Tracks `highest_addr` capped at `PMM_MAX_TRACKED_ADDR` (`1ULL << 48`), sizes a
  bitmap from that highest address, and frees only page-aligned portions of
  type-1 available regions.
- Reserves low 1 MiB, the kernel image, kernel heap (`256` pages initially
  requested after the kernel), Multiboot2 information block, all boot modules,
  the bitmap itself, and non-available regions.
- Places the bitmap in a free page-aligned region that avoids reservations.

The allocator exposes `pmm_alloc_frame64()`/`pmm_free_frame64()` with
`PMM_NO_FRAME` as failure, frame/address conversion helpers, and stats/dump
routines (`PMM: highest_addr=... total=... free=... used=...`). There is no old
4 MiB bitmap cap. A gated `-DPMM_SELFTEST` run exercises allocation including a
frame above 4 GiB.

Frame statistics satisfy `total = free + used`; both 512 MiB-class QEMU runs and
sparse 6 GiB `pc`/`q35` runs were verified.

## 6. Paging, VMM, MMIO, and Heap

**Files:** `kernel/core/memory.c`, `kernel/core/vmm.c`, `include/memory.h`,
`include/vmm.h`, `kernel/core/kheap.c`

- **Page tables:** x86-64 4-level paging (`PML4 -> PDPT -> PD -> PT`).
  `kernel_pml4` is a static 4 KiB-aligned `.bss` page; all other page-table
  frames come from the PMM and are zeroed before use.
- **`paging_init(mb2_info)`:** validates the Multiboot2 info block, maps low
  1 MiB in 4 KiB pages (`0x0`–`0xA0000` WB, `0xA0000`–`0x100000` `PCD|PWT`),
  identity-maps type-1 available RAM with 2 MiB huge pages where aligned and
  clear of specials, maps 4 KiB pages at edges, and maps special ranges (kernel
  image, heap, PMM bitmap, MB2 info, boot modules) as write-back 4 KiB pages.
- **`paging_enable()`:** loads the final PML4 into CR3 and logs `PAGING: CR3=...
  PML4=... enabled`.
- **`mmio_map_phys(phys, size, flags)`:** maps an identity-mapped uncached
  (`PCD|PWT`) range, splitting any covered 2 MiB huge PD entries into 4 KiB PTs
  while preserving leaf flags, then reloads CR3. The framebuffer uses this path
  and verifies the resulting PTE has `PRESENT|PCD|PWT`; xHCI uses it for its
  64-bit BAR range.
- **APIs:** `map_page`, `unmap_page`, `get_pte`, `get_physical_addr`,
  `virt_to_phys`, `allocate_page`, `free_page`, and per-directory page-table
  creation/switching. `kernel/core/vmm.c` provides 64-bit VMA bookkeeping over
  this layer.
- **Heap:** `kheap.c` implements `kmalloc`/`kfree` with block headers, splitting
  of free blocks, and coalescing on free over the PMM-reserved kernel heap.

The exact memory model and 6 GiB verification results are summarized in
[architecture.md](architecture.md#memory-model).

## 7. Block Layer, VFS, Ramdisk, and FAT

**Files:** `kernel/fs/blockdev.c`, `kernel/fs/vfs.c`, `kernel/fs/ramdisk.c`,
`kernel/fs/fat.c`, `kernel/fs/vfs_demo.c` and matching headers in `include/`

### Block devices

`blockdev.c` keeps a bounded registry (`BLK_MAX_DEVICES=8`, name length 16).
Registered devices are read-only and expose sector size/count plus a read
callback. `blk_read()` validates arguments, rejects `lba + count` overflow and
out-of-range reads, requires a complete transfer (partial/positive callback
results become `-EIO`), and treats `count == 0` as a no-op. `blk_write()` always
returns `-EROFS`. `blk_selftest()` uses a RAM-backed fake device to check
boundaries, overflow, errors, duplicate names, and registry capacity.

### VFS core

`vfs.c` normalizes absolute paths (`.`/`..` clamped at root, duplicate slashes
collapsed, length bounded by `VFS_PATH_MAX=256`), selects the longest matching
mount prefix, and forwards operations to backend `vfs_ops_t` callbacks with
explicit context pointers. It maintains a fixed fd table (`VFS_MAX_FDS=32`) and
mount table (`VFS_MAX_MOUNTS=8`). Errors use negative errno values from
`include/errno.h`: `-ENOENT`, `-EISDIR`, `-ENOTDIR`, `-ENAMETOOLONG`, `-EBADF`,
`-EMFILE`, `-EROFS`, `-EINVAL`, `-EOVERFLOW`, `-EEXIST`, `-ENOSPC`, `-ENOTSUP`,
`-EIO`.

`vfs_selftest()` exercises path normalization, mount shadowing/longest prefix,
fd exhaustion/reuse, 64-bit offsets and overflow checks, and the error paths
above. It is required at boot and panics if it fails.

### Ramdisk

`ramdisk.c` treats the Multiboot2 module named `initrd` (fallback `bootfs`) as a
USTAR archive. It validates header checksums and octal fields, supports regular
files and directories (`'0'`/`'\0'` and `'5'`), builds a bounded in-memory tree
with implicit parent directories, and references file bytes directly in the
reserved module rather than copying them. It mounts read-only at `/` via the VFS.

The parser and VFS integration selftests cover nested/implicit/empty entries,
stat type/size, offset clamping, EOF, 64-bit read offsets, readdir cursor and
EOF behavior, `-ENOTDIR`, and `-ENOENT`. If no module exists, boot logs
`VFS: no bootfs` and continues.

### FAT12/16/32

`fat.c` is a read-only FAT12/16/32 backend over the block-device API. It parses
and validates the BPB, deterministically detects the FAT type by cluster count,
supports 512/1024/2048/4096-byte logical sectors over block devices with
different sector sizes, handles VFAT long file names with checksum validation
and 8.3 fallback, and builds a bounded in-memory directory tree (512 nodes,
depth 32). Reads use the first FAT copy only and clamp at EOF; cluster-chain
cycle/corruption is detected with Brent's algorithm and returns `-EIO`.

`ata_probe()` registers ATA PIO disks as `ata0m`, `ata0s`, `ata1m`, `ata1s`;
`fat_boot_init()` mounts the first available disk at `/mnt/fat` and runs bounded
checks (`readdir`, `read`, `stat`, missing path, directory open, write-open).
Missing disk, invalid image, and corrupt chains are non-fatal and logged.
FAT12, FAT16, and FAT32 fixture images are generated deterministically by
`tools/make_gui_fixtures.sh` (see [building.md](building.md)).

### Boot demo

`vfs_boot_demo()` verifies `/hello.txt` (24 bytes), `/etc/version` (18 bytes),
and `/big.bin` (5000-byte pattern) from the root filesystem, prints `VFS: PASS`
or failure details on COM1, and stores short status lines for `desktop_draw()`.
On no root filesystem it prints `VFS: demo skipped (no bootfs)` and the desktop
draws a yellow status panel instead of the green pass panel. Demo failure never
panics the kernel.

## 8. Desktop GUI Subsystems

**Files:** `kernel/gui/gfx_surface.c`, `gfx_raster.c`, `gfx_font.c`,
`gfx_alloc.c`, `gfx_display.c`, `gfx_scene.c`, `gfx_compositor.c`,
`gfx_frame.c`, `gfx_theme.c`, `gfx_widget.c`, `gfx_event.c`, `gfx_pointer.c`,
`gfx_cursor.c`, `gfx_stats.c`, `gfx_selftest.c`, `wm.c`,
`kernel/apps/app_registry.c`, `file_manager.c`, `sysmon.c`,
`kernel/ux/desktop.c`, and headers in `include/gfx*.h`, `include/wm.h`,
`include/desktop.h`.

### Surfaces and GUI allocator

- All GUI layers draw into 32bpp `0xAARRGGBB` retained surfaces (`gfx.h`).
  `gfx_surface.c` allocates pixel storage through `gfx_alloc.c`, which manages
  page-contiguous PMM frames (not `kmalloc`) under a budget of
  `clamp(total_RAM / 8, 2 MiB, 64 MiB)`. Deep allocations therefore fail
  cleanly against the budget instead of fragmenting the kernel heap.
- Boot logs `[gfx] display <w>x<h> pitch=<n> bpp=32 framebuffer=yes budget=<n>
  backbuffer=<hex> bytes=<hex>`. With 1 GiB RAM the budget is 64 MiB
  (`67108864`), at 256 MiB it is `33538048`, and the baseline 1280x800x32
  display allocates one 4,096,000-byte (1,000-page) backbuffer. GUI surfaces
  log `[gfx] alloc op=<tag> current=<bytes> pages=<n> peak=<bytes>
  allocs=<n> fails=<n>` after lifecycle events (`baseline`, `create`,
  `resize`, `close`, `maximize`, `restore`, `alloc-failed`,
  `backbuffer-failed`).
- `gfx_display.c` requires a 32bpp Multiboot2/UEFI GOP linear framebuffer and
  presents damaged rectangles from the shadow backbuffer to the uncached
  framebuffer MMIO window. If the framebuffer is missing/unsupported or the
  shadow backbuffer does not fit the budget, boot logs
  `[gfx] backbuffer allocation failed width=... height=... bytes=... budget=...; GUI disabled`
  (or the equivalent no-linear-framebuffer/unusable-format message) and
  continues running VFS/WM selftests without panic.

### Retained scene, dirty-rectangle compositor, and pacing

- `gfx_scene.c` holds a bounded z-ordered retained scene (64 nodes max) of
  borrowed surface/rectangle nodes with clip, opacity, hit-testing, restack,
  move/resize/remove, and edit-damage tracking.
- `gfx_compositor.c` gathers explicit invalidation, scene edit damage, and
  per-surface raster damage into a bounded merged/clipped rectangle list (32
  rects max), composites only those clipped rectangles into the shadow
  backbuffer, overlays the software cursor last, and presents the exact same
  rectangles to the framebuffer. Idle frames without damage do not present.
- `gfx_frame.c` is driven by the 1 kHz PIT and schedules presents at 60 Hz
  (16/17/17 ms intervals); missed deadlines are coalesced rather than queued.
  Periodic COM1 stats report `[gui] frame=<n> fps=<n> avg_ms=<n> max_ms=<n>
  rects=<n> px=<n> full=<n>`.

### Themes, widgets, window manager, and desktop shell

- `gfx_widget.c` implements the retained widget/event toolkit: panels, labels,
  buttons, lists and scrollbars, text/hex previews, tabs, and window controls,
  with focus/keyboard traversal, mouse capture, wheel handling, and damage
  invalidation. `gfx_theme.c` defines `default-dark`, `default-light`, and
  `high-contrast` palettes/metrics; `F2` cycles themes at runtime and logs
  `[gui] theme=<name>` (viewer button cycles as well).
- `wm.c` owns per-window retained chrome/client surfaces (up to 16 windows,
  32-char titles), focus and z-order, titlebar drag, grip resize,
  maximize/restore, close, client-rect clipping, and change notifications. It
  logs `[wm] create`, `move`, `resize`, `maximize`, `restore`, `close`,
  `drag-start`, and `drag-end` markers used by the QMP harness.
- `drivers/video/boot_animation.c` renders the native boot splash with six clean
  status lines (CPU/mode, memory, display, storage/VFS, USB/input, starting
  desktop) and progressive progress bar; the legacy 320x200 path draws the same
  lines clipped. Boot diagnostics and selftests stay on COM1 via `debug_print()`.
- `kernel/ux/desktop.c` provides the desktop wallpaper/grid, taskbar with start
  widget and app launcher, themed window chrome, software-cursor scene
  attachment, and the main-loop draw/input pump. Opening/closing the Start menu
  invalidates only the Start button and menu bounds, using a clipped taskbar
  redraw rather than repainting the full taskbar/screen. With the Start menu
  open, Up/Down move the highlighted selection (wrapping) and Enter launches
  the selected app. Global shortcuts launch File Manager with `Super+F` or
  `F3` and System/Debug Viewer with `Super+S` or `F4`. The legacy VGA path
  remains only as a fallback when no linear framebuffer is available.
- `gfx_display_present_rect()` batches aligned XRGB8888 destination pixels into
  masked 64-bit VRAM stores with scalar head/tail pixels for other alignments
  or non-XRGB formats.

### Applications

- **File Manager** (`kernel/apps/file_manager.c`, window id 1, 1024x640 at
  64,40): read-only browser for the ramdisk `/` and, when mounted, `/mnt/fat`.
  Listings cap at 256 entries (`listing truncated` status); previews cap at
  4096 bytes with explicit truncation status, support text and hex modes
  (toggle button), sort directories first, close the preview fd after each
  read so repeated previews never exhaust `VFS_MAX_FDS=32`, and log `[fm] root`,
  `[fm] navigate`, `[fm] preview`, `[fm] error`, and `[fm] close`.
- **System/Debug Viewer** (`kernel/apps/sysmon.c`, window id 2, 500x480 at
  700,120): tabbed viewer with Frame, Memory, Input, Windows, VFS, and Display
  tabs, live refresh button, and theme-cycle button; logs `[sysmon] open`,
  `[sysmon] tab=<name>`, `[sysmon] refresh`, `[sysmon] theme-cycle=<name>`, and
  `[sysmon] close`.
- `app_registry.c` registers both apps (`[app] registered=2`) and launches them
  through the window manager (`[app] launch id=... window=...`).

### Pointer state machine and software cursor

- `gfx_pointer.c` decouples raw input events from GUI hit-testing: hover,
  press/capture, drag after a 4 px threshold, release, click,
  double-click within 400 ms, wheel, and cancellation. It logs `[pointer]`
  state, hover, press, release, click, double-click, drag, wheel, and cancel
  markers.
- `gfx_cursor.c` builds a 12x19 ARGB arrow sprite (integer 2x scale on large
  displays) composited as an overlay rather than a scene node. Moving the
  cursor damages both the old and new rectangles so the retained scene restores
  the old area with no trails.

## 9. Tasks, Processes, IPC, Syscalls, and User Mode

**Files:** `kernel/core/task.c`, `kernel/core/scheduler.c`,
`kernel/core/process.c`, `kernel/ipc/ipc.c`, `kernel/ipc/shm.c`,
`kernel/syscall/syscall.c`, `kernel/syscall/usermode.c`, `asm/syscall.asm`,
`asm/user_program.asm`

The 64-bit data structures and compile-time paths for task scheduling, process
objects (PID, per-process page directory pointer, main thread, IPC inbox),
message queues, shared memory, syscall dispatch (`SYS_WRITE`, `SYS_SEND`,
`SYS_RECV`, `SYS_POLL`, `SYS_SHM_CREATE`, `SYS_SHM_MAP`, `SYS_SHM_UNMAP`), and
user-mode switching exist and compile cleanly. User address range helpers map
pages in `[0x00400000, 0x00800000)` with `PAGE_USER`, and `switch_to_user_mode`
builds a 64-bit `iretq` frame with user selectors `0x1B`/`0x23`.

**Runtime status:** these are scaffolds. `kmain` does not switch to ring 3 or
load user programs; per-process address-space isolation, an ELF64 loader, and a
full scheduler context switch remain future work.

## 10. Logging and Selftests

- `debug_print()`/`debug_print_hex64()` write serial diagnostics to COM1.
  Boot selftests, VFS/FAT/storage demo detail, and xHCI status use this path so
  they do not appear on the visible boot screen or desktop.
- `print()` writes to the graphical text output and COM1 and is reserved for
  panic/exception paths and legacy console output.
- The visible boot splash shows only the clean status summary; the desktop
  contains no xHCI status overlay (diagnostics are serial-only).
- Boot selftests run for VFS, block layer, ramdisk (when a root ramdisk is
  present), input manager, File Manager, System/Debug Viewer, window manager,
  and (when the native display is active) the GUI surface/scene backend,
  compositor damage/present path, widget toolkit, and pointer/cursor overlay.
  Failures panic with a clear message, except the VFS demo, FAT probe, and
  GUI-disabled backbuffer refusal path which are intentionally non-fatal.
- Expected success markers include `VFS: PASS`, `GFX: selftest PASS`,
  `GFX: scene selftest PASS`, `GFX: backend selftest PASS`, `INPUT: selftest
  PASS`, `[fm] selftest PASS`, `SYSMON: selftest PASS`, `WM: selftest PASS`,
  `GUI: damage selftest PASS`, `GUI: widget selftest PASS`, `POINTER: selftest
  PASS`, `[app] registered=2`, `[gfx] display ...`, and `[gfx] alloc
  op=baseline ... fails=0`.
- Serial boot logs include PMM/PAGING statistics, framebuffer mapping details,
  VFS selftest/demo results, FAT results, USB xHCI status, GUI allocator/display
  lines, frame stats, and desktop/input behavior.

## 11. Known Caveats

- **Single IRQ14 warning:** on BIOS boots that touch a legacy ATA disk, a single
  `WARNING: Unhandled interrupt 0x0000002E` can appear once per boot. IRQ14 is
  the legacy ATA primary IRQ; the ATA driver is polled/bounded and no IRQ14
  handler is registered. It is harmless and never a storm. Masking IRQ14 or
  installing a no-op handler is an optional cleanup; non-ATA/UEFI logs are clean.
- **PS/2 queue chunking in QMP tests:** QEMU's 16-byte i8042 queue drops large
  single relative mouse moves; the QMP scripts split large moves into short
  chunks with sleeps before clicks/drags (see [building.md](building.md)).
- **Secure Boot:** Secure Boot ON cannot boot the unsigned ELF kernel under
  stock GRUB 2.14 (`shim_lock`) and OVMF's Secure Boot strict-NX relocator.
  Use Secure Boot OFF; see [building.md](building.md).
- **Deferred runtime work:** ring-3 execution, per-process page tables, ELF
  loader, FAT writes, a userspace graphics service/protocol, and networking
  initialization are not active. See
  [architecture.md](architecture.md#scope-and-limitations).
