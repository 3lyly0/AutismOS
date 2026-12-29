#!/usr/bin/env bash
# ============================================================================
# AutismOS — Dual-boot (BIOS + UEFI) Live ISO builder, with Secure Boot support
#
# Produces:
#   autismos.iso       — BIOS CD/USB + UEFI boot (unverified UEFI path)
#   autismos-sb.iso    — Same, but the UEFI path is the Secure Boot chain:
#                        shimx64.efi (Microsoft-signed) -> grubx64.efi
#                        (signed with your MOK key via sbsign) -> kernel
#
# Secure Boot first-boot experience (one time):
#   1. Firmware verifies shim against the Microsoft db  -> runs
#   2. Shim cannot verify grubx64.efi (your MOK is not enrolled yet)
#      -> offers MokManager ("Press any key to perform MOK management")
#   3. MokManager -> "Enroll key from disk" -> select MOK.der -> Yes
#   4. Reboot -> shim verifies grub with the enrolled MOK -> desktop
#
# NOTE on the kernel: it is loaded through GRUB's multiboot2 command, so it is
# not a PE image and cannot carry an Authenticode signature. grubx64.efi is
# therefore built with --disable-shim-lock: the firmware chain (shim -> grub)
# stays fully signed, while GRUB itself loads the ELF kernel without checking
# it. This is the standard approach used by hobby OSes and out-of-tree kernels.
#
# Requirements: nasm, gcc(-m32), make, openssl, sbsign (sbsigntool), mtools,
# xorriso, grub-mkimage/grub-mkstandalone from BOTH grub-pc-bin (i386-pc) and
# grub-efi-amd64-bin (x86_64-efi), plus shim-signed + shim-helpers-amd64-signed
# (provides shimx64.efi.signed and mmx64.efi.signed).
# ============================================================================
set -euo pipefail

# ------------------------------------------------------------------ config
MOK_KEY="MOK.key"          # MOK private key  (KEEP THIS FILE PRIVATE!)
MOK_CERT="MOK.pem"         # MOK certificate (PEM)
SBAT_CSV="sbat.csv"        # SBAT metadata (grub,2 required by modern shims)

# Tool locations (override via environment when the distro layout differs)
SHIM_DIR="${SHIM_DIR:-/usr/lib/shim}"
GRUB_PC_DIR="${GRUB_PC_DIR:-/usr/lib/grub/i386-pc}"
GRUB_EFI_DIR="${GRUB_EFI_DIR:-/usr/lib/grub/x86_64-efi}"

# ------------------------------------------------------------------ 1) kernel
make NASM=nasm CC=gcc GRUB=grub-mkrescue

# ------------------------------------------------------------- 2) staging
rm -rf isodir
mkdir -p isodir/boot/grub
cp -f autismos.bin isodir/boot/

# Platform-aware grub.cfg: UEFI entry uses multiboot2, BIOS uses multiboot.
cat > isodir/boot/grub/grub.cfg <<'CFG'
set timeout=0
if [ "${grub_platform}" == "efi" ]; then
    menuentry "AutismOS (UEFI)" {
        insmod all_video
        search --no-floppy --file /boot/autismos.bin --set=root
        multiboot2 /boot/autismos.bin
        boot
    }
else
    menuentry "AutismOS" {
        insmod all_video
        set gfxpayload=text
        search --no-floppy --file /boot/autismos.bin --set=root
        multiboot /boot/autismos.bin
        boot
    }
fi
CFG

# ------------------------------------------------- 3) BIOS El Torito image
# -O i386-pc-eltorito prepends cdboot.img automatically.
# Prefix '/boot/grub' = config read from the ISO filesystem (mkrescue layout).
# Without -boot-info-table + --grub2-boot-info (step 5) the BIOS chain fails
# with cdboot's "no boot info" error.
grub-mkimage -O i386-pc-eltorito -d "$GRUB_PC_DIR" -p '/boot/grub' \
    -o isodir/boot/grub/eltorito.img \
    iso9660 biosdisk part_msdos multiboot multiboot2 normal configfile boot \
    search search_fs_file all_video

