#include "ramdisk.h"
#include "memory.h"
#include "kheap.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS read-only ramdisk backend.
 *
 * Archive format: USTAR tar (GNU tar --format=ustar).
 *  - 512-byte headers with "ustar\0" magic + "00" version.
 *  - Unsigned header checksum validation (checksum field treated as spaces).
 *  - Strict octal parsing for numeric fields (no base-256 GNU extensions).
 *  - Regular files: typeflag '0' or '\0'; directories: typeflag '5' (size 0).
 *  - Paths are canonical relative paths: absolute paths, "." / ".." components,
 *    empty components, and duplicate archive entries are rejected.
 *  - Data is padded to 512-byte blocks; zero end blocks are accepted, and a
 *    missing end-of-archive marker is tolerated at a clean record boundary.
 *  - File contents are referenced in place inside the reserved boot module;
 *    only the directory tree nodes are allocated from the kernel heap.
 */

#define RD_TAR_BLOCK        512ULL
#define RD_MAX_REL_PATH_LEN (VFS_PATH_MAX - 2u) /* "/" + path + NUL */

typedef struct rd_node {
    vfs_node_t vnode;
    struct rd_node *parent;
    struct rd_node *first_child;
    struct rd_node *next_sibling;
    uint64_t data_offset;       /* file bytes offset within archive */
    uint32_t child_count;
    uint8_t explicit_entry;     /* directory seen as an explicit tar entry */
    char name[];                /* NUL-terminated base name (flexible array) */
} rd_node_t;

typedef struct ramdisk {
    const uint8_t *data;
    uint64_t size;
    rd_node_t *root;
    uint32_t file_count;
    uint32_t dir_count;
} ramdisk_t;

static ramdisk_t g_boot_rd;
static int g_boot_mounted = 0;

/* ============================================================================
 * Tree helpers
 * ============================================================================ */

static rd_node_t *rd_find_child(rd_node_t *dir, const char *name, size_t name_len) {
    if (!dir || !name || name_len == 0)
        return NULL;
    for (rd_node_t *c = dir->first_child; c; c = c->next_sibling) {
        if (strlen(c->name) == name_len &&
            memcmp(c->name, name, name_len) == 0)
            return c;
    }
    return NULL;
}

static rd_node_t *rd_alloc_node(rd_node_t *parent, const char *name,
                                size_t name_len, vfs_node_type_t type,
                                uint64_t size, uint64_t data_offset) {
    if (!name || name_len == 0 || name_len > VFS_NAME_MAX)
        return NULL;

    rd_node_t *n = (rd_node_t *)kmalloc(sizeof(rd_node_t) + name_len + 1);
    if (!n)
        return NULL;

    memset(n, 0, sizeof(rd_node_t));
    memcpy(n->name, name, name_len);
    n->name[name_len] = '\0';
    n->parent = parent;
    n->data_offset = data_offset;
    n->vnode.type = type;
    n->vnode.mode = (type == VFS_TYPE_DIR) ? 0755u : 0644u;
    n->vnode.size = (type == VFS_TYPE_DIR) ? 0 : size;
    n->vnode.private_data = n;

    if (parent) {
        if (!parent->first_child) {
            parent->first_child = n;
        } else {
            rd_node_t *c = parent->first_child;
            while (c->next_sibling)
                c = c->next_sibling;
            c->next_sibling = n;
        }
        parent->child_count++;
    }
    return n;
}

static rd_node_t *rd_alloc_root(void) {
    rd_node_t *r = (rd_node_t *)kmalloc(sizeof(rd_node_t) + 1);
    if (!r)
        return NULL;
    memset(r, 0, sizeof(rd_node_t));
    r->name[0] = '\0';
    r->vnode.type = VFS_TYPE_DIR;
    r->vnode.mode = 0755u;
    r->vnode.size = 0;
    r->vnode.private_data = r;
    return r;
}

static void rd_free_node(rd_node_t *n) {
    if (!n)
        return;
    rd_node_t *c = n->first_child;
    while (c) {
        rd_node_t *next = c->next_sibling;
        rd_free_node(c);
        c = next;
    }
    kfree(n);
}

static void ramdisk_destroy(ramdisk_t *rd) {
    if (!rd)
        return;
    if (rd->root)
        rd_free_node(rd->root);
    memset(rd, 0, sizeof(*rd));
}

