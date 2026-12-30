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

## 2. Central Input Manager

**Files:** `kernel/input/input_manager.c`, `include/input_manager.h`,
`include/input_events.h`

The input manager is the shared hub between drivers and the desktop:

- A bounded ring queue (`INPUT_QUEUE_SIZE=64`) of key/mouse events; when full,
  the oldest event is overwritten so IRQ handlers never block.
- Up to 8 named listener callbacks with priority ordering. The desktop
  registers listeners for keyboard and mouse events.
- Unified mouse position/buttons, screen clamping/visibility/confining,
  modifier state, and sensitivity/acceleration/smoothing settings.
- Timer IRQ calls `input_tick()` to update event timestamps.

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
  addresses devices, fetches/configures descriptors, sets the HID boot protocol,
  and polls interrupt-IN endpoints for keyboard/mouse reports. Keyboard reports
  are translated to set-1 PS/2 scancodes; mouse boot reports are converted into
  the shared PS/2 report format and injected into the existing input pipeline.
- **Hot-plug:** periodic `usb_poll()` checks port status, handles disconnect
  (tearing down slots and input readiness), and re-enumerates reconnected
  devices. Once USB HID is active, PS/2 ports are disabled; replug restores USB
  input.
- **Diagnostics:** the driver logs controller/port status to COM1 and draws a
  small status line (`[xHCI] ctrls=... active=... rdy=... kbd=... mse=...`) on
  the desktop.

**Limitations:** polling only (no xHCI interrupts), boot-protocol HID devices
only, no hubs or non-HID classes. QEMU xHCI enumeration, hot-unplug/replug, and
a 120 s QEMU soak pass; physical B450 USB hotplug sweeps remain manual/deferred.

## 4. Graphics, Framebuffer, and UI

**Files:** `drivers/video/graphics.c`, `drivers/video/video.c`,
`drivers/video/ui.c`, `drivers/video/boot_animation.c`,
`drivers/video/theme.c`, `drivers/video/widget.c`, `include/graphics.h`,
`include/video.h`

- **Drawing model:** all UI drawing targets a 320x200 8-bit software backbuffer
  with a fixed 256-color palette, bitmap font, and primitives (pixels, lines,
  rects, text, shadows, progress bars, cursor).
- **VGA mode 13h fallback:** used when no suitable Multiboot2 framebuffer is
  available (BIOS text/boot environment).
- **Linear framebuffer:** Multiboot2/UEFI GOP linear framebuffer at 24 or
  32 bpp. The framebuffer physical base and size are kept as `uint64`; pixel
  rows use 64-bit offsets. The kernel requests a preferred 1280x800x32 mode
  via the MB2 framebuffer tag, maps the full `pitch * native_height` range
  uncached (`PCD|PWT`) after paging is enabled, and scales the 320x200
  backbuffer to the native mode. Mapping is capped at 2560x1440.
- **Text/log output:** `print()` draws to the graphical text path and mirrors to
  COM1; `debug_print()`/`debug_print_hex64()` are serial-only.
- **UI helpers:** `theme.c`, `widget.c`, `ui.c`, and `boot_animation.c` provide
  palette/theming, basic widgets, and the animated boot screen. The desktop
  window manager API lives in `include/desktop.h` / `kernel/ux/desktop.c`.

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
- **Manual/deferred hardware checks:** physical B450 xHCI hotplug/port sweep,
  PS/2 recovery, 10+ minute stability, 5x warm/cold reboot, and 30-minute
  real-hardware soak remain manual/deferred.
