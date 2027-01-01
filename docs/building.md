# AutismOS — Building & Running

AutismOS targets **x86-64 Long Mode** and builds a freestanding ELF64 kernel
with the host's native GCC (`-m64`), NASM in ELF64 mode, and GNU ld. No
cross-compiler is required. Boot uses Multiboot2 only (BIOS and UEFI through
GRUB). The tree builds on the `v0.64-vfs-baseline` tag and includes the native
32bpp desktop GUI, window manager, File Manager, System/Debug Viewer, and the
QMP regression harness.

## Prerequisites

### Ubuntu/Debian (or WSL)

For the standard `make` build:

```bash
sudo apt update
sudo apt install -y \
  build-essential \
  nasm \
  xorriso \
  grub-pc-bin \
  grub-common \
  mtools \
  tar \
  python3 \
  qemu-system-x86 \
  ovmf
```

For the dual-boot ISO script (`tools_build_dualboot_iso.sh`), also install:

```bash
sudo apt install -y \
  grub-efi-amd64-bin \
  openssl \
  sbsigntool \
  shim-signed
```

The dual-boot script needs GRUB's `i386-pc` and `x86_64-efi` module directories
and signed shim/MokManager files (defaults: `/usr/lib/grub/i386-pc`,
`/usr/lib/grub/x86_64-efi`, `/usr/lib/shim`). It auto-detects the shim and
MokManager filenames used by different Ubuntu releases.

### Toolchain notes

| Tool | Purpose |
|------|---------|
| `gcc` / `ld` | Compile `-m64` freestanding C and link ELF64 (`build-essential`) |
| `nasm` | Assemble 64-bit `.asm` sources (`-f elf64`) |
| `make` | Build orchestration |
| `grub-file` | Validate the Multiboot2 header (`--is-x86-multiboot2`) |
| `grub-mkrescue` | Build bootable BIOS/UEFI ISO images |
| `grub-mkimage` | Build BIOS/UEFI GRUB core images in the dual-boot script |
| `xorriso` | ISO backend for GRUB |
| `mtools` (`mformat`, `mmd`, `mcopy`) | FAT ESP and GUI FAT12/16/32 fixture image creation |
| `python3` | QMP GUI test harness and fixture payload generation |
| `openssl`, `sbsign`, `sbverify` | MOK key generation, GRUB signing, verification |
| `shim-signed` | Microsoft-signed shim and MokManager binaries |
| `qemu-system-x86_64` | Testing in QEMU (`qemu-system-x86`) |
| `ovmf` | UEFI testing firmware (`OVMF_CODE_4M.fd` + `OVMF_VARS_4M.fd` or `OVMF.fd`) |

### Windows (WSL)

Use WSL (Ubuntu) and follow the Ubuntu/Debian steps inside WSL.

## Building

### Kernel + BIOS-only ISO (`make`)

```bash
make clean && make
```

This will:

1. Assemble `.asm` sources with `nasm -f elf64` into `build/*.o`.
2. Compile C sources with `gcc -m64 -mcmodel=small -mno-red-zone
   -mgeneral-regs-only -std=gnu99 -ffreestanding -fno-pie -fno-pic
   -fno-stack-protector -fno-builtin -Wall -Wextra -Werror` into `build/*.o`.
3. Package the tracked fixture files under `tools/ramdisk/` into a
   deterministic USTAR archive at `build/initrd.tar` with `tools/mkramdisk.sh`.
4. Link `autismos.bin` with `ld -m elf_x86_64 -z max-page-size=0x1000 -T
   boot/linker.ld -nostdlib -z noexecstack`.
5. Validate the Multiboot2 header with
   `grub-file --is-x86-multiboot2 autismos.bin`.
6. Build a BIOS-only `autismos.iso` with GRUB containing the kernel, ramdisk
   (`module2 /boot/initrd.tar initrd`), and `boot/grub.cfg`.

Compiler warnings are fatal (`-Werror`); missing GRUB tools fail the build.

### Dual-boot BIOS + UEFI ISO (`tools_build_dualboot_iso.sh`)

This is the build used by GitHub Actions (`main.yml`) and the release workflow:

```bash
bash tools_build_dualboot_iso.sh
```

It runs `make`, stages the kernel and `build/initrd.tar`, and produces a single
`autismos.iso` at the repository root with:

- BIOS El Torito boot (`grub-mkimage -O i386-pc-eltorito`),
- UEFI boot through a FAT ESP containing shim, MOK-signed GRUB, and the ISO
  payload (`multiboot2 /boot/autismos.bin`, `module2 /boot/initrd.tar initrd`).

The script also creates the Secure Boot chain artifacts under `build/uefi/`
(git-ignored):

| Path | Purpose |
|------|---------|
| `build/uefi/MOK.key` | MOK private key — keep private; reused to re-sign GRUB |
| `build/uefi/MOK.pem` / `MOK.der` | MOK certificate; `MOK.der` is shipped in the ISO root |
| `build/uefi/sbat.csv` | SBAT metadata embedded in GRUB |
| `build/uefi/shimx64.efi`, `mmx64.efi` | Signed shim and MokManager copied from the distro |
| `build/uefi/grubx64.efi` | MOK-signed UEFI GRUB image |
| `build/uefi/efi.img` | FAT EFI System Partition image |
| `build/uefi/isodir/` | ISO staging directory |

Configurable environment variables: `OUT_DIR` (default `build/uefi`),
`MOK_EMAIL` (default `ali@3lyly0.dev`), `SHIM_DIR`, `GRUB_PC_DIR`,
`GRUB_EFI_DIR`, `SHIM_EFI_SRC`, and `MM_EFI_SRC`.

> **Known Secure Boot limitation:** the signing chain builds and verifies
> (`sbverify` reports OK), but **Secure Boot ON cannot boot the kernel with
> stock GRUB 2.14**. The kernel is an unsigned ELF loaded via `multiboot2`, so
> GRUB's `shim_lock` rejects it; OVMF's Secure Boot strict-NX relocator also
> faults on the unpatched GRUB image. **Boot with Secure Boot OFF** (unsigned
> OVMF UEFI works). MOK enrollment is only useful for testing the shim/GRUB
> handoff until the kernel can be signed or the loader changed.

### Clean and optional probe

```bash
make clean
```

Removes `build/`, `isodir/`, `autismos.bin`, and `autismos.iso`. This also
deletes `build/uefi/MOK.key`; back it up if you need to keep the same signing
key.

`make probe64` builds a standalone Multiboot2 long-mode boot probe under
`build/` (not part of the main image).

### Makefile variables

| Variable | Value | Purpose |
|----------|-------|---------|
| `CC` | `gcc` | C compiler |
| `LD` | `ld` | Linker |
| `NASM` | `nasm` | Assembler |
| `GRUB` | `grub-mkrescue` | ISO creation |
| `CC_FLAGS` | `-Iinclude -I/usr/include/x86_64-linux-gnu -m64 -mcmodel=small -mno-red-zone -mgeneral-regs-only -std=gnu99 -ffreestanding -fno-pie -fno-pic -fno-stack-protector -fno-builtin -Wall -Wextra -Werror` | C compile flags |
| `LD_FLAGS` | `-m elf_x86_64 -z max-page-size=0x1000 -T boot/linker.ld -nostdlib -z noexecstack` | Link flags |
| `ASM_FLAGS` | `-f elf64` | NASM output format |

The `/usr/include/x86_64-linux-gnu` include path provides Debian/Ubuntu
freestanding header locations; override `INCLUDE` on other distros if needed.

## Output Files

| File | Description |
|------|-------------|
| `autismos.bin` | Linked ELF64 Multiboot2 kernel (`_start` entry, load address `0x100000`) |
| `build/initrd.tar` | Deterministic USTAR ramdisk fixture module |
| `autismos.iso` | Bootable ISO (BIOS-only from `make`; BIOS + UEFI from the dual-boot script) |
| `build/` | Intermediate objects, ramdisk, and dual-boot artifacts (`build/uefi/`) |

## Running

### QEMU: BIOS

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -serial stdio
```

Add `-display gtk,zoom-to-fit=on` for a larger window. `qemu-system-i386` also
works for BIOS boot. Kernel diagnostics go to COM1 (`-serial stdio` or
`-serial file:build/qemu-bios.log`).

### QEMU: UEFI with OVMF (Secure Boot OFF)

Install `ovmf`; firmware paths vary by distribution. Simple `-bios` form:

```bash
qemu-system-x86_64 -m 1024 -bios /usr/share/ovmf/OVMF.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

Or with 4 MiB pflash images (copy VARS first so it is writable):

