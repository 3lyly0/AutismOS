#include "fat.h"
#include "kheap.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS read-only FAT12/FAT16/FAT32 backend.
 *
 *  - Consumes a blkdev_t exclusively through blk_read(); supports FAT logical
 *    sector sizes 512/1024/2048/4096 even when the block device sector size
 *    differs (the 64 MiB FAT32 fixture may have 512-byte sectors).
 *  - Detects the FAT type from the data cluster count, never from a label.
 *  - Builds a bounded in-memory directory tree (512 nodes, depth 32) using
 *    VFAT long file names with checksum validation and 8.3 fallback.
 *  - Cluster chains are walked with Brent cycle detection and step bounds;
 *    loops, free/bad/reserved entries and out-of-range links return -EIO.
 *  - All sector buffers are static; only directory nodes come from the heap.
 */

#define FAT_MAX_NODES        512u
#define FAT_MAX_DEPTH        32u
#define FAT_SECTOR_MAX       4096u
#define FAT_CLUSTER_MAX      65536u
#define FAT_LFN_ENTRIES      20u
#define FAT_LFN_CHARS        (FAT_LFN_ENTRIES * 13u)

#define FAT_ATTR_VOLUME_ID   0x08u
#define FAT_ATTR_DIRECTORY   0x10u
#define FAT_ATTR_LFN_MASK    0x3Fu
#define FAT_ATTR_LFN         0x0Fu

typedef struct fat_node {
    vfs_node_t vnode;
    struct fat_node *parent;
    struct fat_node *first_child;
    struct fat_node *next_sibling;
    uint32_t first_cluster;
    uint32_t child_count;
    char name[];
} fat_node_t;

typedef struct fat_fs {
    blkdev_t *dev;
    fat_node_t *root;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_size;
    uint32_t reserved_sectors;
    uint32_t num_fats;
    uint32_t fat_size_sectors;
    uint32_t root_entry_count;
    uint32_t total_sectors;
    uint32_t root_dir_sectors;
    uint32_t root_dir_lba;
    uint32_t root_cluster;
    uint32_t fat_start_lba;
    uint32_t data_start_lba;
    uint32_t cluster_count;
    uint32_t max_cluster;
    uint32_t node_count;
    uint8_t fat_bits;
    uint8_t mounted;
    uint32_t fat_cache_lba;
    int fat_cache_valid;
} fat_fs_t;

typedef struct fat_iter {
    fat_fs_t *fs;
    uint32_t cur;
    uint32_t tortoise;
    uint32_t power;
    uint32_t lam;
    uint32_t steps;
    int done;
} fat_iter_t;

static fat_fs_t g_fat;
static uint8_t g_fat_secbuf[FAT_SECTOR_MAX];
static uint8_t g_fat_blkbounce[FAT_SECTOR_MAX];
static uint8_t g_fat_fatbuf[FAT_SECTOR_MAX];
static uint8_t g_fat_fatbuf2[FAT_SECTOR_MAX];
static uint16_t g_fat_lfn_chars[FAT_LFN_CHARS];

/* ============================================================================
 * Small helpers
 * ============================================================================ */

static uint16_t fat_rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t fat_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int fat_is_power_of_two_u32(uint32_t v) {
    return v != 0 && (v & (v - 1u)) == 0;
}

