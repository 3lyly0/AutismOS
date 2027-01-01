#include "ata.h"
#include "blockdev.h"
#include "io_ports.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS legacy ATA PIO disk driver.
 *
 *  - Primary and secondary IDE channels, master and slave.
 *  - IDENTIFY DEVICE (0xEC) detects presence, model string, LBA28 capacity
 *    and optional LBA48 capacity.  ATAPI packets are deliberately skipped.
 *  - All polling is iteration-bounded with the standard 400 ns alternate
 *    status delay; no unbounded busy-wait exists.
 *  - Reads use PIO READ SECTORS (0x20) / READ SECTORS EXT (0x24) with one
 *    retry per sector; failures return -EIO.  Writes are never issued.
 *  - Registered as read-only blkdev_t entries ("ata0m"/"ata0s"/"ata1m"/
 *    "ata1s"); missing devices are ignored and no drive never hangs boot.
 */

#define ATA_REG_DATA     0u
#define ATA_REG_ERROR    1u
#define ATA_REG_COUNT    2u
#define ATA_REG_LBA0     3u
#define ATA_REG_LBA1     4u
#define ATA_REG_LBA2     5u
#define ATA_REG_DRIVE    6u
#define ATA_REG_STATUS   7u

#define ATA_SR_BSY       0x80u
#define ATA_SR_DRDY      0x40u
#define ATA_SR_DF        0x20u
#define ATA_SR_DRQ       0x08u
#define ATA_SR_ERR       0x01u

#define ATA_CMD_READ_PIO         0x20u
#define ATA_CMD_READ_PIO_EXT     0x24u
#define ATA_CMD_IDENTIFY         0xECu

#define ATA_POLL_LIMIT           100000u
#define ATA_IDENTIFY_LIMIT       100000u
#define ATA_READ_RETRIES         2

typedef struct ata_dev {
    blkdev_t blk;
    uint16_t io;
    uint16_t ctrl;
    uint8_t slave;
    uint8_t use_lba48;
    uint64_t sectors;
    char model[41];
} ata_dev_t;

static ata_dev_t g_ata_devs[4];
static uint16_t g_ata_ident[256];
static int g_ata_probed = 0;
static int g_ata_count = 0;

static const uint16_t g_ata_io[2] = { 0x1F0u, 0x170u };
static const uint16_t g_ata_ctrl[2] = { 0x3F6u, 0x376u };
static const char *const g_ata_names[4] = {
    "ata0m", "ata0s", "ata1m", "ata1s"
};

static void ata_delay400(uint16_t ctrl) {
    (void)inportb(ctrl);
    (void)inportb(ctrl);
    (void)inportb(ctrl);
    (void)inportb(ctrl);
}

static void ata_put_u64(char *out, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0u) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (v != 0u && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    int i = 0;
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
}

static int ata_wait_not_busy(uint16_t io, uint16_t ctrl) {
    for (uint32_t i = 0; i < ATA_POLL_LIMIT; i++) {
        uint8_t st = inportb(io + ATA_REG_STATUS);
        if (st == 0xFFu || st == 0x00u)
            return -EIO;
        if ((st & ATA_SR_BSY) == 0u)
            return VFS_OK;
        ata_delay400(ctrl);
    }
    return -EIO;
}

static int ata_wait_drq(uint16_t io, uint16_t ctrl) {
    for (uint32_t i = 0; i < ATA_POLL_LIMIT; i++) {
        uint8_t st = inportb(io + ATA_REG_STATUS);
        if (st == 0xFFu || st == 0x00u)
            return -EIO;
        if ((st & ATA_SR_BSY) == 0u) {
            if ((st & (ATA_SR_ERR | ATA_SR_DF)) != 0u)
                return -EIO;
            if ((st & ATA_SR_DRQ) != 0u)
                return VFS_OK;
        }
        ata_delay400(ctrl);
    }
    return -EIO;
}

