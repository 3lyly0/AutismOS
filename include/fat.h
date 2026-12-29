#ifndef AUTISMOS_FAT_H
#define AUTISMOS_FAT_H

/*
 * AutismOS read-only FAT12/FAT16/FAT32 filesystem driver (Step 3.5).
 *
 * The driver uses only the block-device API (include/blockdev.h), parses the
 * BPB, validates the geometry, deterministically detects the FAT type by
 * cluster count, builds an in-memory directory tree (including VFAT long file
 * names with checksum validation), and mounts it read-only through the VFS.
 * All reads use only the first FAT copy; writes are rejected by the VFS layer
 * and this backend has no write callbacks.
 */

#include "blockdev.h"
#include "vfs.h"

/*
 * Parse and mount the FAT filesystem on dev at mountpoint.  Logs
 * `FAT12/16/32 mount ok (clusters=..., cluster_size=...)` on success.
 * Returns VFS_OK or a negative errno.
 */
int fat_mount(const char *mountpoint, blkdev_t *dev);

/*
 * Boot integration helper (Steps 3.5/3.6): look for a registered ATA block
 * device (ata0m/ata0s/ata1m/ata1s), mount it read-only at /mnt/fat, and run
 * bounded readdir/stat/read/error-path checks that print PASS/FAIL markers.
 * A missing or malformed disk is not fatal to boot; returns VFS_OK or a
 * negative errno.
 */
int fat_boot_init(void);

#endif /* AUTISMOS_FAT_H */
