#ifndef AUTISMOS_BLOCKDEV_H
#define AUTISMOS_BLOCKDEV_H

/*
 * AutismOS block-device abstraction — read-only registry (Step 3.2).
 *
 * Single-address-space, synchronous, polling-only block layer.  It is a
 * registry plus a bounds/overflow-checked sector-read dispatcher; it never
 * allocates buffers and never caches sectors (each filesystem keeps its own
 * sector buffer).  Never call block I/O from IRQ context.
 *
 * Error conventions:
 *   - VFS_OK (0) on complete success.
 *   - -EINVAL for invalid arguments or arithmetic overflow in lba + count.
 *   - -EIO when the request is beyond sector_count or the backend reports an
 *     I/O error (including a positive/partial backend return).
 *   - -EROFS for any write attempt.
 * "Device not found" is distinct: blk_find() returns NULL; blk_read() with a
 * NULL/invalid device returns -EINVAL.
 */

#include <stdint.h>
#include <stddef.h>
#include "types.h"
#include "errno.h"

#define BLK_NAME_MAX       16
#define BLK_MAX_DEVICES    8

#define BLK_SECTOR_512     512u
#define BLK_SECTOR_2048    2048u
#define BLK_SECTOR_4096    4096u

typedef struct blkdev blkdev_t;

typedef struct blkdev {
    char name[BLK_NAME_MAX];    /* NUL-terminated stable device name */
    uint32_t sector_size;       /* BLK_SECTOR_512 / 2048 / 4096 */
    uint64_t sector_count;      /* number of sectors, must be > 0 */
    int read_only;              /* nonzero = read-only (enforced) */
    /*
     * Read count sectors starting at lba into buf (buf must hold at least
     * count * sector_size bytes).  Must return VFS_OK only when all requested
     * sectors were transferred; otherwise a negative errno.  Partial reads
     * must be reported as errors, never as success.
     */
    int (*read)(blkdev_t *blk, uint64_t lba, uint64_t count, void *buf);
    void *ctx;                  /* backend private context */
} blkdev_t;

/* Reset the block-device registry (clears all registered devices). */
void blk_init(void);

/*
 * Register a read-only device.  The blkdev_t must remain valid for the
 * kernel lifetime (static/global storage).
 * Returns VFS_OK, -EINVAL (bad fields), -ENAMETOOLONG (name not NUL-terminated
 * within BLK_NAME_MAX), -EROFS (read_only is false), -EEXIST (duplicate name),
 * or -ENOSPC (registry full).
 */
int blk_register(blkdev_t *dev);

/* Return the device with the given name, or NULL if no such device exists. */
blkdev_t *blk_find(const char *name);

/*
 * Read count sectors starting at lba into buf.
 * count == 0 succeeds as a no-op without calling the backend (buf may be
 * NULL).  On success returns VFS_OK only after the complete request; never
 * returns a partial byte/sector count.
 */
int blk_read(blkdev_t *blk, uint64_t lba, uint64_t count, void *buf);

/* Writes are not supported in this milestone: always -EROFS (or -EINVAL for NULL blk). */
int blk_write(blkdev_t *blk, uint64_t lba, uint64_t count, const void *buf);

/* Total addressable bytes; returns 0 for NULL or if sector_count * sector_size overflows. */
static inline uint64_t blk_size_bytes(const blkdev_t *blk) {
    if (!blk || blk->sector_size == 0)
        return 0;
    if (blk->sector_count > (UINT64_MAX / (uint64_t)blk->sector_size))
        return 0;
    return blk->sector_count * (uint64_t)blk->sector_size;
}

/* In-kernel self-test with a RAM-backed fake block device.  Returns VFS_OK on pass. */
int blk_selftest(void);

#endif /* AUTISMOS_BLOCKDEV_H */