/* ============================================================================
 * USTAR parser helpers
 * ============================================================================ */

static int tar_is_zero_block(const uint8_t *hdr) {
    for (size_t i = 0; i < RD_TAR_BLOCK; i++) {
        if (hdr[i] != 0)
            return 0;
    }
    return 1;
}

/* Parse a strict ASCII octal field (optional leading spaces, trailing NUL/space). */
static int tar_parse_octal(const uint8_t *field, size_t len, uint64_t *out) {
    if (!field || !out)
        return -EINVAL;

    size_t i = 0;
    while (i < len && field[i] == ' ')
        i++;
    if (i == len)
        return -EINVAL;

    uint64_t value = 0;
    int digits = 0;
    while (i < len && field[i] >= '0' && field[i] <= '7') {
        uint64_t d = (uint64_t)(field[i] - '0');
        if (value > (UINT64_MAX - d) / 8)
            return -EOVERFLOW;
        value = value * 8 + d;
        digits++;
        i++;
    }
    if (digits == 0)
        return -EINVAL;

    while (i < len) {
        if (field[i] != '\0' && field[i] != ' ')
            return -EINVAL;
        i++;
    }

    *out = value;
    return VFS_OK;
}

static uint64_t tar_header_checksum(const uint8_t *hdr) {
    uint64_t sum = 0;
    for (size_t i = 0; i < RD_TAR_BLOCK; i++) {
        if (i >= 148 && i < 156)
            sum += 0x20u; /* checksum field is treated as ASCII spaces */
        else
            sum += hdr[i];
    }
    return sum;
}

static size_t tar_field_len(const uint8_t *field, size_t max_len) {
    size_t len = 0;
    while (len < max_len && field[len] != '\0')
        len++;
    return len;
}

static int tar_validate_header(const uint8_t *hdr, uint64_t *size_out) {
    if (memcmp(hdr + 257, "ustar\0", 6) != 0)
        return -EINVAL;
    if (hdr[263] != '0' || hdr[264] != '0')
        return -EINVAL;

    uint64_t stored = 0;
    int rc = tar_parse_octal(hdr + 148, 8, &stored);
    if (rc != VFS_OK)
        return rc;
    if (stored != tar_header_checksum(hdr))
        return -EIO;

    uint64_t mode = 0, uid = 0, gid = 0, size = 0, mtime = 0;
    rc = tar_parse_octal(hdr + 100, 8, &mode);
    if (rc != VFS_OK)
        return rc;
    rc = tar_parse_octal(hdr + 108, 8, &uid);
    if (rc != VFS_OK)
        return rc;
    rc = tar_parse_octal(hdr + 116, 8, &gid);
    if (rc != VFS_OK)
        return rc;
    rc = tar_parse_octal(hdr + 124, 12, &size);
    if (rc != VFS_OK)
        return rc;
    rc = tar_parse_octal(hdr + 136, 12, &mtime);
    if (rc != VFS_OK)
        return rc;

    (void)mode;
    (void)uid;
    (void)gid;
    (void)mtime;
    *size_out = size;
    return VFS_OK;
}

/*
 * Combine USTAR prefix + name into a canonical relative path.
 * Rejects absolute paths, "." / ".." components, empty components, and paths
 * that cannot be addressed through the VFS path limit.
 */
static int tar_build_path(const uint8_t *hdr, int is_dir, char *out,
                          size_t out_size) {
    size_t nlen = tar_field_len(hdr, 100);
    size_t plen = tar_field_len(hdr + 345, 155);
    if (nlen == 0)
        return -EINVAL;

    char raw[VFS_PATH_MAX + 4];
    size_t len = 0;

    if (plen > 0) {
        if (plen >= sizeof(raw))
            return -ENAMETOOLONG;
        memcpy(raw, hdr + 345, plen);
        len = plen;
        if (len + 1 >= sizeof(raw))
            return -ENAMETOOLONG;
        raw[len++] = '/';
    }
    if (len + nlen >= sizeof(raw))
        return -ENAMETOOLONG;
    memcpy(raw + len, hdr, nlen);
    len += nlen;
    raw[len] = '\0';

    if (len == 0 || raw[0] == '/')
        return -EINVAL;

    if (is_dir) {
        while (len > 0 && raw[len - 1] == '/')
            len--;
    } else if (raw[len - 1] == '/') {
        return -EINVAL;
    }
    if (len == 0)
        return -EINVAL;
    if (len > RD_MAX_REL_PATH_LEN)
        return -ENAMETOOLONG;

    size_t oi = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && raw[i] != '/')
            i++;
        size_t clen = i - start;
        if (clen == 0 || clen > VFS_NAME_MAX)
            return -EINVAL;
        if ((clen == 1 && raw[start] == '.') ||
            (clen == 2 && raw[start] == '.' && raw[start + 1] == '.'))
            return -EINVAL;

        if (oi != 0) {
            if (oi + 1 >= out_size)
                return -ENAMETOOLONG;
            out[oi++] = '/';
        }
        if (oi + clen >= out_size)
            return -ENAMETOOLONG;
        memcpy(out + oi, raw + start, clen);
        oi += clen;

        if (i < len) {
            i++; /* skip separator */
            if (i == len)
                return -EINVAL;
        }
    }
    out[oi] = '\0';
    return VFS_OK;
}