static char fat_lower_char(char c) {
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int fat_name_equal(const char *a, const char *b, size_t blen) {
    size_t alen = strlen(a);
    if (alen != blen)
        return 0;
    for (size_t i = 0; i < blen; i++) {
        if (fat_lower_char(a[i]) != fat_lower_char(b[i]))
            return 0;
    }
    return 1;
}

static void fat_put_u64(char *out, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (v != 0 && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    int i = 0;
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
}

static fat_node_t *fat_find_child(fat_node_t *dir, const char *name,
                                  size_t name_len) {
    if (!dir || !name || name_len == 0)
        return NULL;
    for (fat_node_t *c = dir->first_child; c; c = c->next_sibling) {
        if (fat_name_equal(c->name, name, name_len))
            return c;
    }
    return NULL;
}

static fat_node_t *fat_alloc_node(fat_node_t *parent, const char *name,
                                  size_t name_len, vfs_node_type_t type,
                                  uint64_t size, uint32_t first_cluster) {
    if (!name || name_len == 0 || name_len > VFS_NAME_MAX)
        return NULL;
    fat_node_t *n = (fat_node_t *)kmalloc(sizeof(fat_node_t) + name_len + 1);
    if (!n)
        return NULL;
    memset(n, 0, sizeof(fat_node_t));
    memcpy(n->name, name, name_len);
    n->name[name_len] = '\0';
    n->parent = parent;
    n->first_cluster = first_cluster;
    n->vnode.type = type;
    n->vnode.mode = (type == VFS_TYPE_DIR) ? 0755u : 0644u;
    n->vnode.size = (type == VFS_TYPE_DIR) ? 0 : size;
    n->vnode.private_data = n;

    if (parent) {
        if (!parent->first_child) {
            parent->first_child = n;
        } else {
            fat_node_t *c = parent->first_child;
            while (c->next_sibling)
                c = c->next_sibling;
            c->next_sibling = n;
        }
        parent->child_count++;
    }
    return n;
}

static fat_node_t *fat_alloc_root(void) {
    fat_node_t *r = (fat_node_t *)kmalloc(sizeof(fat_node_t) + 1);
    if (!r)
        return NULL;
    memset(r, 0, sizeof(fat_node_t));
    r->name[0] = '\0';
    r->vnode.type = VFS_TYPE_DIR;
    r->vnode.mode = 0755u;
    r->vnode.size = 0;
    r->vnode.private_data = r;
    return r;
}

static void fat_free_node(fat_node_t *n) {
    if (!n)
        return;
    fat_node_t *c = n->first_child;
    while (c) {
        fat_node_t *next = c->next_sibling;
        fat_free_node(c);
        c = next;
    }
    kfree(n);
}

/* ============================================================================
 * Logical sector / block device bridge
 * ============================================================================ */

static int fat_read_logical(fat_fs_t *fs, uint64_t lba, void *dst) {
    if (!fs || !fs->dev || !dst)
        return -EINVAL;
    if (!fs->dev->read || !fs->dev->read_only)
        return -EIO;

    uint32_t B = fs->bytes_per_sector;
    uint32_t S = fs->dev->sector_size;
    if (!fat_is_power_of_two_u32(B) || !fat_is_power_of_two_u32(S) ||
        B < 512u || B > FAT_SECTOR_MAX || S < 512u || S > FAT_SECTOR_MAX)
        return -EINVAL;

    if (B == S) {
        return blk_read(fs->dev, lba, 1u, dst);
    }

    if (B < S) {
        uint32_t per = S / B;
        uint64_t blk_lba = lba / per;
        uint32_t off = (uint32_t)(lba % per) * B;
        int rc = blk_read(fs->dev, blk_lba, 1u, g_fat_blkbounce);
        if (rc != VFS_OK)
            return rc;
        memcpy(dst, g_fat_blkbounce + off, B);
        return VFS_OK;
    }

    uint32_t per = B / S;
    if (lba > UINT64_MAX / per)
        return -EOVERFLOW;
    return blk_read(fs->dev, lba * per, per, dst);
}

/* ============================================================================
 * FAT entry access and cluster-chain iterator
 * ============================================================================ */

static int fat_get_entry(fat_fs_t *fs, uint32_t cluster, uint32_t *out_raw) {
    if (!fs || !out_raw || cluster < 2u || cluster > fs->max_cluster)
        return -EIO;

    uint32_t B = fs->bytes_per_sector;
    uint64_t byte_off;
    uint32_t bits = fs->fat_bits;
    if (bits == 12u)
        byte_off = (uint64_t)cluster + ((uint64_t)cluster / 2u);
    else if (bits == 16u)
        byte_off = (uint64_t)cluster * 2u;
    else
        byte_off = (uint64_t)cluster * 4u;

    uint64_t sec_idx = byte_off / B;
    uint32_t off = (uint32_t)(byte_off % B);
    if (sec_idx >= fs->fat_size_sectors)
        return -EIO;

    uint32_t lba = fs->fat_start_lba + (uint32_t)sec_idx;
    uint32_t raw = 0;
    if (bits == 12u) {
        if (!fs->fat_cache_valid || fs->fat_cache_lba != lba) {
            int rc = fat_read_logical(fs, lba, g_fat_fatbuf);
            if (rc != VFS_OK)
                return rc;
            fs->fat_cache_lba = lba;
            fs->fat_cache_valid = 1;
        }
        uint8_t b0 = g_fat_fatbuf[off];
        uint8_t b1;
        if (off + 1u < B) {
            b1 = g_fat_fatbuf[off + 1u];
        } else {
            if (sec_idx + 1u >= fs->fat_size_sectors)
                return -EIO;
            int rc = fat_read_logical(fs, lba + 1u, g_fat_fatbuf2);
            if (rc != VFS_OK)
                return rc;
            b1 = g_fat_fatbuf2[0];
        }
        uint32_t v = (uint32_t)b0 | ((uint32_t)b1 << 8);
        if (cluster & 1u)
            v >>= 4;
        raw = v & 0x0FFFu;
    } else if (bits == 16u) {
        if (off + 2u > B)
            return -EIO;
        if (!fs->fat_cache_valid || fs->fat_cache_lba != lba) {
            int rc = fat_read_logical(fs, lba, g_fat_fatbuf);
            if (rc != VFS_OK)
                return rc;
            fs->fat_cache_lba = lba;
            fs->fat_cache_valid = 1;
        }
        raw = fat_rd16(g_fat_fatbuf + off);
    } else {
        if (off + 4u > B)
            return -EIO;
        if (!fs->fat_cache_valid || fs->fat_cache_lba != lba) {
            int rc = fat_read_logical(fs, lba, g_fat_fatbuf);
            if (rc != VFS_OK)
                return rc;
            fs->fat_cache_lba = lba;
            fs->fat_cache_valid = 1;
        }
        raw = fat_rd32(g_fat_fatbuf + off) & 0x0FFFFFFFu;
    }
    *out_raw = raw;
    return VFS_OK;
}

/* Return 1 on end-of-chain, 0 with *out_next set, or a negative errno. */
static int fat_next_cluster(fat_fs_t *fs, uint32_t cluster,
                            uint32_t *out_next) {
    uint32_t raw = 0;
    int rc = fat_get_entry(fs, cluster, &raw);
    if (rc != VFS_OK)
        return rc;

    uint32_t eoc, bad;
    if (fs->fat_bits == 12u) {
        eoc = 0x0FF8u;
        bad = 0x0FF7u;
    } else if (fs->fat_bits == 16u) {
        eoc = 0xFFF8u;
        bad = 0xFFF7u;
    } else {
        eoc = 0x0FFFFFF8u;
        bad = 0x0FFFFFF7u;
    }

    if (raw >= eoc)
        return 1;
    if (raw == 0u || raw == bad || raw < 2u || raw > fs->max_cluster)
        return -EIO;
    *out_next = raw;
    return 0;
}

static int fat_iter_init(fat_fs_t *fs, uint32_t start, fat_iter_t *it) {
    if (!fs || !it || start < 2u || start > fs->max_cluster)
        return -EIO;
    memset(it, 0, sizeof(*it));
    it->fs = fs;
    it->cur = start;
    it->tortoise = start;
    it->power = 1u;
    it->lam = 0u;
    it->steps = 0u;
    return VFS_OK;
}

/* Return 1 on clean EOC, 0 when advanced to next cluster, negative error. */
static int fat_iter_advance(fat_iter_t *it) {
    if (!it || !it->fs)
        return -EINVAL;
    if (it->done)
        return 1;

    uint32_t next = 0;
    int rc = fat_next_cluster(it->fs, it->cur, &next);
    if (rc < 0) {
        it->done = 1;
        return rc;
    }
    if (rc == 1) {
        it->done = 1;
        return 1;
    }

    it->steps++;
    if (it->steps > it->fs->cluster_count) {
        it->done = 1;
        return -EIO;
    }

    it->lam++;
    if (next == it->tortoise) {
        it->done = 1;
        return -EIO;
    }
    if (it->lam == it->power) {
        it->tortoise = next;
        if (it->power > 0x40000000u) {
            it->done = 1;
            return -EIO;
        }
        it->power <<= 1;
        it->lam = 0u;
    }

    it->cur = next;
    return 0;
}

/* ============================================================================
 * Directory scanning
 * ============================================================================ */

typedef struct fat_lfn_state {
    int active;
    int ready;
    uint32_t next_seq;
    uint32_t count;
    uint8_t checksum;
} fat_lfn_state_t;

static uint8_t fat_short_checksum(const uint8_t *name11) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + name11[i]);
    }
    return sum;
}