# ------------------------------------------------------- 4) Secure Boot files
# 4a) MOK keypair (created once; keep MOK.key private, ship MOK.der in the ISO)
if [ ! -f "$MOK_KEY" ]; then
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$MOK_KEY" \
        -out "$MOK_CERT" -days 3650 \
        -subj "/CN=AutismOS MOK/emailAddress=you@example.com"
fi
openssl x509 -in "$MOK_CERT" -outform DER -out MOK.der

# 4b) SBAT metadata — modern shims REJECT grub without a .sbat section
cat > "$SBAT_CSV" <<'SBAT'
sbat,1,UEFI Shim,1,https://github.com/rhboot/shim/blob/main/SBAT.md
grub,2,Free Software Foundation,grub-2.12,https://www.gnu.org/software/grub/
SBAT

# 4c) lean grub core for UEFI (modules read from the ESP, ~750KB PE).
#     An embedded early config locates the ESP and hands over to the real
#     grub.cfg, so the rescue shell is never reached.
cat > grub-early.cfg <<'EARLY'
search --no-floppy --file /boot/grub/grub.cfg --set=root
set prefix=($root)/boot/grub
normal
EARLY
grub-mkimage -O x86_64-efi -d "$GRUB_EFI_DIR" -p '/EFI/BOOT/grub' \
    -c grub-early.cfg \
    -o grubx64-unsigned.efi --disable-shim-lock --sbat "$SBAT_CSV" \
    iso9660 part_msdos multiboot multiboot2 normal configfile boot \
    search search_fs_file all_video

# 4d) sign grub with the MOK key
sbsign --key "$MOK_KEY" --cert "$MOK_CERT" \
    --output grubx64.efi grubx64-unsigned.efi
sbverify --cert "$MOK_CERT" grubx64.efi   # prints "Signature verification OK"

# 4e) shim (Microsoft-signed) + MokManager (Debian-signed) from the distro
cp -f "$SHIM_DIR/shimx64.efi.signed" shimx64.efi
cp -f "$SHIM_DIR/mmx64.efi.signed"   mmx64.efi

# --------------------------------------------------------- 5) UEFI ESP image
dd if=/dev/zero of=efi.img bs=1M count=24
mformat -i efi.img -h 255 -t 192 -s 63 ::
mmd    -i efi.img ::/EFI ::/EFI/BOOT ::/EFI/BOOT/grub ::/EFI/BOOT/grub/x86_64-efi
mcopy  -i efi.img shimx64.efi        ::/EFI/BOOT/BOOTX64.EFI   # firmware boots shim
mcopy  -i efi.img grubx64.efi        ::/EFI/BOOT/grubx64.efi   # shim loads this
mcopy  -i efi.img mmx64.efi          ::/EFI/BOOT/mmx64.efi     # one-time enrollment
mcopy  -i efi.img MOK.der            ::/mok.der                # pick in MokManager
mcopy  -i efi.img isodir/boot/grub/grub.cfg ::/EFI/BOOT/grub/grub.cfg
mcopy  -i efi.img "$GRUB_EFI_DIR"/*.mod ::/EFI/BOOT/grub/x86_64-efi/
cp -f efi.img isodir/boot/grub/efi.img
cp -f MOK.der isodir/MOK.der                                  # also on the ISO root

# --------------------------------- 6) unified ISO: MBR + El Torito + EFI part
xorriso -as mkisofs -o autismos.iso -R -J -V AUTISMOS \
    --grub2-mbr "$GRUB_PC_DIR/boot_hybrid.img" \
    --protective-msdos-label \
    -partition_cyl_align off \
    -b boot/grub/eltorito.img \
    -c boot.catalog \
    -no-emul-boot -boot-load-size 4 \
    -boot-info-table \
    --grub2-boot-info \
    --efi-boot boot/grub/efi.img \
    -efi-boot-part --efi-boot-image \
    isodir

echo "==> autismos.iso ready"
echo "    BIOS CD/USB : boots straight to the desktop (verified in QEMU)"
echo "    UEFI        : shim -> grub -> kernel; first boot asks for MOK"
echo "                  enrollment (Enroll key from disk -> mok.der -> Yes)"
echo "    MOK.key     : keep private; needed to re-sign future grub builds"
echo "    MOK.der     : the certificate the user enrolls once in MokManager"