static int ata_identify(uint16_t io, uint16_t ctrl, uint8_t slave) {
    /* Select drive and reject floating/absent buses immediately. */
    outportb(io + ATA_REG_DRIVE, (uint8_t)(0xA0u | (slave ? 0x10u : 0x00u)));
    ata_delay400(ctrl);
    uint8_t st = inportb(io + ATA_REG_STATUS);
    if (st == 0xFFu || st == 0x00u)
        return -ENOENT;
    if (ata_wait_not_busy(io, ctrl) != VFS_OK)
        return -ENOENT;

    outportb(io + ATA_REG_COUNT, 0u);
    outportb(io + ATA_REG_LBA0, 0u);
    outportb(io + ATA_REG_LBA1, 0u);
    outportb(io + ATA_REG_LBA2, 0u);
    outportb(io + ATA_REG_STATUS, ATA_CMD_IDENTIFY);
    ata_delay400(ctrl);

    int got_drq = 0;
    for (uint32_t i = 0; i < ATA_IDENTIFY_LIMIT; i++) {
        st = inportb(io + ATA_REG_STATUS);
        if (st == 0xFFu || st == 0x00u)
            return -ENOENT;
        if ((st & ATA_SR_BSY) == 0u) {
            if ((st & (ATA_SR_ERR | ATA_SR_DF)) != 0u)
                return -ENOENT; /* includes ATAPI with no IDENTIFY DEVICE */
            if ((st & ATA_SR_DRQ) != 0u) {
                got_drq = 1;
                break;
            }
        }
        ata_delay400(ctrl);
    }
    if (!got_drq)
        return -ENOENT;

    for (int i = 0; i < 256; i++)
        g_ata_ident[i] = inportw(io + ATA_REG_DATA);
    return VFS_OK;
}

static void ata_extract_ascii(const uint16_t *words, int start_word, int count,
                              char *out, size_t out_size) {
    if (!out || out_size == 0)
        return;
    size_t oi = 0;
    for (int i = 0; i < count; i++) {
        uint16_t w = words[start_word + i];
        uint8_t c0 = (uint8_t)(w & 0xFFu);
        uint8_t c1 = (uint8_t)((w >> 8) & 0xFFu);
        uint8_t pair[2] = { c1, c0 }; /* IDENTIFY strings are big-endian per word */
        for (int j = 0; j < 2; j++) {
            uint8_t c = pair[j];
            if (oi + 1u >= out_size)
                break;
            if (c < 0x20u || c > 0x7Eu)
                c = (c == 0u) ? ' ' : '?';
            out[oi++] = (char)c;
        }
    }
    while (oi > 0u && (out[oi - 1u] == ' ' || out[oi - 1u] == '\0'))
        oi--;
    out[oi] = '\0';
}

static int ata_read_sector_once(ata_dev_t *d, uint64_t lba, uint8_t *dst) {
    uint16_t io = d->io;
    uint16_t ctrl = d->ctrl;
    uint8_t devreg;
    if (d->use_lba48)
        devreg = (uint8_t)(0x40u | (d->slave ? 0x10u : 0x00u));
    else
        devreg = (uint8_t)(0xE0u | (d->slave ? 0x10u : 0x00u) |
                           ((lba >> 24) & 0x0Fu));
    outportb(io + ATA_REG_DRIVE, devreg);
    ata_delay400(ctrl);
    if (ata_wait_not_busy(io, ctrl) != VFS_OK)
        return -EIO;

    if (d->use_lba48) {
        /* High-order bytes first, then low-order bytes, then command. */
        outportb(io + ATA_REG_COUNT, 0u);
        outportb(io + ATA_REG_LBA0, (uint8_t)((lba >> 24) & 0xFFu));
        outportb(io + ATA_REG_LBA1, (uint8_t)((lba >> 32) & 0xFFu));
        outportb(io + ATA_REG_LBA2, (uint8_t)((lba >> 40) & 0xFFu));
        outportb(io + ATA_REG_COUNT, 1u);
        outportb(io + ATA_REG_LBA0, (uint8_t)(lba & 0xFFu));
        outportb(io + ATA_REG_LBA1, (uint8_t)((lba >> 8) & 0xFFu));
        outportb(io + ATA_REG_LBA2, (uint8_t)((lba >> 16) & 0xFFu));
        outportb(io + ATA_REG_STATUS, ATA_CMD_READ_PIO_EXT);
    } else {
        outportb(io + ATA_REG_COUNT, 1u);
        outportb(io + ATA_REG_LBA0, (uint8_t)(lba & 0xFFu));
        outportb(io + ATA_REG_LBA1, (uint8_t)((lba >> 8) & 0xFFu));
        outportb(io + ATA_REG_LBA2, (uint8_t)((lba >> 16) & 0xFFu));
        outportb(io + ATA_REG_STATUS, ATA_CMD_READ_PIO);
    }
    ata_delay400(ctrl);

    if (ata_wait_drq(io, ctrl) != VFS_OK)
        return -EIO;

    for (int i = 0; i < 256; i++) {
        uint16_t w = inportw(io + ATA_REG_DATA);
        dst[i * 2] = (uint8_t)(w & 0xFFu);
        dst[i * 2 + 1] = (uint8_t)((w >> 8) & 0xFFu);
    }
    return VFS_OK;
}