static void fat_lfn_reset(fat_lfn_state_t *st) {
    st->active = 0;
    st->ready = 0;
    st->next_seq = 0;
    st->count = 0;
    st->checksum = 0;
}

static int fat_lfn_name(const fat_lfn_state_t *st, char *out, size_t out_size) {
    if (!st->ready || st->count == 0 || st->count > FAT_LFN_ENTRIES)
        return -EINVAL;
    size_t oi = 0;
    uint32_t max_chars = st->count * 13u;
    for (uint32_t i = 0; i < max_chars; i++) {
        uint16_t wc = g_fat_lfn_chars[i];
        if (wc == 0x0000u || wc == 0xFFFFu)
            break;
        char c;
        if (wc >= 0x20u && wc <= 0x7Eu)
            c = (char)wc;
        else
            c = '?';
        if (c == '/' || c == '\\')
            return -EINVAL;
        if (oi + 1u >= out_size)
            return -ENAMETOOLONG;
        out[oi++] = c;
    }
    if (oi == 0)
        return -EINVAL;
    out[oi] = '\0';
    return VFS_OK;
}

static int fat_short_name(const uint8_t *e, char *out, size_t out_size) {
    char base[8];
    char ext[3];
    size_t blen = 0;
    size_t elen = 0;

    for (size_t i = 0; i < 8; i++)
        base[i] = (char)e[i];
    if ((uint8_t)base[0] == 0x05u)
        base[0] = (char)0xE5u;
    for (size_t i = 0; i < 3; i++)
        ext[i] = (char)e[8 + i];

    while (blen < 8 && base[blen] != ' ')
        blen++;
    while (elen < 3 && ext[elen] != ' ')
        elen++;

    if (blen == 0)
        return -EINVAL;
    if (blen == 1 && base[0] == '.')
        return -EINVAL;
    if (blen == 2 && base[0] == '.' && base[1] == '.')
        return -EINVAL;

    size_t oi = 0;
    for (size_t i = 0; i < blen; i++) {
        unsigned char c = (unsigned char)base[i];
        if (c < 0x20u)
            return -EINVAL;
        if (oi + 1u >= out_size)
            return -ENAMETOOLONG;
        out[oi++] = fat_lower_char((char)c);
    }
    if (elen > 0) {
        if (oi + 1u >= out_size)
            return -ENAMETOOLONG;
        out[oi++] = '.';
        for (size_t i = 0; i < elen; i++) {
            unsigned char c = (unsigned char)ext[i];
            if (c < 0x20u)
                return -EINVAL;
            if (oi + 1u >= out_size)
                return -ENAMETOOLONG;
            out[oi++] = fat_lower_char((char)c);
        }
    }
    out[oi] = '\0';
    return VFS_OK;
}

