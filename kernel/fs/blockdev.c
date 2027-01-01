#include "blockdev.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS block-device registry core.
 *
 * The registry stores pointers to caller-owned, static-lifetime blkdev_t
 * descriptors (bounded by BLK_MAX_DEVICES).  blk_read() validates arguments
 * and sector ranges before dispatching to the backend, propagates negative
 * errno values, and rejects positive/partial backend returns as -EIO.
 */

static blkdev_t *g_blkdevs[BLK_MAX_DEVICES];

static int blk_streq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static int blk_name_valid(const blkdev_t *dev) {
    if (dev->name[0] == '\0')
        return -EINVAL;
    for (size_t i = 0; i < BLK_NAME_MAX; i++) {
        if (dev->name[i] == '\0')
            return VFS_OK;
    }
    return -ENAMETOOLONG;
}

void blk_init(void) {
    memset(g_blkdevs, 0, sizeof(g_blkdevs));
}

int blk_register(blkdev_t *dev) {
    if (!dev)
        return -EINVAL;

    int rc = blk_name_valid(dev);
    if (rc != VFS_OK)
        return rc;

    if (dev->sector_size != BLK_SECTOR_512 &&
        dev->sector_size != BLK_SECTOR_2048 &&
        dev->sector_size != BLK_SECTOR_4096)
        return -EINVAL;

    if (dev->sector_count == 0)
        return -EINVAL;
    if (!dev->read)
        return -EINVAL;
    if (!dev->read_only)
        return -EROFS;

    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        if (g_blkdevs[i] && blk_streq(g_blkdevs[i]->name, dev->name))
            return -EEXIST;
    }

    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        if (!g_blkdevs[i]) {
            g_blkdevs[i] = dev;
            return VFS_OK;
        }
    }

    return -ENOSPC;
}

blkdev_t *blk_find(const char *name) {
    if (!name)
        return NULL;

    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        if (g_blkdevs[i] && blk_streq(g_blkdevs[i]->name, name))
            return g_blkdevs[i];
    }
    return NULL;
}

int blk_read(blkdev_t *blk, uint64_t lba, uint64_t count, void *buf) {
    if (!blk || !blk->read)
        return -EINVAL;
    if (count == 0)
        return VFS_OK;
    if (!buf)
        return -EINVAL;
    if (blk->sector_size == 0)
        return -EINVAL;

    /* Reject lba + count arithmetic overflow before any subtraction. */
    if (lba > UINT64_MAX - count)
        return -EINVAL;

    /* Range check: [lba, lba + count) must lie within [0, sector_count). */
    if (count > blk->sector_count)
        return -EIO;
    if (lba > blk->sector_count - count)
        return -EIO;

    int rc = blk->read(blk, lba, count, buf);
    if (rc == VFS_OK)
        return VFS_OK;
    return rc < 0 ? rc : -EIO; /* positive/partial backend return is an error */
}

int blk_write(blkdev_t *blk, uint64_t lba, uint64_t count, const void *buf) {
    (void)lba;
    (void)count;
    (void)buf;
    if (!blk)
        return -EINVAL;
    return -EROFS;
}

/* ============================================================================
 * In-kernel self-test (RAM-backed fake block device)
 * ============================================================================ */

#define BLK_TEST_SECTORS   8u
#define BLK_TEST_BYTES     (BLK_TEST_SECTORS * BLK_SECTOR_512)

typedef struct blk_test_ctx {
    uint8_t *data;
    size_t size_bytes;
    int calls;
    int fail_next;
    int partial_next;
} blk_test_ctx_t;

static uint8_t g_blk_test_ram[BLK_TEST_BYTES];
static uint8_t g_blk_test_buf[3 * BLK_SECTOR_512];

static uint8_t blk_test_pattern(size_t offset) {
    return (uint8_t)((offset * 37u + 11u) & 0xFFu);
}

static int blk_test_read(blkdev_t *blk, uint64_t lba, uint64_t count, void *buf) {
    blk_test_ctx_t *ctx = (blk_test_ctx_t *)blk->ctx;
    if (!ctx || !buf)
        return -EINVAL;
    ctx->calls++;

    if (ctx->fail_next) {
        ctx->fail_next = 0;
        return -EIO;
    }
    if (ctx->partial_next) {
        ctx->partial_next = 0;
        return 1; /* violates the 0-or-negative contract on purpose */
    }

    uint64_t offset = lba * (uint64_t)blk->sector_size;
    uint64_t bytes = count * (uint64_t)blk->sector_size;
    if (offset > ctx->size_bytes || bytes > ctx->size_bytes - offset)
        return -EIO;

    memcpy(buf, ctx->data + (size_t)offset, (size_t)bytes);
    return VFS_OK;
}