static int rd_insert_path(ramdisk_t *rd, const char *path, int is_dir,
                          uint64_t file_size, uint64_t data_offset) {
    rd_node_t *dir = rd->root;
    size_t plen = strlen(path);
    size_t pos = 0;

    while (pos < plen) {
        size_t start = pos;
        while (pos < plen && path[pos] != '/')
            pos++;
        size_t clen = pos - start;
        int last = (pos == plen);

        rd_node_t *child = rd_find_child(dir, path + start, clen);

        if (last) {
            if (is_dir) {
                if (child) {
                    if (child->vnode.type != VFS_TYPE_DIR ||
                        child->explicit_entry)
                        return -EEXIST;
                    child->explicit_entry = 1;
                } else {
                    child = rd_alloc_node(dir, path + start, clen,
                                          VFS_TYPE_DIR, 0, 0);
                    if (!child)
                        return -ENOMEM;
                    child->explicit_entry = 1;
                    rd->dir_count++;
                }
            } else {
                if (child)
                    return -EEXIST;
                child = rd_alloc_node(dir, path + start, clen,
                                      VFS_TYPE_FILE, file_size, data_offset);
                if (!child)
                    return -ENOMEM;
                child->explicit_entry = 1;
                rd->file_count++;
            }
            return VFS_OK;
        }

        if (child) {
            if (child->vnode.type != VFS_TYPE_DIR)
                return -EEXIST;
            dir = child;
        } else {
            child = rd_alloc_node(dir, path + start, clen,
                                  VFS_TYPE_DIR, 0, 0);
            if (!child)
                return -ENOMEM;
            child->explicit_entry = 0;
            rd->dir_count++;
            dir = child;
        }
        pos++; /* skip '/' */
    }
    return -EINVAL;
}

static int ramdisk_parse(ramdisk_t *rd, const void *data, uint64_t size) {
    if (!rd)
        return -EINVAL;
    memset(rd, 0, sizeof(*rd));
    if (!data || size == 0)
        return -EINVAL;

    rd->data = (const uint8_t *)data;
    rd->size = size;
    rd->root = rd_alloc_root();
    if (!rd->root) {
        memset(rd, 0, sizeof(*rd));
        return -ENOMEM;
    }

    uint64_t rec_offset = 0;
    while (rec_offset < size) {
        uint64_t avail = size - rec_offset;
        if (avail < RD_TAR_BLOCK) {
            /* Tolerate zero padding only; reject partial garbage. */
            const uint8_t *rem = rd->data + rec_offset;
            for (uint64_t i = 0; i < avail; i++) {
                if (rem[i] != 0) {
                    ramdisk_destroy(rd);
                    return -EIO;
                }
            }
            break;
        }

        const uint8_t *hdr = rd->data + rec_offset;
        if (tar_is_zero_block(hdr)) {
            /* End-of-archive marker (second zero block optional). */
            break;
        }

        uint64_t file_size = 0;
        int rc = tar_validate_header(hdr, &file_size);
        if (rc != VFS_OK) {
            ramdisk_destroy(rd);
            return rc;
        }

        char typeflag = (char)hdr[156];
        int is_dir;
        if (typeflag == '0' || typeflag == '\0')
            is_dir = 0;
        else if (typeflag == '5')
            is_dir = 1;
        else {
            ramdisk_destroy(rd);
            return -EINVAL;
        }
        if (is_dir && file_size != 0) {
            ramdisk_destroy(rd);
            return -EINVAL;
        }

        char path[VFS_PATH_MAX];
        rc = tar_build_path(hdr, is_dir, path, sizeof(path));
        if (rc != VFS_OK) {
            ramdisk_destroy(rd);
            return rc;
        }

        if (rec_offset > UINT64_MAX - RD_TAR_BLOCK) {
            ramdisk_destroy(rd);
            return -EOVERFLOW;
        }
        uint64_t data_offset = rec_offset + RD_TAR_BLOCK;
        if (file_size > size - data_offset) {
            ramdisk_destroy(rd);
            return -EIO;
        }
        if (file_size > UINT64_MAX - (RD_TAR_BLOCK - 1)) {
            ramdisk_destroy(rd);
            return -EOVERFLOW;
        }
        uint64_t padded =
            (file_size + (RD_TAR_BLOCK - 1)) & ~(RD_TAR_BLOCK - 1);
        if (padded > size - data_offset) {
            ramdisk_destroy(rd);
            return -EIO;
        }

        rc = rd_insert_path(rd, path, is_dir, file_size, data_offset);
        if (rc != VFS_OK) {
            ramdisk_destroy(rd);
            return rc;
        }

        /* padded <= size - data_offset, so the addition cannot overflow. */
        rec_offset = data_offset + padded;
    }

    return VFS_OK;
}

