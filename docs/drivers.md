# AutismOS — Hardware Drivers

This document covers the drivers under `drivers/` and the supporting hardware
glue in `kernel/arch/` and `kernel/input/`. All drivers are freestanding C/asm
and target the current x86-64 Long Mode baseline (`v0.64-vfs-baseline`).

## 1. PS/2 Keyboard and Mouse

**Files:** `drivers/input/keyboard.c`, `drivers/input/mouse.c`,
`drivers/input/mouse_smooth.c`, `include/keyboard.h`, `include/mouse.h`

- **Keyboard:** IRQ1 (vector 33) reads scan code set 1 from port `0x60`,
  translates it to key/character events, and feeds the central input manager.
  Modifier state (Shift/Ctrl/Alt/Caps Lock) and special/function keys are
  reported through the input event key codes.
- **Mouse:** IRQ12 (vector 44) reads standard 3-byte PS/2 packets, drops stray
  boundary/ACK bytes to keep packet alignment, and posts movement/button events
  to the input manager. `mouse_smooth.c` provides optional acceleration and
  smoothing configured through the input manager.
- **PIC setup:** the PIC mask is initialized with IRQ1 and IRQ12 unmasked so
  UEFI firmware cannot leave PS/2 interrupts masked.
- If an xHCI controller is active, the USB driver deliberately disables the
  PS/2 keyboard/mouse ports and injects USB HID events into the same shared
  keyboard/mouse pipelines.
- QEMU's emulated i8042 queue holds only 16 bytes, and the mouse driver reads
  packets from IRQ12. Host-side QMP scripts therefore split large relative
  pointer moves into short chunks (typically 120–127 counts) with small sleeps
  before clicks and drags; a single multi-hundred-count move can otherwise be
  dropped before the guest drains the queue.

## 2. Central Input Manager

**Files:** `kernel/input/input_manager.c`, `include/input_manager.h`,
`include/input_events.h`

The input manager is the shared hub between drivers and the desktop:

- A bounded ring queue (`INPUT_QUEUE_SIZE=64`) of key/mouse events; when full,
  the oldest event is overwritten so IRQ handlers never block. Producers only
  enqueue; the main-loop `input_pump()` dispatches listeners, so no UI or
  window-manager code runs in IRQ context.
- Up to 8 named listener callbacks with priority ordering. The desktop
  registers listeners for keyboard and mouse events.
- Unified mouse position/buttons in native panel pixels (1280x800 by default)
  with corner clamping, visibility/confining, modifier state, and
  sensitivity/acceleration/smoothing settings.
- Timer IRQ calls `input_tick()` to update event timestamps.
- `kernel/gui/gfx_pointer.c` layers the desktop pointer state machine on top of
  the input stream (hover, press/capture, drag after a 4 px threshold, release,
  click, double-click within 400 ms, wheel, cancellation). `gfx_cursor.c`
  builds the 12x19 ARGB arrow (2x integer scale on large displays) that the
  compositor overlays as a hardware-independent software cursor.
- `input_source.qmp` and `input_source_ps2.qmp` verify that PS/2 and xHCI events
  share this path without duplicate delivery.

Legacy compatibility helpers in `drivers/input/input.c` remain for older IPC
event paths; new code should use `input_manager.h`.

## 3. xHCI USB HID Driver

**Files:** `drivers/usb/xhci.c`, `include/xhci.h`, `kernel/arch/pci.c`

`xhci.c` is a polling xHCI (USB 3) host-controller driver supporting USB HID
Boot Protocol keyboards and mice. It is 64-bit clean end to end:

- **PCI/MMIO:** scans PCI for an xHCI controller and reads its BAR with
  `pci_read_bar64()` (`kernel/arch/pci.c`), supporting 32-bit and 64-bit memory
  BAR pairs and rejecting I/O/invalid/zero BARs. It enables memory space and bus
  mastering, maps the first page uncached with `mmio_map_phys()` to read
  capabilities, then maps the full required register range uncached (no fixed
  16-page cap) and verifies the mapping.
