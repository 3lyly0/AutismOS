#include "string.h"
#include <stdint.h>
#include "disk.h"
#include "blockdev.h"
#include "io_ports.h"
#include "video.h"

File file_table[MAX_FILES];
uint32_t file_count = 0;

#define ATA_PRIMARY_IO 0x1F0
#define ATA_PRIMARY_CONTROL 0x3F6
#define ATA_CMD_READ 0x20
#define ATA_CMD_WRITE 0x30

void ata_wait() {
    while (inportb(ATA_PRIMARY_IO + 7) & 0x80);
}

void ata_read_sector(uint32_t lba, uint8_t *buffer) {
    outportb(ATA_PRIMARY_IO + 6, 0xE0 | ((lba >> 24) & 0x0F));
    outportb(ATA_PRIMARY_IO + 2, 1);
    outportb(ATA_PRIMARY_IO + 3, (uint8_t)(lba & 0xFF));
    outportb(ATA_PRIMARY_IO + 4, (uint8_t)((lba >> 8) & 0xFF));
    outportb(ATA_PRIMARY_IO + 5, (uint8_t)((lba >> 16) & 0xFF));
    outportb(ATA_PRIMARY_IO + 7, ATA_CMD_READ);
    ata_wait();

    for (int i = 0; i < 256; i++) {
        ((uint16_t *)buffer)[i] = inportw(ATA_PRIMARY_IO);
    }
}

void ata_write_sector(uint32_t lba, uint8_t *buffer) {
    outportb(ATA_PRIMARY_IO + 6, 0xE0 | ((lba >> 24) & 0x0F));
    outportb(ATA_PRIMARY_IO + 2, 1);
    outportb(ATA_PRIMARY_IO + 3, (uint8_t)(lba & 0xFF));
    outportb(ATA_PRIMARY_IO + 4, (uint8_t)((lba >> 8) & 0xFF));
    outportb(ATA_PRIMARY_IO + 5, (uint8_t)((lba >> 16) & 0xFF));
    outportb(ATA_PRIMARY_IO + 7, ATA_CMD_WRITE);

    ata_wait();

    for (int i = 0; i < 256; i++) {
        outportw(ATA_PRIMARY_IO, ((uint16_t *)buffer)[i]);
    }
}

void ata_read_sectors(uint32_t lba, uint8_t *buffer, uint32_t sector_count) {
    for (uint32_t i = 0; i < sector_count; i++) {
        ata_read_sector(lba + i, buffer + (i * 512));
    }
}

void ata_write_sectors(uint32_t lba, uint8_t *buffer, uint32_t sector_count) {
    for (uint32_t i = 0; i < sector_count; i++) {
        ata_write_sector(lba + i, buffer + (i * 512));
    }
}


void create_file(const char *name, uint8_t *data, uint32_t size) {
    if (file_count >= MAX_FILES) {
        print("File table is full.\n");
        return;
    }

    File *file = &file_table[file_count++];
    strncpy(file->name, name, 32);
    file->size = size;
    file->start_lba = 1 + file_count;

    uint32_t sector_count = (size + 511) / 512;
    ata_write_sectors(file->start_lba, data, sector_count);

    print("File created: ");
    print(name);
    print("\n");
}

void read_file(const char *name, uint8_t *buffer) {
    for (uint32_t i = 0; i < file_count; i++) {
        if (strncmp(file_table[i].name, name, 32) == 0) {
            uint32_t sector_count = (file_table[i].size + 511) / 512;
            ata_read_sectors(file_table[i].start_lba, buffer, sector_count);
            print("File read: ");
            print(name);
            print("\n");
            return;
        }
    }

    print("File not found: ");
    print(name);
    print("\n");
}

/* ============================================================================
 * Step 3.5 minimal bridge: bounded primary-master ATA PIO -> blkdev_t
 * (replaced by drivers/storage/ata.c in Step 3.6)
 * ============================================================================ */

#define ATA_BR_IO        0x1F0
#define ATA_BR_ALT       0x3F6
#define ATA_BR_SR        7
#define ATA_BR_CMD       7
#define ATA_BR_DRIVE     6
#define ATA_BR_SC        2
#define ATA_BR_LBA0      3
#define ATA_BR_LBA1      4
#define ATA_BR_LBA2      5
#define ATA_BR_SR_BSY    0x80
#define ATA_BR_SR_DRQ    0x08
#define ATA_BR_SR_ERR    0x01
#define ATA_BR_SR_DF     0x20
#define ATA_BR_POLL      1000000u

static uint16_t g_ata_ident[256];
static blkdev_t g_ata_blkdev;
static int g_ata_probed = 0;

static void ata_br_delay400(void) {
    (void)inportb(ATA_BR_ALT);
    (void)inportb(ATA_BR_ALT);
    (void)inportb(ATA_BR_ALT);
    (void)inportb(ATA_BR_ALT);
}