/* ============================================================================
 * VFS backend operations
 * ============================================================================ */

static int rd_mount(void *ctx) {
    if (!ctx)
        return -EINVAL;
    const ramdisk_t *rd = (const ramdisk_t *)ctx;
    if (!rd->data || !rd->root)
        return -EIO;
    return VFS_OK;
}

static int rd_lookup(void *ctx, const char *relpath, vfs_node_t **out) {
    if (!ctx || !relpath || !out)
        return -EINVAL;
    *out = NULL;

    ramdisk_t *rd = (ramdisk_t *)ctx;
    if (!rd->root || !rd->data)
        return -EIO;
    if (relpath[0] == '/')
        return -EINVAL;
    if (relpath[0] == '\0') {
        *out = &rd->root->vnode;
        return VFS_OK;
    }

    rd_node_t *cur = rd->root;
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

        rd_node_t *child = rd_find_child(cur, p, clen);
        if (!child)
            return -ENOENT;

        p += clen;
        if (*p == '\0') {
            *out = &child->vnode;
            return VFS_OK;
        }
        p++; /* skip '/' */
        if (*p == '\0')
            return -EINVAL;
        cur = child;
    }
    return -ENOENT;
}

static int rd_open(void *ctx, vfs_node_t *node, uint32_t flags) {
    (void)flags;
    if (!ctx || !node)
        return -EINVAL;
    return VFS_OK;
}

static int64_t rd_read(void *ctx, vfs_node_t *node, uint64_t offset,
                       void *buf, size_t len) {
    if (!ctx || !node || !buf)
        return -EINVAL;
    ramdisk_t *rd = (ramdisk_t *)ctx;
    const rd_node_t *n = (const rd_node_t *)node->private_data;
    if (!n || !rd->data)
        return -EIO;
    if (node->type == VFS_TYPE_DIR)
        return -EISDIR;
    if (node->type != VFS_TYPE_FILE)
        return -EINVAL;
    if (n->data_offset > rd->size ||
        node->size > rd->size - n->data_offset)
        return -EIO;

    if (len == 0 || offset >= node->size)
        return 0;

    uint64_t avail = node->size - offset;
    size_t nbytes = len;
    if ((uint64_t)nbytes > avail)
        nbytes = (size_t)avail;
    if ((uint64_t)nbytes > (uint64_t)INT64_MAX)
        return -EOVERFLOW;

    uint64_t src_off = n->data_offset + offset;
    memcpy(buf, rd->data + (size_t)src_off, nbytes);
    return (int64_t)nbytes;
}

static int rd_close(void *ctx, vfs_node_t *node) {
    if (!ctx || !node)
        return -EINVAL;
    return VFS_OK;
}

static int rd_stat(void *ctx, vfs_node_t *node, vfs_stat_t *out) {
    if (!ctx || !node || !out)
        return -EINVAL;
    out->type = node->type;
    out->mode = node->mode;
    out->size = node->size;
    return VFS_OK;
}

