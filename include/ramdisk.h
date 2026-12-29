#ifndef RAMDISK_H
#define RAMDISK_H

/*
 * AutismOS read-only ramdisk backend (Step 3.3).
 *
 * A boot-media module (Multiboot2 cmdline name "initrd" or "bootfs") is
 * interpreted as a validated USTAR tar archive.  The parser builds an
 * in-memory directory tree whose file contents reference the reserved module
 * bytes directly (no copy); the backend is mounted read-only at "/".
 */

#include <stdint.h>
#include <stddef.h>
#include "vfs.h"

/*
 * Discover the boot module ("initrd", falling back to "bootfs"), validate and
 * parse it as USTAR tar, print `ramdisk: N files, M dirs`, and mount the
 * backend at "/".  If no module is present, prints `VFS: no bootfs` and
 * returns -ENOENT so the kernel can continue booting without a root ramdisk.
 * Returns VFS_OK on a successful mount or a negative errno.
 */
int ramdisk_boot_init(void);

/*
 * Run parser edge/negative tests plus VFS stat/open/read/readdir checks over
 * the mounted fixture archive.  Returns VFS_OK on pass.
 */
int ramdisk_selftest(void);

#endif /* RAMDISK_H */