static int ata_blk_read(blkdev_t *blk, uint64_t lba, uint64_t count,
                        void *buf) {
    if (!blk || !blk->ctx || !buf)
        return -EINVAL;
    if (count == 0u)
        return VFS_OK;
    ata_dev_t *d = (ata_dev_t *)blk->ctx;
    if (lba > blk->sector_count || count > blk->sector_count - lba)
        return -EIO;
    uint64_t max_lba = d->use_lba48 ? 0xFFFFFFFFFFFFULL : 0x0FFFFFFFULL;
    if (lba > max_lba || count - 1u > max_lba - lba)
        return -EIO;

    uint8_t *dst = (uint8_t *)buf;
    for (uint64_t i = 0; i < count; i++) {
        int rc = -EIO;
        for (int attempt = 0; attempt < ATA_READ_RETRIES; attempt++) {
            rc = ata_read_sector_once(d, lba + i, dst + i * 512u);
            if (rc == VFS_OK)
                break;
        }
        if (rc != VFS_OK)
            return -EIO;
    }
    return VFS_OK;
}

int ata_probe(void) {
    if (g_ata_probed)
        return g_ata_count;
    g_ata_probed = 1;
    g_ata_count = 0;

    for (int idx = 0; idx < 4; idx++) {
        int chan = idx / 2;
        uint8_t slave = (uint8_t)(idx & 1);
        uint16_t io = g_ata_io[chan];
        uint16_t ctrl = g_ata_ctrl[chan];

        if (ata_identify(io, ctrl, slave) != VFS_OK)
            continue;

        uint32_t lba28 = (uint32_t)g_ata_ident[60] |
                         ((uint32_t)g_ata_ident[61] << 16);
        uint64_t lba48 = (uint64_t)g_ata_ident[100] |
                         ((uint64_t)g_ata_ident[101] << 16) |
                         ((uint64_t)g_ata_ident[102] << 32) |
                         ((uint64_t)g_ata_ident[103] << 48);
        int supports_lba48 = (g_ata_ident[83] & 0x0400u) != 0u;
        int use_lba48 = supports_lba48 && lba48 != 0u;
        uint64_t sectors = use_lba48 ? lba48 : (uint64_t)lba28;
        if (sectors == 0u)
            continue;

        ata_dev_t *d = &g_ata_devs[idx];
        memset(d, 0, sizeof(*d));
        d->io = io;
        d->ctrl = ctrl;
        d->slave = slave;
        d->use_lba48 = (uint8_t)use_lba48;
        d->sectors = sectors;
        ata_extract_ascii(g_ata_ident, 27, 20, d->model, sizeof(d->model));

        strcpy(d->blk.name, g_ata_names[idx]);
        d->blk.sector_size = BLK_SECTOR_512;
        d->blk.sector_count = sectors;
        d->blk.read_only = 1;
        d->blk.read = ata_blk_read;
        d->blk.ctx = d;

        int rc = blk_register(&d->blk);
        if (rc != VFS_OK)
            continue;
        g_ata_count++;

        char num[24];
        debug_print("ATA: ");
        debug_print(d->blk.name);
        debug_print(" model=\"");
        debug_print(d->model);
        debug_print("\" ");
        debug_print(use_lba48 ? "lba48" : "lba28");
        debug_print(" sectors=");
        ata_put_u64(num, sectors);
        debug_print(num);
        debug_print("\n");
    }

    if (g_ata_count == 0)
        debug_print("ATA: no ATA device\n");
    return g_ata_count;
}