static int rd_readdir(void *ctx, vfs_node_t *node, uint32_t index,
                      vfs_dirent_t *out) {
    if (!ctx || !node || !out)
        return -EINVAL;
    if (node->type != VFS_TYPE_DIR)
        return -ENOTDIR;

    const rd_node_t *n = (const rd_node_t *)node->private_data;
    if (!n)
        return -EIO;

    const rd_node_t *c = n->first_child;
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

static const vfs_ops_t g_ramdisk_ops = {
    .mount = rd_mount,
    .lookup = rd_lookup,
    .open = rd_open,
    .read = rd_read,
    .close = rd_close,
    .stat = rd_stat,
    .readdir = rd_readdir,
};

/* ============================================================================
 * Boot module discovery + mount
 * ============================================================================ */

int ramdisk_boot_init(void) {
    if (g_boot_mounted)
        return VFS_OK;

    const boot_module_t *mod = boot_module_find("initrd");
    if (!mod)
        mod = boot_module_find("bootfs");
    if (!mod) {
        debug_print("VFS: no bootfs\n");
        return -ENOENT;
    }

    memset(&g_boot_rd, 0, sizeof(g_boot_rd));
    int rc = ramdisk_parse(&g_boot_rd, (const void *)(uintptr_t)mod->start,
                           mod->size);
    if (rc != VFS_OK) {
        debug_print("ramdisk: invalid archive (");
        debug_print(mod->name);
        debug_print(")\n");
        return rc;
    }

    char num[12];
    debug_print("ramdisk: ");
    itoa(num, 'd', (int)g_boot_rd.file_count);
    debug_print(num);
    debug_print(" files, ");
    itoa(num, 'd', (int)g_boot_rd.dir_count);
    debug_print(num);
    debug_print(" dirs\n");

    rc = vfs_mount("/", &g_ramdisk_ops, &g_boot_rd);
    if (rc != VFS_OK) {
        debug_print("ramdisk: VFS mount failed\n");
        ramdisk_destroy(&g_boot_rd);
        return rc;
    }

    g_boot_mounted = 1;
    return VFS_OK;
}

/* ============================================================================
 * Self-tests
 * ============================================================================ */

static int rd_selftest_fail(const char *what) {
    debug_print("ramdisk: selftest FAIL: ");
    debug_print(what);
    debug_print("\n");
    return -EIO;
}

#define RD_TEST(cond, what) \
    do { \
        if (!(cond)) \
            return rd_selftest_fail(what); \
    } while (0)

/* Build a synthetic USTAR header in a 512-byte block. */
static void tar_test_put_octal(uint8_t *field, size_t len, uint64_t value) {
    memset(field, '0', len);
    if (len == 0)
        return;
    size_t pos = len;
    field[--pos] = '\0';
    while (pos > 0) {
        field[--pos] = (uint8_t)('0' + (value & 7u));
        value >>= 3;
        if (value == 0)
            break;
    }
}

static void tar_test_put_checksum(uint8_t *field, uint64_t value) {
    for (int i = 0; i < 8; i++)
        field[i] = ' ';
    uint64_t v = value;
    for (int i = 5; i >= 0; i--) {
        field[i] = (uint8_t)('0' + (v & 7u));
        v >>= 3;
    }
    field[6] = '\0';
    field[7] = ' ';
}

static void tar_test_fix_checksum(uint8_t *hdr) {
    for (int i = 148; i < 156; i++)
        hdr[i] = ' ';
    tar_test_put_checksum(hdr + 148, tar_header_checksum(hdr));
}

static void tar_test_header(uint8_t *hdr, const char *name, uint64_t size,
                            char typeflag) {
    memset(hdr, 0, RD_TAR_BLOCK);
    size_t nlen = strlen(name);
    if (nlen > 99)
        nlen = 99;
    memcpy(hdr, name, nlen);
    tar_test_put_octal(hdr + 100, 8, 0644u);
    tar_test_put_octal(hdr + 108, 8, 0);
    tar_test_put_octal(hdr + 116, 8, 0);
    tar_test_put_octal(hdr + 124, 12, size);
    tar_test_put_octal(hdr + 136, 12, 0);
    hdr[156] = (uint8_t)typeflag;
    memcpy(hdr + 257, "ustar\0", 6);
    hdr[263] = '0';
    hdr[264] = '0';
    tar_test_fix_checksum(hdr);
}

#define RD_TEST_TAR_CAP 16384u
static uint8_t g_rd_test_tar[RD_TEST_TAR_CAP];

static int tar_test_append(uint64_t *off, const char *name, uint64_t size,
                           char typeflag, const uint8_t *data) {
    if (*off > RD_TEST_TAR_CAP - RD_TAR_BLOCK)
        return -ENOSPC;
    uint8_t *hdr = g_rd_test_tar + *off;
    tar_test_header(hdr, name, size, typeflag);
    *off += RD_TAR_BLOCK;

    if (size > 0) {
        if (size > UINT64_MAX - (RD_TAR_BLOCK - 1))
            return -EOVERFLOW;
        uint64_t padded =
            (size + (RD_TAR_BLOCK - 1)) & ~(RD_TAR_BLOCK - 1);
        if (padded > RD_TEST_TAR_CAP - *off)
            return -ENOSPC;
        uint8_t *dst = g_rd_test_tar + *off;
        memset(dst, 0, (size_t)padded);
        if (data)
            memcpy(dst, data, (size_t)size);
        *off += padded;
    }
    return VFS_OK;
}

static int rd_selftest_parse(void) {
    ramdisk_t t;
    memset(&t, 0, sizeof(t));

    /* ---- Valid archive: explicit dir, nested file, empty, implicit dir ---- */
    memset(g_rd_test_tar, 0, sizeof(g_rd_test_tar));
    uint64_t off = 0;
    RD_TEST(tar_test_append(&off, "dir/", 0, '5', NULL) == VFS_OK,
            "build dir entry");
    RD_TEST(tar_test_append(&off, "dir/file.txt", 5, '0',
                            (const uint8_t *)"hello") == VFS_OK,
            "build file entry");
    RD_TEST(tar_test_append(&off, "empty", 0, '0', NULL) == VFS_OK,
            "build empty entry");
    RD_TEST(tar_test_append(&off, "implicit/child", 3, '0',
                            (const uint8_t *)"abc") == VFS_OK,
            "build implicit entry");
    /* No end blocks: parser must tolerate a clean record boundary. */
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, off) == VFS_OK,
            "parse valid tar");
    RD_TEST(t.file_count == 3 && t.dir_count == 2, "valid archive counts");

    vfs_node_t *root = NULL;
    vfs_node_t *node = NULL;
    RD_TEST(rd_lookup(&t, "", &root) == VFS_OK && root &&
                root->type == VFS_TYPE_DIR, "lookup root");
    RD_TEST(rd_lookup(&t, "dir/file.txt", &node) == VFS_OK && node &&
                node->type == VFS_TYPE_FILE && node->size == 5,
            "lookup nested file");
    RD_TEST(rd_lookup(&t, "dir", &node) == VFS_OK && node &&
                node->type == VFS_TYPE_DIR, "lookup dir");
    RD_TEST(rd_lookup(&t, "implicit/child", &node) == VFS_OK && node &&
                node->size == 3, "lookup implicit parent");
    RD_TEST(rd_lookup(&t, "missing", &node) == -ENOENT,
            "lookup missing");
    RD_TEST(rd_lookup(&t, "dir/file.txt/x", &node) == -ENOTDIR,
            "lookup through file");

    uint8_t rbuf[32];
    RD_TEST(rd_lookup(&t, "dir/file.txt", &node) == VFS_OK,
            "reload nested file");
    RD_TEST(rd_read(&t, node, 0, rbuf, 5) == 5 &&
                memcmp(rbuf, "hello", 5) == 0, "read full file");
    RD_TEST(rd_read(&t, node, 3, rbuf, 10) == 2 &&
                memcmp(rbuf, "lo", 2) == 0, "read offset clamp");
    RD_TEST(rd_read(&t, node, 5, rbuf, 1) == 0, "read EOF");
    RD_TEST(rd_read(&t, node, 0x100000000ULL, rbuf, 1) == 0,
            "read 64-bit offset");

    vfs_stat_t st;
    RD_TEST(rd_lookup(&t, "dir/file.txt", &node) == VFS_OK &&
                rd_stat(&t, node, &st) == VFS_OK &&
                st.type == VFS_TYPE_FILE && st.mode == 0644u &&
                st.size == 5, "stat file");
    RD_TEST(rd_lookup(&t, "empty", &node) == VFS_OK &&
                rd_stat(&t, node, &st) == VFS_OK && st.size == 0,
            "stat empty file");

    vfs_dirent_t de;
    RD_TEST(rd_readdir(&t, root, 0, &de) == VFS_OK &&
                memcmp(de.name, "dir", 4) == 0 &&
                de.type == VFS_TYPE_DIR, "readdir root[0]");
    RD_TEST(rd_readdir(&t, root, 3, &de) == -ENOENT,
            "readdir root end");
    RD_TEST(rd_lookup(&t, "dir", &node) == VFS_OK, "reload dir");
    RD_TEST(rd_readdir(&t, node, 0, &de) == VFS_OK &&
                memcmp(de.name, "file.txt", 9) == 0 && de.size == 5,
            "readdir dir[0]");
    RD_TEST(rd_readdir(&t, node, 1, &de) == -ENOENT,
            "readdir dir end");
    RD_TEST(rd_open(&t, node, VFS_O_RDONLY) == VFS_OK &&
                rd_close(&t, node) == VFS_OK, "open/close hooks");

    ramdisk_destroy(&t);

    /* ---- Header checksum mismatch --------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "bad", 0, '0');
    g_rd_test_tar[0] = 'B';
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EIO,
            "reject bad checksum");

    /* ---- Absolute path --------------------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "/abs", 0, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EINVAL,
            "reject absolute path");

    /* ---- ".." component -------------------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "../evil", 0, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EINVAL,
            "reject dotdot path");

    /* ---- "." component --------------------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "./dot", 0, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EINVAL,
            "reject dot path");

    /* ---- Duplicate entry ------------------------------------------------ */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "dup.txt", 0, '0');
    tar_test_header(g_rd_test_tar + RD_TAR_BLOCK, "dup.txt", 0, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 1024) == -EEXIST,
            "reject duplicate path");

    /* ---- Unsupported typeflag ------------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "link", 0, '1');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EINVAL,
            "reject unsupported typeflag");

    /* ---- Bad octal size field (checksum recomputed) --------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "octal", 0, '0');
    g_rd_test_tar[124] = '8';
    tar_test_fix_checksum(g_rd_test_tar);
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EINVAL,
            "reject bad octal size");

    /* ---- Truncated data area -------------------------------------------- */
    memset(g_rd_test_tar, 0, 1024);
    tar_test_header(g_rd_test_tar, "trunc", 100, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 512) == -EIO,
            "reject truncated data");

    /* ---- Explicit zero end blocks accepted ------------------------------ */
    memset(g_rd_test_tar, 0, 2048);
    tar_test_header(g_rd_test_tar, "ok.txt", 0, '0');
    RD_TEST(ramdisk_parse(&t, g_rd_test_tar, 2048) == VFS_OK,
            "accept zero end blocks");
    RD_TEST(t.file_count == 1 && t.dir_count == 0, "end-block archive counts");
    ramdisk_destroy(&t);

    debug_print("ramdisk: parser selftest PASS\n");
    return VFS_OK;
}