/*
 * Process one 32-byte directory entry.
 * Returns 0 to continue, 1 on end-of-directory marker, or negative errno.
 */
static int fat_process_entry(fat_fs_t *fs, fat_node_t *dir, const uint8_t *e,
                             fat_lfn_state_t *lfn) {
    uint8_t first = e[0];
    if (first == 0x00u)
        return 1;
    if (first == 0xE5u) {
        fat_lfn_reset(lfn);
        return 0;
    }

    uint8_t attr = e[11];
    if ((attr & FAT_ATTR_LFN_MASK) == FAT_ATTR_LFN) {
        uint8_t seq_raw = e[0];
        uint32_t seq = (uint32_t)(seq_raw & 0x1Fu);
        int ord = (seq_raw & 0x40u) != 0;
        uint8_t cksum = e[13];

        if (seq == 0u || seq > FAT_LFN_ENTRIES) {
            fat_lfn_reset(lfn);
            return 0;
        }
        if (ord) {
            fat_lfn_reset(lfn);
            lfn->active = 1;
            lfn->count = seq;
            lfn->next_seq = seq;
            lfn->checksum = cksum;
            for (uint32_t i = 0; i < FAT_LFN_CHARS; i++)
                g_fat_lfn_chars[i] = 0xFFFFu;
        } else {
            if (!lfn->active || seq != lfn->next_seq ||
                cksum != lfn->checksum) {
                fat_lfn_reset(lfn);
                return 0;
            }
        }

        if (seq > lfn->count || lfn->count > FAT_LFN_ENTRIES) {
            fat_lfn_reset(lfn);
            return 0;
        }
        uint32_t base = (seq - 1u) * 13u;
        static const uint32_t offs[13] = {
            1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
        };
        for (uint32_t i = 0; i < 13u; i++)
            g_fat_lfn_chars[base + i] = fat_rd16(e + offs[i]);

        if (seq == 1u) {
            lfn->active = 0;
            lfn->ready = 1;
            lfn->next_seq = 0;
        } else {
            lfn->next_seq = seq - 1u;
        }
        return 0;
    }

    if (attr & FAT_ATTR_VOLUME_ID) {
        fat_lfn_reset(lfn);
        return 0;
    }

    char name[VFS_NAME_MAX + 1];
    int name_rc = -EINVAL;
    if (lfn->ready && lfn->checksum == fat_short_checksum(e))
        name_rc = fat_lfn_name(lfn, name, sizeof(name));
    if (name_rc != VFS_OK)
        name_rc = fat_short_name(e, name, sizeof(name));
    fat_lfn_reset(lfn);
    if (name_rc != VFS_OK) {
        if (name_rc == -ENAMETOOLONG)
            return name_rc;
        return 0;
    }

    size_t nlen = strlen(name);
    if (nlen == 0 || nlen > VFS_NAME_MAX)
        return -ENAMETOOLONG;
    if (fat_find_child(dir, name, nlen))
        return -EEXIST;

    uint32_t cluster_lo = fat_rd16(e + 26);
    uint32_t cluster_hi = (fs->fat_bits == 32u) ? fat_rd16(e + 20) : 0u;
    uint32_t first_cluster = cluster_lo | (cluster_hi << 16);
    uint64_t size = (uint64_t)fat_rd32(e + 28);
    int is_dir = (attr & FAT_ATTR_DIRECTORY) != 0;

    if (first_cluster != 0u &&
        (first_cluster < 2u || first_cluster > fs->max_cluster))
        return -EIO;
    if (!is_dir && size > 0 && first_cluster == 0u)
        return -EIO;
    if (is_dir)
        size = 0;

    if (fs->node_count >= FAT_MAX_NODES)
        return -ENOSPC;
    fat_node_t *child = fat_alloc_node(
        dir, name, nlen, is_dir ? VFS_TYPE_DIR : VFS_TYPE_FILE, size,
        first_cluster);
    if (!child)
        return -ENOMEM;
    fs->node_count++;
    return 0;
}