```bash
cp /usr/share/OVMF/OVMF_VARS_4M.fd build/OVMF_VARS.fd
qemu-system-x86_64 -m 1024 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
  -cdrom autismos.iso -boot d -serial stdio
```

Use non-Secure-Boot OVMF firmware; **do not enable Secure Boot** for the
current unsigned kernel.

### QEMU: xHCI USB keyboard and mouse

```bash
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d \
  -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 \
  -device usb-mouse,bus=xhci.0 -serial stdio
```

The serial log should show `USB: keyboard READY`, `USB: mouse READY`, and
`[xHCI] ctrls=1 active=1 rdy=2 kbd=1 mse=1`. QEMU monitor `device_del`/
`device_add` can test hot-unplug/replug.

### QEMU: FAT fixture disk (legacy IDE PIO)

Generate deterministic FAT12, FAT16, and FAT32 fixture images with the helper
script (requires `mtools`, `python3`, and `truncate`):

```bash
bash tools/make_gui_fixtures.sh
# -> build/fat12.img (1440K), build/fat16.img (32M), build/fat32.img (64M)
```

Each image contains the same GUI fixtures: root entries `etc/`, `nested/`,
`empty/`, and `big.bin` (5000-byte pattern); `/etc/hello.txt` (24 bytes);
`/nested/file.txt`; `/nested/long.txt` (5000 bytes, preview truncates at 4096);
and `/nested/large/` with 300 entries (File Manager caps listings at 256).

```bash
qemu-system-x86_64 -m 1024 -hda build/fat32.img -cdrom autismos.iso \
  -boot d -serial stdio
```

The kernel mounts the disk read-only at `/mnt/fat` and logs `ATA: ata0m ...`,
`FAT32 mount ok`, the root listing, read checks (`FAT: /etc/hello.txt size=24
read=PASS`, `FAT: /big.bin size=5000 pattern=PASS`), and error-path checks
(`missing -> -ENOENT`, `open dir -> -EISDIR`, `write open -> -EROFS`).

### Sparse 6 GiB test (>4 GiB memory)

The host may have less than 6 GiB RAM, so use a sparse memory backend. Create
an empty backing file and pass `prealloc=off`; QEMU only allocates touched
pages. For example:

```bash
truncate -s 6G build/sparse6g.bin
qemu-system-x86_64 -m 6G \
  -object memory-backend-file,id=mem,size=6G,mem-path=build/sparse6g.bin,prealloc=off \
  -machine pc,memory-backend=mem -cdrom autismos.iso -boot d \
  -serial file:build/qemu-6g.log -display none
```

Use `-machine q35` for the q35 variant and delete the temporary backing file
afterward. Logs should show `PMM: highest_addr` above 4 GiB, `total=free+used`,
`PAGING: ... enabled`, and `VFS: PASS` without page faults.

### Real hardware (advanced)

1. Verify the target device, then write `autismos.iso` directly (DD mode) to a
   USB drive:
   ```bash
   lsblk
   sudo dd if=autismos.iso of=/dev/sdX bs=4M status=progress conv=fsync && sync
   ```
2. Boot in UEFI mode with **Secure Boot OFF**.
3. The current baseline was verified booting UEFI to the desktop on an ASUS TUF
   B450-PLUS II (Secure Boot OFF, CSM off, DD-mode USB). Serial output was not
   captured because the board's COM1 header was not fitted.

> **Warning:** Writing to a USB device is destructive. Boot only on hardware
> you can recover. Manual B450 re-tests with the tagged ISO and physical
> hotplug/soak checks are deferred (see caveats below).

## GUI Verification with QMP

`tools/qmp_gui.py` is a standard-library Python harness that launches QEMU
headless (`-display none -qmp unix:... -serial file:...`), waits on serial-log
markers, sends mouse/keyboard events through QMP, captures native PPM
screendumps, checks pixel/region assertions, tracks GUI allocation stats, and
fails on fatal serial markers or allocation failures. Run it from the repo root
after `make clean && make` and `bash tools/make_gui_fixtures.sh`.

```bash
python3 tools/qmp_gui.py run --boot <bios|xhci|fat|uefi> \
  --name <run-name> --script tools/qemu_scripts/<script>.qmp [--timeout 30]
```

Useful options and environment variables:

| Option / variable | Meaning |
|-------------------|---------|
| `--boot bios` | QEMU `pc` with the BIOS ISO and a 1280x800x32 linear framebuffer |
| `--boot xhci` | BIOS boot plus `qemu-xhci`, USB keyboard, and USB mouse |
| `--boot fat` | BIOS boot with the `FAT_IMAGE` disk attached as `-hda` |
| `--boot uefi` | OVMF UEFI boot (auto-detects 4M pflash or single-file OVMF); optional `FAT_IMAGE` is also attached |
| `--memory N` | QEMU RAM in MiB (default `1024`; matrix uses `256` and `16`) |
| `--timeout S` | Wait timeout for script `wait`/`marker` operations (default `30`; use `600` for the soak) |
| `--shot PATH` / `--marker TEXT` | Extra final screendump / marker check |
| `FAT_IMAGE=build/fatXX.img` | FAT fixture disk attached to `fat` or `uefi` boots |
| `--no-clean-check` | Skip fatal-marker/allocation-failure scan (debugging only) |

Each run writes `build/gui-tests/<name>/serial.log`, `final.ppm`, and any
screenshots requested by the script. A passing run prints
`[qmp] PASS <name> serial=...`; failures print the script line, missing marker,
failed assertion, or serial fatal marker.

### Regression matrix

Run these after `make clean && make` (warning-free `-Werror` build) and after
generating fixtures with `bash tools/make_gui_fixtures.sh`:

```bash
# Core desktop GUI matrix: BIOS, xHCI USB input, and OVMF UEFI.
python3 tools/qmp_gui.py run --boot bios  --name final-smoke-bios --script tools/qemu_scripts/final_smoke.qmp
python3 tools/qmp_gui.py run --boot xhci  --name final-smoke-xhci --script tools/qemu_scripts/final_smoke.qmp
python3 tools/qmp_gui.py run --boot uefi  --name final-smoke-uefi --script tools/qemu_scripts/final_smoke.qmp

# File Manager on each real FAT backend.
FAT_IMAGE=build/fat12.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat12 --script tools/qemu_scripts/final_file_manager.qmp
FAT_IMAGE=build/fat16.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat16 --script tools/qemu_scripts/final_file_manager.qmp
FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot fat --name final-fm-fat32 --script tools/qemu_scripts/final_file_manager.qmp

# Low-memory (-m 256) GUI run and graceful budget refusal (-m 16).
python3 tools/qmp_gui.py run --boot bios --memory 256 --name lowmem --script tools/qemu_scripts/low_memory.qmp
python3 tools/qmp_gui.py run --boot bios --memory 16  --name budget-refusal --script tools/qemu_scripts/budget_refusal.qmp

# 5-minute soak (BIOS/FAT and OVMF UEFI/FAT).
FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot fat  --name soak-bios --script tools/qemu_scripts/soak_5m.qmp --timeout 600
FAT_IMAGE=build/fat32.img python3 tools/qmp_gui.py run --boot uefi --name soak-uefi --script tools/qemu_scripts/soak_5m.qmp --timeout 600
```

What the matrix verifies:

- `final_smoke.qmp`: retained-surface desktop, File Manager + System/Debug
  Viewer launch, all viewer tabs, refresh and theme-cycle controls, theme
  cycle, window drag/resize/maximize/restore, close lifecycle, allocation
  return to boot baseline, idle zero-present check, and frame stats.
- `final_file_manager.qmp`: ramdisk `/` and `/mnt/fat` navigation, text/hex
  preview, 4096-byte truncation, 5000-byte/long preview handling, 300-entry
  directory capped at 256, repeated previews over 40+ opens (fd reuse),
  close/reopen cleanup.
- `low_memory.qmp`: GUI operation and allocator return-to-baseline under
  `-m 256` (budget `33538048` bytes).
- `budget_refusal.qmp`: with `-m 16`, budget is clamped to 2 MiB and the
  4,096,000-byte backbuffer is refused cleanly:
  `[gfx] backbuffer allocation failed width=1280 height=800 bytes=4096000 budget=2097152; GUI disabled`,
  followed by `[gfx] alloc op=backbuffer-failed ... fails=1` and continuing
  `VFS: PASS` / `WM: selftest PASS` without panic.
- `soak_5m.qmp`: 5+ minute mixed workload (cursor trail checks, 34 File
  Manager FAT navigation/preview cycles, 16 viewer tab-bar cycles, 3 full F2
  theme cycles, repeated refreshes, 30 resize round-trips, 20 titlebar drag
  round-trips, 8 fast drag pairs), allocation baseline checks around the loops,
  final close baseline check, idle zero-present check, and aggregate operation
  count assertions (each viewer tab visited at least 15 times).