- **64-bit DMA:** command/event rings, ERST, DCBAA, device/input contexts,
  transfer rings, and buffers are 64-byte aligned and addressed with full 64-bit
  physical addresses written as low/high dwords; register writes use
  `wr64_reg()`.
- **Enumeration:** the per-port state machine resets ports, enables slots,
  addresses devices, and fetches/configures descriptors. HID descriptor and
  interrupt-IN endpoint selection are scoped to a single HID class-3 interface
  with keyboard (protocol 1) or mouse (protocol 2) protocol; only subclass 1
  interfaces are treated as boot-capable. Boot-capable devices get
  `SET_PROTOCOL(0)` and, when the request succeeds, boot protocol is used. The
  driver still fetches the mouse HID report descriptor (`GET_DESCRIPTOR` class
  `0x22`) and parses its Report ID, X/Y/buttons/wheel bit layout so native
  Report IDs and 12-bit/16-bit coordinate formats remain identifiable even
  after a successful `SET_PROTOCOL(0)`.
- **Reports:** keyboard HID usage reports are translated to set-1 PS/2
  scancodes (including E0-prefixed arrows/navigation/modifier keys); mouse
  reports are decoded and converted into the shared PS/2 report format and
  injected into the existing input pipeline. Mouse decoding prefers 8-bit boot
  format (`[buttons, int8 dx, int8 dy(, wheel)]`) for 3-byte reports and
  boot-compatible 4-byte reports, uses the parsed descriptor layout for native
  Report ID, packed 12-bit, and 16-bit little-endian formats, and falls back to
  length-based heuristics when no descriptor is available. Native 12-bit axes
  use signed sign-extension (`sign_extend_12`). Interrupt-IN transfers use the
  event's actual/residual length instead of a fixed 8 bytes. Mouse movement
  logs raw report bytes and parsed deltas on serial
  (`[xHCI] mouse raw=<hex> dx=<n> dy=<n>`).
- **Decoder selftest:** `usb_xhci_selftest()` runs after `usb_xhci_init()` and
  checks sign extension, boot8, packed12, 16-bit LE, Report ID filtering,
  boot-priority selection, fallback decoding, and synthetic report-descriptor
  parsing without touching hardware. It logs `XHCI: decoder selftest PASS`; a
  failure panics at boot.
- **Hot-plug:** periodic `usb_poll()` checks port status, handles disconnect
  (tearing down slots and input readiness), and re-enumerates reconnected
  devices. Once USB HID is active, PS/2 ports are disabled; replug restores USB
  input.
- **Diagnostics:** controller/port status (`[xHCI] ctrls=... active=... rdy=...
  kbd=... mse=...`) and mouse report logs are COM1 serial-only; nothing is drawn
  on the desktop or boot splash.

**Limitations:** polling only (no xHCI interrupts), HID keyboards/mice using
boot protocol or parsed native report-descriptor layouts (Report IDs, packed
12-bit, 16-bit LE) with heuristic fallback, no hubs or non-HID classes. QEMU
xHCI enumeration, hot-unplug/replug, and a 120 s QEMU soak pass; physical B450
USB hotplug sweeps remain manual/deferred.

## 4. Graphics, Framebuffer, and UI

**Driver files:** `drivers/video/graphics.c`, `drivers/video/video.c`,
`drivers/video/boot_animation.c`, `include/graphics.h`, `include/video.h`.

**GUI files:** `kernel/gui/gfx_display.c`, `gfx_alloc.c`, `gfx_surface.c`,
`gfx_raster.c`, `gfx_font.c`, `gfx_scene.c`, `gfx_compositor.c`, `gfx_frame.c`,
`gfx_theme.c`, `gfx_widget.c`, `gfx_event.c`, `gfx_pointer.c`, `gfx_cursor.c`,
`gfx_stats.c`, `gfx_selftest.c`, `wm.c`, with headers in `include/gfx*.h` and
`include/wm.h`. The desktop shell is `kernel/ux/desktop.c` (`include/desktop.h`).