static int fat_scan_dir(fat_fs_t *fs, fat_node_t *dir, int is_root,
                        uint32_t depth) {
    if (!fs || !dir)
        return -EINVAL;
    if (depth > FAT_MAX_DEPTH)
        return -ENAMETOOLONG;
    if (dir->vnode.type != VFS_TYPE_DIR)
        return -ENOTDIR;

    fat_lfn_state_t lfn;
    fat_lfn_reset(&lfn);

    uint32_t B = fs->bytes_per_sector;
    uint32_t entries_per_sector = B / 32u;
    int fixed_root = is_root && fs->fat_bits != 32u;
    int end_of_dir = 0;
    int rc = VFS_OK;

    if (fixed_root) {
        uint32_t max_entries = fs->root_entry_count;
        uint32_t seen = 0;
        for (uint32_t si = 0; si < fs->root_dir_sectors && !end_of_dir; si++) {
            rc = fat_read_logical(fs, (uint64_t)fs->root_dir_lba + si,
                                  g_fat_secbuf);
            if (rc != VFS_OK)
                return rc;
            for (uint32_t ei = 0; ei < entries_per_sector; ei++) {
                if (seen >= max_entries) {
                    end_of_dir = 1;
                    break;
                }
                const uint8_t *e = g_fat_secbuf + ei * 32u;
                rc = fat_process_entry(fs, dir, e, &lfn);
                if (rc < 0)
                    return rc;
                if (rc == 1) {
                    end_of_dir = 1;
                    break;
                }
                seen++;
            }
        }
    } else {
        uint32_t start_cluster;
        if (is_root) {
            start_cluster = fs->root_cluster;
        } else {
            start_cluster = dir->first_cluster;
            if (start_cluster == 0u)
                return VFS_OK; /* empty subdirectory */
        }

        fat_iter_t it;
        rc = fat_iter_init(fs, start_cluster, &it);
        if (rc != VFS_OK)
            return rc;

        for (;;) {
            uint32_t cluster = it.cur;
            uint64_t cluster_lba = (uint64_t)fs->data_start_lba +
                                   (uint64_t)(cluster - 2u) *
                                       fs->sectors_per_cluster;
            for (uint32_t si = 0;
                 si < fs->sectors_per_cluster && !end_of_dir; si++) {
                rc = fat_read_logical(fs, cluster_lba + si, g_fat_secbuf);
                if (rc != VFS_OK)
                    return rc;
                for (uint32_t ei = 0; ei < entries_per_sector; ei++) {
                    const uint8_t *e = g_fat_secbuf + ei * 32u;
                    rc = fat_process_entry(fs, dir, e, &lfn);
                    if (rc < 0)
                        return rc;
                    if (rc == 1) {
                        end_of_dir = 1;
                        break;
                    }
                }
            }
            if (end_of_dir)
                break;
            rc = fat_iter_advance(&it);
            if (rc < 0)
                return rc;
            if (rc == 1)
                break;
        }
    }

    /* Recurse only after this directory's sectors are no longer needed. */
    fat_node_t *c = dir->first_child;
    while (c) {
        fat_node_t *next = c->next_sibling;
        if (c->vnode.type == VFS_TYPE_DIR && c->first_cluster != 0u) {
            rc = fat_scan_dir(fs, c, 0, depth + 1u);
            if (rc != VFS_OK)
                return rc;
        }
        c = next;
    }
    return VFS_OK;
}

/* ============================================================================
 * VFS backend operations
 * ============================================================================ */

static int fat_op_mount(void *ctx) {
    if (!ctx)
        return -EINVAL;
    fat_fs_t *fs = (fat_fs_t *)ctx;
    if (!fs->dev || !fs->root || !fs->mounted)
        return -EIO;
    return VFS_OK;
}

static int fat_op_lookup(void *ctx, const char *relpath,
                         vfs_node_t **out) {
    if (!ctx || !relpath || !out)
        return -EINVAL;
    *out = NULL;
    fat_fs_t *fs = (fat_fs_t *)ctx;
    if (!fs->root || !fs->mounted)
        return -EIO;
    if (relpath[0] == '/')
        return -EINVAL;
    if (relpath[0] == '\0') {
        *out = &fs->root->vnode;
        return VFS_OK;
    }

    fat_node_t *cur = fs->root;
    const char *p = relpath;
    while (*p) {
        size_t clen = 0;
        while (p[clen] && p[clen] != '/')
            clen++;
        if (clen == 0 || clen > VFS_NAME_MAX)
            return -EINVAL;
        if ((clen == 1 && p[0] == '.') ||
            (clen == 2 && p[0] == '.' && p[1] == '.'))
            return -EINVAL;
        if (cur->vnode.type != VFS_TYPE_DIR)
            return -ENOTDIR;

        fat_node_t *child = fat_find_child(cur, p, clen);
        if (!child)
            return -ENOENT;
        p += clen;
        if (*p == '\0') {
            *out = &child->vnode;
            return VFS_OK;
        }
        p++;
        if (*p == '\0')
            return -EINVAL;
        cur = child;
    }
    return -ENOENT;
}

static int fat_op_open(void *ctx, vfs_node_t *node, uint32_t flags) {
    if (!ctx || !node)
        return -EINVAL;
    if ((flags & VFS_O_ACCMODE) != VFS_O_RDONLY)
        return -EROFS;
    return VFS_OK;
}

static int fat_op_close(void *ctx, vfs_node_t *node) {
    if (!ctx || !node)
        return -EINVAL;
    return VFS_OK;
}