static int blk_test_verify(const uint8_t *buf, size_t len, size_t ram_offset) {
    if (ram_offset > BLK_TEST_BYTES || len > BLK_TEST_BYTES - ram_offset)
        return 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != blk_test_pattern(ram_offset + i))
            return 0;
    }
    return 1;
}

static int blk_selftest_fail(const char *what) {
    debug_print("BLK: selftest FAIL: ");
    debug_print(what);
    debug_print("\n");
    return -EIO;
}

#define BLK_SELFTEST_CHECK(cond, what) \
    do { \
        if (!(cond)) \
            return blk_selftest_fail(what); \
    } while (0)

int blk_selftest(void) {
    blkdev_t bad;
    blkdev_t dev;
    blkdev_t dup;
    blk_test_ctx_t ctx;

    for (size_t i = 0; i < sizeof(g_blk_test_ram); i++)
        g_blk_test_ram[i] = blk_test_pattern(i);

    memset(&ctx, 0, sizeof(ctx));
    ctx.data = g_blk_test_ram;
    ctx.size_bytes = sizeof(g_blk_test_ram);

    blk_init();
    BLK_SELFTEST_CHECK(blk_find("ram0") == NULL, "empty registry find");
    BLK_SELFTEST_CHECK(blk_find(NULL) == NULL, "find NULL name");
    BLK_SELFTEST_CHECK(blk_find("missing") == NULL, "find missing");

    /* ---- Registration validation --------------------------------------- */
    BLK_SELFTEST_CHECK(blk_register(NULL) == -EINVAL, "register NULL");

    memset(&bad, 0, sizeof(bad));
    memcpy(bad.name, "bad", 4);
    bad.sector_size = BLK_SECTOR_512;
    bad.sector_count = BLK_TEST_SECTORS;
    bad.read_only = 1;
    bad.read = blk_test_read;
    bad.ctx = &ctx;
    BLK_SELFTEST_CHECK(blk_register(&bad) == VFS_OK, "register bad base");
    bad.ctx = &ctx;
    /* Duplicate on the same registered name. */
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EEXIST, "register duplicate");
    blk_init();

    bad.name[0] = '\0';
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EINVAL, "register empty name");

    for (size_t i = 0; i < BLK_NAME_MAX; i++)
        bad.name[i] = 'x';
    BLK_SELFTEST_CHECK(blk_register(&bad) == -ENAMETOOLONG,
                       "register unterminated name");

    memcpy(bad.name, "bad", 4);
    bad.sector_size = 1024;
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EINVAL, "register bad sector size");

    bad.sector_size = BLK_SECTOR_512;
    bad.sector_count = 0;
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EINVAL, "register zero sectors");

    bad.sector_count = BLK_TEST_SECTORS;
    bad.read = NULL;
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EINVAL, "register no read cb");

    bad.read = blk_test_read;
    bad.read_only = 0;
    BLK_SELFTEST_CHECK(blk_register(&bad) == -EROFS, "register writable");
    BLK_SELFTEST_CHECK(blk_find("bad") == NULL, "failed registers not added");

    /* ---- Valid device --------------------------------------------------- */
    memset(&dev, 0, sizeof(dev));
    memcpy(dev.name, "ram0", 5);
    dev.sector_size = BLK_SECTOR_512;
    dev.sector_count = BLK_TEST_SECTORS;
    dev.read_only = 1;
    dev.read = blk_test_read;
    dev.ctx = &ctx;

    BLK_SELFTEST_CHECK(blk_register(&dev) == VFS_OK, "register ram0");
    BLK_SELFTEST_CHECK(blk_find("ram0") == &dev, "find ram0");
    BLK_SELFTEST_CHECK(blk_size_bytes(&dev) == BLK_TEST_BYTES, "size bytes");
    BLK_SELFTEST_CHECK(blk_size_bytes(NULL) == 0, "size bytes NULL");

    dup = dev;
    BLK_SELFTEST_CHECK(blk_register(&dup) == -EEXIST, "duplicate name");

    /* ---- Path reads: single, multi-sector boundary, last sector -------- */
    BLK_SELFTEST_CHECK(blk_read(&dev, 0, 1, g_blk_test_buf) == VFS_OK &&
                           blk_test_verify(g_blk_test_buf, BLK_SECTOR_512, 0),
                       "read sector 0");
    BLK_SELFTEST_CHECK(blk_read(&dev, 2, 3, g_blk_test_buf) == VFS_OK &&
                           blk_test_verify(g_blk_test_buf, 3 * BLK_SECTOR_512,
                                           2 * BLK_SECTOR_512),
                       "read across sector boundaries");
    BLK_SELFTEST_CHECK(blk_read(&dev, BLK_TEST_SECTORS - 1, 1, g_blk_test_buf)
                           == VFS_OK &&
                           blk_test_verify(g_blk_test_buf, BLK_SECTOR_512,
                                           (BLK_TEST_SECTORS - 1) * BLK_SECTOR_512),
                       "read last sector");

    int calls = ctx.calls;
    BLK_SELFTEST_CHECK(blk_read(&dev, 0, 0, NULL) == VFS_OK,
                       "zero-sector read");
    BLK_SELFTEST_CHECK(ctx.calls == calls, "zero-sector read no callback");

    /* ---- Out-of-range / overflow ---------------------------------------- */
    calls = ctx.calls;
    BLK_SELFTEST_CHECK(blk_read(&dev, BLK_TEST_SECTORS, 1, g_blk_test_buf)
                           == -EIO, "out-of-range lba");
    BLK_SELFTEST_CHECK(blk_read(&dev, BLK_TEST_SECTORS - 2, 3,
                                g_blk_test_buf) == -EIO,
                       "out-of-range span");
    BLK_SELFTEST_CHECK(ctx.calls == calls, "out-of-range no callback");

    BLK_SELFTEST_CHECK(blk_read(&dev, UINT64_MAX, 1, g_blk_test_buf)
                           == -EINVAL, "lba+count overflow (max,1)");
    BLK_SELFTEST_CHECK(blk_read(&dev, UINT64_MAX - 1, 2, g_blk_test_buf)
                           == -EINVAL, "lba+count overflow (max-1,2)");
    BLK_SELFTEST_CHECK(blk_read(&dev, 1, UINT64_MAX, g_blk_test_buf)
                           == -EINVAL, "lba+count overflow (1,max)");
    BLK_SELFTEST_CHECK(ctx.calls == calls, "overflow no callback");

    /* ---- Invalid args --------------------------------------------------- */
    BLK_SELFTEST_CHECK(blk_read(NULL, 0, 1, g_blk_test_buf) == -EINVAL,
                       "read NULL blk");
    BLK_SELFTEST_CHECK(blk_read(&dev, 0, 1, NULL) == -EINVAL,
                       "read NULL buf");

    /* ---- Backend error propagation / no silent partial reads ----------- */
    ctx.fail_next = 1;
    BLK_SELFTEST_CHECK(blk_read(&dev, 0, 1, g_blk_test_buf) == -EIO,
                       "backend EIO propagated");
    ctx.partial_next = 1;
    BLK_SELFTEST_CHECK(blk_read(&dev, 0, 1, g_blk_test_buf) == -EIO,
                       "positive partial return mapped to EIO");

    /* ---- Read-only enforcement ----------------------------------------- */
    BLK_SELFTEST_CHECK(blk_write(&dev, 0, 1, g_blk_test_buf) == -EROFS,
                       "write EROFS");
    BLK_SELFTEST_CHECK(blk_write(NULL, 0, 1, g_blk_test_buf) == -EINVAL,
                       "write NULL blk");

    /* ---- Registry capacity --------------------------------------------- */
    blkdev_t extras[BLK_MAX_DEVICES];
    memset(extras, 0, sizeof(extras));
    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        extras[i].name[0] = 'x';
        extras[i].name[1] = (char)('a' + i);
        extras[i].name[2] = '\0';
        extras[i].sector_size = BLK_SECTOR_2048;
        extras[i].sector_count = 1;
        extras[i].read_only = 1;
        extras[i].read = blk_test_read;
        extras[i].ctx = &ctx;
    }
    for (int i = 0; i < BLK_MAX_DEVICES - 1; i++)
        BLK_SELFTEST_CHECK(blk_register(&extras[i]) == VFS_OK,
                           "register fill slot");
    BLK_SELFTEST_CHECK(blk_register(&extras[BLK_MAX_DEVICES - 1]) == -ENOSPC,
                       "register ENOSPC");
    BLK_SELFTEST_CHECK(blk_find("xa") == &extras[0], "find extra device");

    /* Leave the registry clean. */
    blk_init();
    BLK_SELFTEST_CHECK(blk_find("ram0") == NULL, "registry reset");

    debug_print("BLK: selftest PASS\n");
    return VFS_OK;
}