static int ata_br_wait_not_busy(void) {
    for (uint32_t i = 0; i < ATA_BR_POLL; i++) {
        uint8_t st = inportb(ATA_BR_IO + ATA_BR_SR);
        if (st == 0xFFu || st == 0x00u)
            return -EIO;
        if ((st & ATA_BR_SR_BSY) == 0u)
            return VFS_OK;
    }
    return -EIO;
}

static int ata_br_read_one(uint32_t lba, uint8_t *dst) {
    int rc = ata_br_wait_not_busy();
    if (rc != VFS_OK)
        return rc;
    outportb(ATA_BR_IO + ATA_BR_DRIVE, (uint8_t)(0xE0u | ((lba >> 24) & 0x0Fu)));
    ata_br_delay400();
    outportb(ATA_BR_IO + ATA_BR_SC, 1u);
    outportb(ATA_BR_IO + ATA_BR_LBA0, (uint8_t)(lba & 0xFFu));
    outportb(ATA_BR_IO + ATA_BR_LBA1, (uint8_t)((lba >> 8) & 0xFFu));
    outportb(ATA_BR_IO + ATA_BR_LBA2, (uint8_t)((lba >> 16) & 0xFFu));
    outportb(ATA_BR_IO + ATA_BR_CMD, 0x20u);
    ata_br_delay400();
    rc = ata_br_wait_not_busy();
    if (rc != VFS_OK)
        return rc;
    uint8_t st = inportb(ATA_BR_IO + ATA_BR_SR);
    if ((st & (ATA_BR_SR_ERR | ATA_BR_SR_DF)) != 0u ||
        (st & ATA_BR_SR_DRQ) == 0u)
        return -EIO;
    for (int i = 0; i < 256; i++) {
        uint16_t w = inportw(ATA_BR_IO);
        dst[i * 2] = (uint8_t)(w & 0xFFu);
        dst[i * 2 + 1] = (uint8_t)((w >> 8) & 0xFFu);
    }
    return VFS_OK;
}

static int ata_br_blk_read(blkdev_t *blk, uint64_t lba, uint64_t count,
                           void *buf) {
    if (!blk || !buf)
        return -EINVAL;
    if (count == 0u)
        return VFS_OK;
    if (lba > blk->sector_count || count > blk->sector_count - lba)
        return -EIO;
    uint8_t *dst = (uint8_t *)buf;
    for (uint64_t i = 0; i < count; i++) {
        if (lba + i > 0x0FFFFFFFULL)
            return -EIO;
        int rc = ata_br_read_one((uint32_t)(lba + i), dst + i * 512u);
        if (rc != VFS_OK)
            return rc;
    }
    return VFS_OK;
}

int disk_probe_blockdev(void) {
    if (g_ata_probed)
        return VFS_OK;
    g_ata_probed = 1;

    outportb(ATA_BR_IO + ATA_BR_DRIVE, 0xA0u);
    ata_br_delay400();
    uint8_t st = inportb(ATA_BR_IO + ATA_BR_SR);
    if (st == 0xFFu || st == 0x00u)
        return -ENOENT;

    outportb(ATA_BR_IO + ATA_BR_SC, 0u);
    outportb(ATA_BR_IO + ATA_BR_LBA0, 0u);
    outportb(ATA_BR_IO + ATA_BR_LBA1, 0u);
    outportb(ATA_BR_IO + ATA_BR_LBA2, 0u);
    outportb(ATA_BR_IO + ATA_BR_CMD, 0xECu); /* IDENTIFY DEVICE */
    ata_br_delay400();
    if (ata_br_wait_not_busy() != VFS_OK)
        return -ENOENT;

    st = inportb(ATA_BR_IO + ATA_BR_SR);
    if (st == 0xFFu || st == 0x00u ||
        (st & (ATA_BR_SR_ERR | ATA_BR_SR_DF)) != 0u)
        return -ENOENT;
    if ((st & ATA_BR_SR_DRQ) == 0u) {
        uint8_t st2 = inportb(ATA_BR_IO + ATA_BR_SR);
        if ((st2 & ATA_BR_SR_DRQ) == 0u)
            return -ENOENT;
    }

    for (int i = 0; i < 256; i++)
        g_ata_ident[i] = inportw(ATA_BR_IO);

    uint32_t sectors28 = (uint32_t)g_ata_ident[60] |
                         ((uint32_t)g_ata_ident[61] << 16);
    if (sectors28 == 0u)
        return -ENOENT;

    memset(&g_ata_blkdev, 0, sizeof(g_ata_blkdev));
    strcpy(g_ata_blkdev.name, "ata0m");
    g_ata_blkdev.sector_size = 512u;
    g_ata_blkdev.sector_count = (uint64_t)sectors28;
    g_ata_blkdev.read_only = 1;
    g_ata_blkdev.read = ata_br_blk_read;
    g_ata_blkdev.ctx = NULL;

    int rc = blk_register(&g_ata_blkdev);
    if (rc != VFS_OK)
        return rc;
    return VFS_OK;
}