static int64_t fat_op_read(void *ctx, vfs_node_t *node, uint64_t offset,
                           void *buf, size_t len) {
    if (!ctx || !node || !buf)
        return -EINVAL;
    fat_fs_t *fs = (fat_fs_t *)ctx;
    if (!fs->mounted || !fs->root)
        return -EIO;
    if (node->type == VFS_TYPE_DIR)
        return -EISDIR;
    if (node->type != VFS_TYPE_FILE)
        return -EINVAL;

    fat_node_t *n = (fat_node_t *)node->private_data;
    if (!n)
        return -EIO;
    if (len == 0 || offset >= node->size)
        return 0;

    uint64_t avail = node->size - offset;
    uint64_t want = (uint64_t)len;
    if (want > avail)
        want = avail;
    if (want > (uint64_t)INT64_MAX)
        return -EOVERFLOW;
    if (want == 0)
        return 0;

    uint64_t cluster_size = fs->cluster_size;
    if (cluster_size == 0)
        return -EIO;
    uint64_t skip = offset / cluster_size;
    if (skip > (uint64_t)fs->cluster_count)
        return -EIO;
    if (n->first_cluster == 0u)
        return -EIO;

    fat_iter_t it;
    int rc = fat_iter_init(fs, n->first_cluster, &it);
    if (rc != VFS_OK)
        return rc;
    for (uint64_t i = 0; i < skip; i++) {
        rc = fat_iter_advance(&it);
        if (rc < 0)
            return rc;
        if (rc == 1)
            return -EIO;
    }

    uint32_t B = fs->bytes_per_sector;
    uint64_t in_cluster = offset % cluster_size;
    uint8_t *dst = (uint8_t *)buf;
    uint64_t copied = 0;
    uint64_t remaining = want;

    while (remaining > 0) {
        if (it.cur < 2u || it.cur > fs->max_cluster)
            return -EIO;
        uint64_t cluster_lba = (uint64_t)fs->data_start_lba +
                               (uint64_t)(it.cur - 2u) *
                                   fs->sectors_per_cluster;
        while (remaining > 0 && in_cluster < cluster_size) {
            uint64_t sec_off = in_cluster / B;
            uint32_t byte_off = (uint32_t)(in_cluster % B);
            if (sec_off >= fs->sectors_per_cluster)
                return -EIO;
            rc = fat_read_logical(fs, cluster_lba + sec_off, g_fat_secbuf);
            if (rc != VFS_OK)
                return rc;
            uint64_t chunk = B - byte_off;
            if (chunk > remaining)
                chunk = remaining;
            if (chunk > cluster_size - in_cluster)
                chunk = cluster_size - in_cluster;
            memcpy(dst + copied, g_fat_secbuf + byte_off, (size_t)chunk);
            copied += chunk;
            remaining -= chunk;
            in_cluster += chunk;
        }
        if (remaining == 0)
            break;
        rc = fat_iter_advance(&it);
        if (rc < 0)
            return rc;
        if (rc == 1)
            return -EIO;
        in_cluster = 0;
    }
    return (int64_t)copied;
}

static int fat_op_stat(void *ctx, vfs_node_t *node, vfs_stat_t *out) {
    if (!ctx || !node || !out)
        return -EINVAL;
    out->type = node->type;
    out->mode = node->mode;
    out->size = node->size;
    return VFS_OK;
}

static int fat_op_readdir(void *ctx, vfs_node_t *node, uint32_t index,
                          vfs_dirent_t *out) {
    if (!ctx || !node || !out)
        return -EINVAL;
    if (node->type != VFS_TYPE_DIR)
        return -ENOTDIR;
    fat_node_t *dir = (fat_node_t *)node->private_data;
    if (!dir)
        return -EIO;

    fat_node_t *c = dir->first_child;
    uint32_t i = 0;
    while (c && i < index) {
        c = c->next_sibling;
        i++;
    }
    if (!c)
        return -ENOENT;

    size_t nlen = strlen(c->name);
    if (nlen > VFS_NAME_MAX)
        return -ENAMETOOLONG;
    memset(out, 0, sizeof(*out));
    memcpy(out->name, c->name, nlen + 1);
    out->type = c->vnode.type;
    out->size = c->vnode.size;
    return VFS_OK;
}

static const vfs_ops_t g_fat_ops = {
    .mount = fat_op_mount,
    .lookup = fat_op_lookup,
    .open = fat_op_open,
    .read = fat_op_read,
    .close = fat_op_close,
    .stat = fat_op_stat,
    .readdir = fat_op_readdir,
};

/* ============================================================================
 * BPB parsing and mount
 * ============================================================================ */