- **Native drawing model:** CPU-side pixels are 32bpp `0xAARRGGBB` retained
  surfaces (`gfx_surface_t`), allocated page-contiguously through the GUI
  allocator and clipped/damage-tracked by `gfx_surface.c`. UI code never draws
  directly into VRAM; the old 320x200 8-bit GUI backbuffer, scaling maps,
  duplicate `ui.c`/`widget.c`/`theme.c` helpers, and 8bpp `gfx_server.c` /
  `libgfx.c` scaffolds are removed.
- **Display backend:** `kernel/gui/gfx_display.c` requires a 32bpp linear
  framebuffer from Multiboot2/UEFI GOP. The framebuffer physical base is a full
  64-bit address; pixel rows use 64-bit offsets. The kernel requests a preferred
  1280x800x32 mode (5120-byte pitch, 4,096,000-byte / 1,000-page shadow
  backbuffer), maps the full `pitch * native_height` range uncached (`PCD|PWT`)
  after paging, records RGB channel positions, and caps mapping at 2560x1440.
  If no usable 32bpp framebuffer exists or the backbuffer exceeds the GUI
  budget, boot logs a clear `[gfx] ...; GUI disabled` line and continues
  without panic.
- **GUI allocator:** `gfx_alloc.c` allocates contiguous PMM frames with a
  budget of `clamp(total_RAM / 8, 2 MiB, 64 MiB)` (`GFX: alloc budget=...`).
  Lifecycle events log one parseable line:
  `[gfx] alloc op=<tag> current=<bytes> pages=<n> peak=<bytes> allocs=<n> fails=<n>`.
- **Scene, compositor, and frame pacing:** `gfx_scene.c` maintains a bounded
  z-ordered retained scene; `gfx_compositor.c` merges/clips dirty rectangles,
  composites only damaged regions into the shadow backbuffer, overlays the
  software cursor last, and presents the same rectangles to the framebuffer.
  Idle frames with no damage perform no present. `gfx_frame.c` paces presents at
  60 Hz from the 1 kHz PIT (16/17 ms intervals), coalescing missed deadlines,
  and logs `[gui] frame=<n> fps=<n> avg_ms=<n> max_ms=<n> rects=<n> px=<n> full=<n>`.
- **Toolkit, themes, WM, and apps:** `gfx_widget.c` provides retained panels,
  labels, buttons, lists/scrollbars, text/hex previews, tabs, and window
  controls; `gfx_theme.c` provides `default-dark`, `default-light`, and
  `high-contrast` themes (`F2` cycles). `wm.c` owns retained window chrome and
  client surfaces for up to 16 windows with focus/z-order, titlebar drag, grip
  resize, maximize/restore, and close. Applications register through
  `kernel/apps/app_registry.c`; File Manager and System/Debug Viewer live in
  `kernel/apps/`.
- **Legacy VGA fallback:** `drivers/video/graphics.c` retains the VGA Mode 13h
  palette and 8-bit drawing primitives, and `boot_animation.c` retains direct
  legacy boot frames, only for environments without a usable linear
  framebuffer. Normal BIOS and UEFI boots render the desktop through the native
  32bpp display/compositor path.
- **Text/log output:** `print()` draws to the graphical text path and mirrors to
  COM1; `debug_print()`/`debug_print_hex64()` are serial-only.

## 5. ATA PIO Storage Driver

**Files:** `drivers/storage/ata.c`, `include/ata.h`

A minimal, bounded, read-only driver for legacy IDE/ATA PIO disks:

- Probes primary (`0x1F0`/`0x3F6`) and secondary (`0x170`/`0x376`) channels,
  master and slave. It rejects floating/absent buses, sends `IDENTIFY DEVICE`
  (`0xEC`), extracts model, LBA28 capacity, and optional LBA48 capacity, and
  registers present disks in the block layer as `ata0m`, `ata0s`, `ata1m`,
  `ata1s`.
- ATAPI devices are skipped (no IDENTIFY model); absence of any ATA disk is
  normal and non-fatal (`ATA: no ATA device`).
- Reads use PIO `READ SECTORS` (`0x20`) or `READ SECTORS EXT` (`0x24`) with
  bounded status polling, standard 400 ns delays via the alternate status port,
  and per-sector retry; failures return `-EIO`. Writes are never issued.
- No ATA IRQ handler is installed. The driver is strictly polled.

**Known warning:** while the ATA disk is being probed/read on BIOS, the kernel
may log a single `WARNING: Unhandled interrupt 0x0000002E` (IRQ14). This is
harmless because PIO is polled and bounded and there is no IRQ14 handler. It
appears at most once per boot in BIOS ATA/FAT logs and is never an IRQ storm;
non-ATA, UEFI, and soak logs show no warning. Optionally masking IRQ14 or
installing a no-op handler would silence it.

**Limits:** legacy IDE PIO only (no AHCI/SATA or USB mass storage), LBA28/48
addressing only, read-only. Real-hardware B450 exposes no legacy IDE device to
this driver; AHCI/USB-MSC real-hardware FAT is deferred post-GUI backlog.

## 6. PCI Helpers

**Files:** `kernel/arch/pci.c`, `include/pci.h`

Port-I/O PCI configuration access (address `0xCF8`, data `0xCFC`) provides
device/class scanning, command/status updates, and BAR reads. `pci_read_bar64()`
handles 32-bit and 64-bit memory BAR pairs with upper-dword writes, and rejects
I/O-space, invalid, or zero BARs. It is used by the xHCI driver to support BARs
above 4 GiB. BAR values and hardware registers that are architecturally 32-bit
are kept as `uint32`; active kernel/DMA addresses use 64-bit types.

## 7. Timer, Sound, and Network Modules

- **PIT timer** (`drivers/timer.c`): channel 0 mode 3 at 1000 Hz; see
  [kernel.md](kernel.md#4-pic-and-timer).
- **PC speaker** (`drivers/audio/sound.c`, `include/sound.h`): `beep()` programs
  PIT channel 2 and toggles port `0x61` bits for a short startup beep. It is a
  simple busy-wait implementation with a fixed tone; a general tone/duration API
  is future work.
- **Networking** (`drivers/network/rtl8139.c`, `ethernet.c`, `arp.c`, `ip.c`,
  `icmp.c`, `tcp.c`): a polling RTL8139 driver and basic Ethernet/ARP/IPv4/
  ICMP/TCP modules compile into the kernel. They are **not initialized** by the
  current boot flow and are not wired to the UI. The RTL8139 driver validates
  DMA addresses through `rtl8139_dma_addr()`, rejecting buffers above its 32-bit
  hardware register window while keeping kernel buffer/address types 64-bit.

## Known Driver Caveats

- **Secure Boot:** use Secure Boot OFF for UEFI boot; the kernel is an unsigned
  ELF and cannot be loaded with stock GRUB 2.14 `shim_lock` / OVMF strict-NX
  Secure Boot. The signing chain is built and verifiable (`sbverify OK`), but
  booting the kernel with Secure Boot ON is not supported yet.
- **Soak coverage:** a 5-minute mixed GUI soak is automated under QEMU on
  BIOS/FAT32 and OVMF UEFI/FAT32 (`tools/qemu_scripts/soak_5m.qmp`). Physical
  B450 xHCI hotplug/port sweep, PS/2 recovery, 30-minute soaks, 5x warm/cold
  reboot, and real-hardware soak remain manual/deferred.