Older focused scripts are also available: `wm_smoke.qmp`, `multiwindow.qmp`,
`file_manager.qmp`, `file_manager_nofat.qmp`, `theme_cycle.qmp`,
`cursor_smoke.qmp`, `input_source.qmp`, and `input_source_ps2.qmp`.

### QMP script language

Scripts are line-oriented (comments start with `#`; `repeat N` / `endrepeat`
blocks nest):

- Waits: `wait <serial text>`, `sleep <ms>`, `expect <text>`,
  `expect-count <n> <text>`, `expect-at-least <n> <text>`,
  `expect-clean`.
- Compositor/allocation checks: `count-mark [tag] <text>`,
  `count-same [tag] <text>`, `alloc-mark <tag>`, `alloc-equal <tag>`,
  `alloc-fails-zero`, `allow-warning <text>`.
- Input: `move <dx> <dy>`, `move-steps <dx> <dy> <steps>`,
  `click <left|right|middle>`, `doubleclick <...>`, `drag <button> <dx> <dy>
  <steps> <delay>`, `key <qcode>`, `wheel <±n>`.
- Screenshots/assertions: `shot <file.ppm>`,
  `assert-pixel <file> <x> <y> <rrggbb> [tol]`,
  `assert-nonuniform <file> <x> <y> <w> <h>`,
  `assert-region-equal|assert-region-differs <a.ppm> <b.ppm> <x> <y> <w> <h> [tol]`.

The harness checks for fatal markers such as `KERNEL PANIC`, `PAGE FAULT`,
heap corruption, `selftest FAIL`, `VFS: FAIL`, FAT check failures, and nonzero
GUI allocation failures (`alloc-equal` compares the latest `[gfx] alloc` line
against a saved mark). Use `allow-warning backbuffer allocation failed` only in
the budget-refusal test.

### Screenshot workflow

Scripts write native 1280x800 P6 PPM images into the run directory (for example
`build/gui-tests/final-smoke-bios/final-both.ppm`). View them with any image
viewer or convert them on the host, for example:

```bash
python3 -c "from PIL import Image; Image.open('build/gui-tests/final-smoke-bios/final-both.ppm').save('/tmp/final-both.png')"
```

or with ImageMagick `convert build/gui-tests/.../final-both.ppm final-both.png`.
Interactive QEMU runs can also capture the live framebuffer via the monitor
`screendump build/screen.ppm`.

## Debugging

### Serial output and selftests

- `debug_print()` / `debug_print_hex64()` write COM1 only; boot selftests, VFS,
  FAT, ramdisk, storage, and xHCI diagnostics use this serial-only path.
- `print()` writes both the graphical text output and COM1 (panic/exception and
  legacy console paths).
- The visible boot splash shows only clean status lines (CPU/mode, memory,
  display, storage/VFS, USB/input, starting desktop), not selftest detail.
- Boot selftests print `VFS: selftest PASS`, `BLK: selftest PASS`,
  `ramdisk: parser selftest PASS` / `ramdisk: VFS stat/open/read/readdir PASS`
  (when a ramdisk module is present), `GFX: selftest PASS`, `GFX: scene selftest
  PASS`, `GFX: backend selftest PASS`, `INPUT: selftest PASS`, `[fm] selftest
  PASS`, `SYSMON: selftest PASS`, `WM: selftest PASS`, `GUI: damage selftest
  PASS`, `GUI: widget selftest PASS`, and `POINTER: selftest PASS`. A VFS demo
  failure does not panic; a missing/unsupported framebuffer or over-budget
  backbuffer logs `GUI disabled` and continues.
- GUI serial lines to expect on a normal boot include
  `GFX: alloc budget=<bytes>`, `[gfx] display 1280x800 pitch=5120 bpp=32
  framebuffer=yes budget=<bytes> backbuffer=<addr> bytes=0x3e8000`,
  `[app] registered=2`, `[gfx] alloc op=baseline current=<bytes> pages=<n>
  peak=<bytes> allocs=<n> fails=0`, `[gui] theme=default-dark`, and periodic
  `[gui] frame=<n> fps=<n> avg_ms=<n> max_ms=<n> ...` lines.