static int fat_parse_bpb(fat_fs_t *fs) {
    blkdev_t *dev = fs->dev;
    uint32_t S = dev->sector_size;
    if (!fat_is_power_of_two_u32(S) || S < 512u || S > FAT_SECTOR_MAX)
        return -EINVAL;
    if (!dev->read || !dev->read_only)
        return -EIO;

    int rc = blk_read(dev, 0u, 1u, g_fat_blkbounce);
    if (rc != VFS_OK)
        return rc;
    const uint8_t *bpb = g_fat_blkbounce;
    if (bpb[510] != 0x55u || bpb[511] != 0xAAu)
        return -EIO;

    uint32_t B = (uint32_t)fat_rd16(bpb + 11);
    if (!fat_is_power_of_two_u32(B) || B < 512u || B > FAT_SECTOR_MAX)
        return -EINVAL;
    uint32_t spc = (uint32_t)bpb[13];
    if (!fat_is_power_of_two_u32(spc))
        return -EINVAL;
    uint64_t cluster_bytes = (uint64_t)B * (uint64_t)spc;
    if (cluster_bytes == 0 || cluster_bytes > FAT_CLUSTER_MAX)
        return -EINVAL;

    uint32_t reserved = (uint32_t)fat_rd16(bpb + 14);
    uint32_t num_fats = (uint32_t)bpb[16];
    uint32_t root_entries = (uint32_t)fat_rd16(bpb + 17);
    uint32_t total16 = (uint32_t)fat_rd16(bpb + 19);
    uint32_t total32 = fat_rd32(bpb + 32);
    uint32_t total = total16 ? total16 : total32;
    uint32_t fat16 = (uint32_t)fat_rd16(bpb + 22);
    uint32_t fat32 = fat_rd32(bpb + 36);
    uint32_t fat_size = fat16 ? fat16 : fat32;

    if (reserved == 0u || num_fats == 0u || num_fats > 4u)
        return -EINVAL;
    if (total == 0u || fat_size == 0u)
        return -EINVAL;

    uint64_t root_dir_bytes = (uint64_t)root_entries * 32u;
    uint64_t root_dir_sectors64 = (root_dir_bytes + B - 1u) / B;
    if (root_dir_sectors64 > UINT32_MAX)
        return -EINVAL;
    uint32_t root_dir_sectors = (uint32_t)root_dir_sectors64;

    uint64_t data_start64 = (uint64_t)reserved +
                            (uint64_t)num_fats * (uint64_t)fat_size +
                            (uint64_t)root_dir_sectors;
    if (data_start64 >= (uint64_t)total)
        return -EINVAL;

    uint64_t data_sectors = (uint64_t)total - data_start64;
    uint64_t cluster_count64 = data_sectors / spc;
    if (cluster_count64 == 0u || cluster_count64 > 0x0FFFFFF5u)
        return -EINVAL;
    uint32_t cluster_count = (uint32_t)cluster_count64;
    uint8_t bits;
    if (cluster_count < 4085u)
        bits = 12u;
    else if (cluster_count < 65525u)
        bits = 16u;
    else
        bits = 32u;

    if (bits == 32u) {
        if (fat16 != 0u || root_entries != 0u)
            return -EINVAL;
        if (fat_size == 0u)
            return -EINVAL;
        if (cluster_count > 0x0FFFFFF4u)
            return -EINVAL;
    } else {
        if (fat16 == 0u)
            return -EINVAL;
        if (root_entries == 0u || root_dir_sectors == 0u)
            return -EINVAL;
    }

    /* FAT capacity must be able to address all data clusters plus 0/1. */
    uint64_t fat_bytes = (uint64_t)fat_size * (uint64_t)B;
    uint64_t need_bytes;
    if (bits == 12u)
        need_bytes = (((uint64_t)cluster_count + 2u) * 3u + 1u) / 2u;
    else if (bits == 16u)
        need_bytes = ((uint64_t)cluster_count + 2u) * 2u;
    else
        need_bytes = ((uint64_t)cluster_count + 2u) * 4u;
    if (need_bytes > fat_bytes)
        return -EINVAL;

    uint64_t total_bytes = (uint64_t)total * (uint64_t)B;
    uint64_t dev_bytes = blk_size_bytes(dev);
    if (dev_bytes == 0u || total_bytes > dev_bytes)
        return -EINVAL;

    uint32_t root_cluster = 0;
    if (bits == 32u) {
        root_cluster = fat_rd32(bpb + 44) & 0x0FFFFFFFu;
        if (root_cluster < 2u || root_cluster > cluster_count + 1u)
            return -EINVAL;
    }

    fs->bytes_per_sector = B;
    fs->sectors_per_cluster = spc;
    fs->cluster_size = (uint32_t)cluster_bytes;
    fs->reserved_sectors = reserved;
    fs->num_fats = num_fats;
    fs->fat_size_sectors = fat_size;
    fs->root_entry_count = root_entries;
    fs->total_sectors = total;
    fs->root_dir_sectors = root_dir_sectors;
    fs->root_dir_lba = reserved + num_fats * fat_size;
    fs->root_cluster = root_cluster;
    fs->fat_start_lba = reserved;
    fs->data_start_lba = (uint32_t)data_start64;
    fs->cluster_count = cluster_count;
    fs->max_cluster = cluster_count + 1u;
    fs->node_count = 0;
    fs->fat_bits = bits;
    fs->fat_cache_lba = 0;
    fs->fat_cache_valid = 0;
    return VFS_OK;
}

int fat_mount(const char *mountpoint, blkdev_t *dev) {
    if (!mountpoint || !dev)
        return -EINVAL;
    if (g_fat.mounted || g_fat.root)
        return -EEXIST;

    memset(&g_fat, 0, sizeof(g_fat));
    g_fat.dev = dev;

    int rc = fat_parse_bpb(&g_fat);
    if (rc != VFS_OK) {
        memset(&g_fat, 0, sizeof(g_fat));
        return rc;
    }

    g_fat.root = fat_alloc_root();
    if (!g_fat.root) {
        memset(&g_fat, 0, sizeof(g_fat));
        return -ENOMEM;
    }

    rc = fat_scan_dir(&g_fat, g_fat.root, 1, 0u);
    if (rc != VFS_OK) {
        fat_free_node(g_fat.root);
        memset(&g_fat, 0, sizeof(g_fat));
        return rc;
    }

    g_fat.mounted = 1;
    rc = vfs_mount(mountpoint, &g_fat_ops, &g_fat);
    if (rc != VFS_OK) {
        g_fat.mounted = 0;
        fat_free_node(g_fat.root);
        memset(&g_fat, 0, sizeof(g_fat));
        return rc;
    }

    char num[24];
    debug_print("FAT");
    if (g_fat.fat_bits == 12u)
        debug_print("12");
    else if (g_fat.fat_bits == 16u)
        debug_print("16");
    else
        debug_print("32");
    debug_print(" mount ok (clusters=");
    fat_put_u64(num, g_fat.cluster_count);
    debug_print(num);
    debug_print(", cluster_size=");
    fat_put_u64(num, g_fat.cluster_size);
    debug_print(num);
    debug_print(")\n");
    return VFS_OK;
}