static int rd_build_abs_path(const rd_node_t *node, char *out,
                             size_t out_size) {
    if (!node || !out || out_size < 2)
        return -EINVAL;
    if (!node->parent) {
        out[0] = '/';
        out[1] = '\0';
        return VFS_OK;
    }

    char parent[VFS_PATH_MAX];
    int rc = rd_build_abs_path(node->parent, parent, sizeof(parent));
    if (rc != VFS_OK)
        return rc;

    size_t plen = strlen(parent);
    size_t nlen = strlen(node->name);
    size_t need = plen + (plen == 1 ? 0 : 1) + nlen + 1;
    if (need > out_size)
        return -ENAMETOOLONG;

    memcpy(out, parent, plen);
    size_t pos = plen;
    if (plen != 1)
        out[pos++] = '/';
    memcpy(out + pos, node->name, nlen + 1);
    return VFS_OK;
}

static int rd_vfs_walk(const rd_node_t *dir, const char *dir_abs,
                       const rd_node_t **sample, uint32_t *checked) {
    for (const rd_node_t *c = dir->first_child; c; c = c->next_sibling) {
        char path[VFS_PATH_MAX];
        size_t plen = strlen(dir_abs);
        size_t nlen = strlen(c->name);

        if (plen == 1 && dir_abs[0] == '/') {
            if (1 + nlen + 1 > sizeof(path))
                return -ENAMETOOLONG;
            path[0] = '/';
            memcpy(path + 1, c->name, nlen + 1);
        } else {
            if (plen + 1 + nlen + 1 > sizeof(path))
                return -ENAMETOOLONG;
            memcpy(path, dir_abs, plen);
            path[plen] = '/';
            memcpy(path + plen + 1, c->name, nlen + 1);
        }

        vfs_stat_t st;
        int rc = vfs_stat(path, &st);
        if (rc != VFS_OK)
            return rc;
        if (st.type != c->vnode.type || st.mode != c->vnode.mode ||
            st.size != c->vnode.size)
            return -EIO;
        (*checked)++;

        if (c->vnode.type == VFS_TYPE_FILE && c->vnode.size > 0) {
            /* Pick the largest file to exercise multi-chunk reads. */
            if (!*sample || c->vnode.size > (*sample)->vnode.size)
                *sample = c;
        }
        if (c->vnode.type == VFS_TYPE_DIR) {
            rc = rd_vfs_walk(c, path, sample, checked);
            if (rc != VFS_OK)
                return rc;
        }
    }
    return VFS_OK;
}