- FAT errors such as `FAT: mount failed` or `read=-EIO (chain error)` are
  expected negative-path diagnostics, not kernel faults. On BIOS ATA/FAT boots
  a single `WARNING: Unhandled interrupt 0x0000002E` (IRQ14) is harmless and
  expected.

### QEMU monitor

Use `Ctrl+Alt+2` (or `-monitor stdio`) for monitor commands:

- `info registers` — CPU registers.
- `info mem` — active page mappings (shows identity RAM and uncached MMIO).
- `xp /16gx 0x100000` — examine memory.
- `screendump build/screen.ppm` — capture the framebuffer.

### GDB remote debugging

```bash
# Terminal 1: start QEMU with GDB stub and paused CPU
qemu-system-x86_64 -m 1024 -cdrom autismos.iso -boot d -s -S

# Terminal 2
gdb autismos.bin
(gdb) target remote :1234
(gdb) break kmain
(gdb) continue
```

## Known Caveats and Deferred Validation

- **Secure Boot ON is unsupported:** use Secure Boot OFF for UEFI. The signing
  chain builds/verifies, but stock GRUB 2.14 `shim_lock` rejects the unsigned
  ELF kernel and OVMF's Secure Boot strict-NX relocator faults.
- **Harmless IRQ14 warning:** BIOS ATA/FAT boots can log one
  `WARNING: Unhandled interrupt 0x0000002E` (IRQ14, legacy ATA primary). ATA PIO
  is polled and bounded and IRQ14 has no handler, so this is harmless and never
  a storm; non-ATA/UEFI/soak logs are clean. Optional cleanup: mask IRQ14 or
  register a no-op handler.
- **PS/2 input queue in QMP scripts:** QEMU's emulated i8042 queue is only 16
  bytes, so a single large relative mouse move can be lost before the guest
  services IRQ12. QMP scripts split long moves into `move` chunks of about
  120–127 counts with short `sleep`s, and place short sleeps before clicks and
  drags so hover/press events land on the intended widget. This is a test
  harness/timing constraint, not a desktop input defect.
- **Soak scope:** the 5-minute mixed GUI soak (`soak_5m.qmp`) is verified on
  BIOS/FAT and OVMF UEFI/FAT under QEMU; 30-minute QEMU/real-hardware soaks and
  physical 5x warm/cold reboot and hotplug cycles remain manual/deferred.
- **Deferred/manual:** re-testing the `v0.64-vfs-baseline` ISO on the B450
  (UEFI and Legacy/CSM) and physical hotplug cycles. Real-hardware AHCI/USB-MSC
  FAT access, ISO9660/ATAPI, FAT writes, ring-3 process runtime, a userspace
  graphics service/protocol, and networking initialization are future work.

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `grub-file`/`grub-mkrescue` fails in `make` | Install `grub-common`, `grub-pc-bin`, `xorriso`, `mtools` |
| Dual-boot script fails preflight | Install `grub-efi-amd64-bin`, `openssl`, `sbsigntool`, `shim-signed`; check `SHIM_DIR`/`GRUB_*_DIR` |
| Script cannot find shim/MokManager | Override `SHIM_EFI_SRC` and `MM_EFI_SRC`, or set `SHIM_DIR` |
| UEFI boot fails under Secure Boot | Disable Secure Boot in firmware/QEMU; the unsigned kernel cannot load under stock GRUB `shim_lock` |
| UEFI boot drops to GRUB/MOK prompt | Use non-Secure-Boot OVMF; MOK enrollment alone does not bypass the unsigned-kernel limitation |
| QEMU exits immediately | Ensure `autismos.iso` exists and the `-cdrom` path is correct |
| 6 GiB QEMU test fails to allocate memory | Use the sparse `memory-backend-file,prealloc=off` setup above |
| A single `Unhandled interrupt 0x0000002E` appears on BIOS ATA boot | Expected harmless IRQ14 warning; verify it appears only once and boot/read checks pass |
| QMP run times out waiting for a marker in the soak | Pass `--timeout 600`; the default wait timeout is 30 s |
| QMP pointer drags/clicks land on the wrong place | Split long moves into chunks ≤127 counts with sleeps before drag/click (see PS/2 queue caveat) |
| UEFI QMP run reports `OVMF firmware not found` | Install `ovmf` (`OVMF_CODE_4M.fd`/`OVMF_VARS_4M.fd` or `OVMF.fd`) |