/* ============================================================================
 * Boot integration and bounded read checks
 * ============================================================================ */

static uint8_t g_fat_boot_hello[64];
static uint8_t g_fat_boot_big[5000];

static int64_t fat_boot_read_all(const char *path, uint8_t *buf, size_t cap) {
    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0)
        return fd;
    size_t total = 0;
    while (total < cap) {
        int64_t n = vfs_read(fd, buf + total, cap - total);
        if (n < 0) {
            vfs_close(fd);
            return n;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    int crc = vfs_close(fd);
    if (crc != VFS_OK)
        return crc;
    return (int64_t)total;
}

static const char g_fat_expected_hello[] = "Hello from AutismOS VFS\n";

int fat_boot_init(void) {
    static const char *names[4] = { "ata0m", "ata0s", "ata1m", "ata1s" };
    blkdev_t *dev = NULL;
    for (int i = 0; i < 4; i++) {
        dev = blk_find(names[i]);
        if (dev)
            break;
    }
    if (!dev) {
        debug_print("FAT: no block device\n");
        return -ENOENT;
    }

    int rc = fat_mount("/mnt/fat", dev);
    if (rc != VFS_OK) {
        debug_print("FAT: mount failed (rc=");
        if (rc == -EIO)
            debug_print("-EIO");
        else if (rc == -EINVAL)
            debug_print("-EINVAL");
        else if (rc == -ENOMEM)
            debug_print("-ENOMEM");
        else if (rc == -ENOSPC)
            debug_print("-ENOSPC");
        else
            debug_print("error");
        debug_print(")\n");
        return rc;
    }

    vfs_dirent_t de;
    uint32_t idx = 0;
    uint32_t count = 0;
    debug_print("FAT: readdir /:");
    for (;;) {
        rc = vfs_readdir("/mnt/fat", &de, &idx);
        if (rc == -ENOENT)
            break;
        if (rc != VFS_OK) {
            debug_print(" <err>");
            break;
        }
        if (count < 64u) {
            debug_print(" ");
            debug_print(de.name);
            if (de.type == VFS_TYPE_DIR)
                debug_print("/");
        }
        count++;
    }
    debug_print("\n");

    char num[24];
    vfs_stat_t st;
    rc = vfs_stat("/mnt/fat/etc/hello.txt", &st);
    if (rc == VFS_OK) {
        int64_t n = fat_boot_read_all("/mnt/fat/etc/hello.txt",
                                      g_fat_boot_hello,
                                      sizeof(g_fat_boot_hello));
        debug_print("FAT: /etc/hello.txt size=");
        fat_put_u64(num, st.size);
        debug_print(num);
        if (n == 24 && st.size == 24 &&
            memcmp(g_fat_boot_hello, g_fat_expected_hello, 24) == 0) {
            debug_print(" read=PASS\n");
        } else {
            debug_print(" read=FAIL\n");
        }
    } else {
        debug_print("FAT: /etc/hello.txt stat failed\n");
    }

    rc = vfs_stat("/mnt/fat/big.bin", &st);
    if (rc == VFS_OK) {
        int64_t n = fat_boot_read_all("/mnt/fat/big.bin", g_fat_boot_big,
                                      sizeof(g_fat_boot_big));
        debug_print("FAT: /big.bin size=");
        fat_put_u64(num, st.size);
        debug_print(num);
        if (n < 0) {
            debug_print(" read=");
            if (n == -EIO)
                debug_print("-EIO (chain error)\n");
            else
                debug_print("FAIL\n");
        } else if (n == 5000 && st.size == 5000) {
            int ok = 1;
            for (uint32_t i = 0; i < 5000u; i++) {
                if (g_fat_boot_big[i] != (uint8_t)((i * 37u + 11u) & 0xFFu)) {
                    ok = 0;
                    break;
                }
            }
            debug_print(ok ? " pattern=PASS\n" : " pattern=FAIL\n");
        } else {
            debug_print(" read=FAIL\n");
        }
    } else {
        debug_print("FAT: /big.bin stat failed\n");
    }

    rc = vfs_stat("/mnt/fat/__autismos_missing__", &st);
    debug_print(rc == -ENOENT ? "FAT: missing -> -ENOENT PASS\n"
                        : "FAT: missing -> FAIL\n");

    rc = vfs_open("/mnt/fat/etc", VFS_O_RDONLY);
    debug_print(rc == -EISDIR ? "FAT: open dir -> -EISDIR PASS\n"
                        : "FAT: open dir -> FAIL\n");

    rc = vfs_open("/mnt/fat/etc/hello.txt", VFS_O_WRONLY);
    debug_print(rc == -EROFS ? "FAT: write open -> -EROFS PASS\n"
                       : "FAT: write open -> FAIL\n");

    return VFS_OK;
}