static int rd_selftest_vfs(void) {
    const ramdisk_t *rd = &g_boot_rd;
    RD_TEST(rd->root != NULL && rd->data != NULL, "mounted boot ramdisk");

    vfs_stat_t st;
    RD_TEST(vfs_stat("/", &st) == VFS_OK && st.type == VFS_TYPE_DIR,
            "VFS stat /");

    uint32_t idx = 0;
    uint32_t entries = 0;
    vfs_dirent_t de;
    for (;;) {
        int rc = vfs_readdir("/", &de, &idx);
        if (rc == -ENOENT)
            break;
        RD_TEST(rc == VFS_OK, "VFS readdir /");
        RD_TEST(de.name[0] != '\0' &&
                    (de.type == VFS_TYPE_FILE || de.type == VFS_TYPE_DIR),
                "VFS readdir entry type");
        entries++;
    }
    RD_TEST(entries == rd->root->child_count, "VFS readdir count");

    const rd_node_t *sample = NULL;
    uint32_t checked = 0;
    int rc = rd_vfs_walk(rd->root, "/", &sample, &checked);
    RD_TEST(rc == VFS_OK, "VFS stat walk");
    RD_TEST(checked == rd->file_count + rd->dir_count,
            "VFS stat node count");
    RD_TEST(sample != NULL, "fixture contains a non-empty file");

    char abs[VFS_PATH_MAX];
    rc = rd_build_abs_path(sample, abs, sizeof(abs));
    RD_TEST(rc == VFS_OK, "build sample path");

    int fd = vfs_open(abs, VFS_O_RDONLY);
    RD_TEST(fd >= 0, "VFS open sample file");

    uint64_t total = sample->vnode.size;
    uint64_t check_len = total > 65536u ? 65536u : total;
    uint8_t buf[128];
    uint64_t pos = 0;
    while (pos < check_len) {
        size_t chunk = sizeof(buf);
        if ((uint64_t)chunk > check_len - pos)
            chunk = (size_t)(check_len - pos);
        int64_t n = vfs_read(fd, buf, chunk);
        RD_TEST(n == (int64_t)chunk, "VFS read sample chunk");
        RD_TEST(memcmp(buf, rd->data + sample->data_offset + pos,
                       chunk) == 0, "VFS read sample data");
        pos += (uint64_t)n;
    }
    if (check_len == total)
        RD_TEST(vfs_read(fd, buf, sizeof(buf)) == 0, "VFS read EOF");
    RD_TEST(vfs_close(fd) == VFS_OK, "VFS close sample file");

    RD_TEST(vfs_open("/", VFS_O_RDONLY) == -EISDIR,
            "VFS open dir EISDIR");
    uint32_t fi = 0;
    RD_TEST(vfs_readdir(abs, &de, &fi) == -ENOTDIR,
            "VFS readdir file ENOTDIR");
    RD_TEST(vfs_stat("/__autismos_missing__", &st) == -ENOENT,
            "VFS stat missing ENOENT");

    debug_print("ramdisk: VFS stat/open/read/readdir PASS\n");
    return VFS_OK;
}

int ramdisk_selftest(void) {
    int rc = rd_selftest_parse();
    if (rc != VFS_OK)
        return rc;
    return rd_selftest_vfs();
}
