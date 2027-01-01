#include "vfs.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS Virtual File System core.
 *
 * Single-address-space, synchronous, read-only milestone:
 *  - Normalized absolute paths (".", ".." clamped at root, "//" collapsed).
 *  - Longest mount-prefix match; backends see a path relative to their mount
 *    without a leading slash ("" is the mount root).
 *  - Bounded global mount table (VFS_MAX_MOUNTS) and fd table (VFS_MAX_FDS).
 *  - All failures are negative errno values from include/errno.h.
 */

struct vfs_mount {
    int used;
    char mountpoint[VFS_PATH_MAX];
    const vfs_ops_t *ops;
    void *ctx;
    uint32_t flags;
};

typedef struct vfs_fd {
    int used;
    vfs_mount_t *mount;
    vfs_node_t *node;
    uint64_t offset;
    uint32_t flags;
} vfs_fd_t;

static vfs_mount_t g_mounts[VFS_MAX_MOUNTS];
static vfs_fd_t g_fds[VFS_MAX_FDS];

/* ============================================================================
 * Small helpers
 * ============================================================================ */

static int vfs_streq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

/* ============================================================================
 * Path normalization
 * ============================================================================ */

static int normalize_impl(const char *path, char *out, size_t out_size) {
    if (!path || !out || out_size == 0)
        return -EINVAL;

    size_t plen = strlen(path);
    if (plen == 0)
        return -ENOENT;
    if (plen >= VFS_PATH_MAX)
        return -ENAMETOOLONG;
    if (out_size < 2)
        return -ENAMETOOLONG;

    size_t len = 1;
    out[0] = '/';

    size_t i = 0;
    while (i < plen) {
        while (i < plen && path[i] == '/')
            i++;
        if (i >= plen)
            break;

        size_t start = i;
        while (i < plen && path[i] != '/')
            i++;
        size_t clen = i - start;

        if (clen > VFS_NAME_MAX)
            return -ENAMETOOLONG;

        if (clen == 1 && path[start] == '.')
            continue;

        if (clen == 2 && path[start] == '.' && path[start + 1] == '.') {
            /* Pop the last component, clamped at root. */
            if (len > 1) {
                while (len > 1 && out[len - 1] != '/')
                    len--;
                if (len > 1)
                    len--;
            }
            continue;
        }

        size_t need = clen + (len > 1 ? 1 : 0);
        if (len + need >= out_size || len + need >= VFS_PATH_MAX)
            return -ENAMETOOLONG;

        if (len > 1)
            out[len++] = '/';
        memcpy(out + len, path + start, clen);
        len += clen;
    }

    out[len] = '\0';
    return VFS_OK;
}

int vfs_normalize_path(const char *path, char *out, size_t out_size) {
    return normalize_impl(path, out, out_size);
}

/* ============================================================================
 * Mount table / resolution
 * ============================================================================ */

static vfs_mount_t *find_mount(const char *norm) {
    vfs_mount_t *best = NULL;
    size_t best_len = 0;
    size_t nlen = strlen(norm);

    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        vfs_mount_t *m = &g_mounts[i];
        if (!m->used)
            continue;

        size_t mlen = strlen(m->mountpoint);
        if (mlen > nlen)
            continue;
        if (memcmp(norm, m->mountpoint, mlen) != 0)
            continue;

        if (mlen == 1) {
            /* "/" matches every normalized absolute path. */
        } else if (mlen == nlen) {
            /* Exact mountpoint match. */
        } else if (norm[mlen] != '/') {
            /* Component boundary check: "/mnt" must not match "/mnt2". */
            continue;
        }

        if (!best || mlen > best_len) {
            best = m;
            best_len = mlen;
        }
    }
    return best;
}

static const char *mount_relpath(const vfs_mount_t *m, const char *norm) {
    size_t mlen = strlen(m->mountpoint);
    if (mlen == 1)
        return norm + 1; /* "/" -> "", "/a" -> "a" */
    if (norm[mlen] == '\0')
        return "";       /* exact mountpoint */
    return norm + mlen + 1;
}

static int resolve_path(const char *path, char *norm_out, size_t norm_size,
                        vfs_mount_t **mount_out, const char **rel_out) {
    if (!path || !norm_out || !mount_out || !rel_out)
        return -EINVAL;

    int rc = normalize_impl(path, norm_out, norm_size);
    if (rc != VFS_OK)
        return rc;

    vfs_mount_t *m = find_mount(norm_out);
    if (!m)
        return -ENOENT;

    *mount_out = m;
    *rel_out = mount_relpath(m, norm_out);
    return VFS_OK;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

int vfs_init(void) {
    memset(g_mounts, 0, sizeof(g_mounts));
    memset(g_fds, 0, sizeof(g_fds));
    return VFS_OK;
}

int vfs_mount_ex(const char *mountpoint, const vfs_ops_t *ops, void *ctx,
                 uint32_t flags) {
    if (!mountpoint || !ops || !ops->lookup)
        return -EINVAL;
    if (flags & ~VFS_MOUNT_VALID_MASK)
        return -EINVAL;
    if ((flags & VFS_MOUNT_READONLY) == 0)
        return -ENOTSUP; /* writable mounts are not supported yet */

    char norm[VFS_PATH_MAX];
    int rc = normalize_impl(mountpoint, norm, sizeof(norm));
    if (rc != VFS_OK)
        return rc;

    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used && vfs_streq(g_mounts[i].mountpoint, norm))
            return -EEXIST;
    }

    int slot = -1;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -ENOSPC;

    vfs_mount_t *m = &g_mounts[slot];
    memset(m, 0, sizeof(*m));
    size_t nlen = strlen(norm);
    memcpy(m->mountpoint, norm, nlen + 1);
    m->ops = ops;
    m->ctx = ctx;
    m->flags = flags;

    if (ops->mount) {
        rc = ops->mount(ctx);
        if (rc != VFS_OK) {
            memset(m, 0, sizeof(*m));
            return rc < 0 ? rc : -EIO;
        }
    }

    m->used = 1;
    return VFS_OK;
}

int vfs_mount(const char *mountpoint, const vfs_ops_t *ops, void *ctx) {
    return vfs_mount_ex(mountpoint, ops, ctx, VFS_MOUNT_READONLY);
}

uint32_t vfs_enumerate_mounts(vfs_mount_info_t *out, uint32_t max) {
    if (!out || max == 0)
        return 0;
    uint32_t written = 0;
    for (int i = 0; i < VFS_MAX_MOUNTS && written < max; i++) {
        const vfs_mount_t *m = &g_mounts[i];
        if (!m->used)
            continue;
        vfs_mount_info_t *dst = &out[written];
        memset(dst, 0, sizeof(*dst));
        size_t len = strlen(m->mountpoint);
        if (len >= VFS_PATH_MAX)
            len = VFS_PATH_MAX - 1;
        memcpy(dst->mountpoint, m->mountpoint, len);
        dst->mountpoint[len] = '\0';
        dst->ops = m->ops;
        dst->ctx = m->ctx;
        dst->flags = m->flags;
        written++;
    }
    return written;
}

int vfs_lookup(const char *path, vfs_node_t **out) {
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!path)
        return -EINVAL;

    char norm[VFS_PATH_MAX];
    vfs_mount_t *m = NULL;
    const char *rel = NULL;
    int rc = resolve_path(path, norm, sizeof(norm), &m, &rel);
    if (rc != VFS_OK)
        return rc;

    vfs_node_t *node = NULL;
    rc = m->ops->lookup(m->ctx, rel, &node);
    if (rc != VFS_OK)
        return rc < 0 ? rc : -EIO;
    if (!node)
        return -EIO;

    *out = node;
    return VFS_OK;
}

int vfs_open(const char *path, uint32_t flags) {
    if (!path)
        return -EINVAL;
    if (flags & ~VFS_O_VALID_MASK)
        return -EINVAL;

    char norm[VFS_PATH_MAX];
    vfs_mount_t *m = NULL;
    const char *rel = NULL;
    int rc = resolve_path(path, norm, sizeof(norm), &m, &rel);
    if (rc != VFS_OK)
        return rc;

    vfs_node_t *node = NULL;
    rc = m->ops->lookup(m->ctx, rel, &node);
    if (rc != VFS_OK)
        return rc < 0 ? rc : -EIO;
    if (!node)
        return -EIO;

    if (node->type == VFS_TYPE_DIR)
        return -EISDIR;
    if (node->type != VFS_TYPE_FILE && node->type != VFS_TYPE_CHARDEV)
        return -EINVAL;

    if ((flags & VFS_O_ACCMODE) != VFS_O_RDONLY)
        return -EROFS;

    int slot = -1;
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (!g_fds[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -EMFILE;

    if (m->ops->open) {
        rc = m->ops->open(m->ctx, node, flags);
        if (rc != VFS_OK)
            return rc < 0 ? rc : -EIO;
    }

    vfs_fd_t *f = &g_fds[slot];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    f->mount = m;
    f->node = node;
    f->offset = 0;
    f->flags = flags;
    return slot;
}

int64_t vfs_read(int fd, void *buf, size_t len) {
    if (fd < 0 || fd >= VFS_MAX_FDS)
        return -EBADF;

    vfs_fd_t *f = &g_fds[fd];
    if (!f->used || !f->node || !f->mount)
        return -EBADF;

    if (f->node->type == VFS_TYPE_DIR)
        return -EISDIR;
    if (len == 0)
        return 0;
    if (!buf)
        return -EINVAL;
    if (!f->mount->ops->read)
        return -ENOTSUP;

    if ((uint64_t)len > (uint64_t)INT64_MAX)
        return -EOVERFLOW;

    uint64_t off = f->offset;
    if (off + (uint64_t)len < off)
        return -EOVERFLOW;

    int64_t n = f->mount->ops->read(f->mount->ctx, f->node, off, buf, len);
    if (n < 0)
        return n;
    if ((uint64_t)n > (uint64_t)len)
        return -EIO;

    f->offset = off + (uint64_t)n;
    return n;
}

int vfs_close(int fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS)
        return -EBADF;

    vfs_fd_t *f = &g_fds[fd];
    if (!f->used)
        return -EBADF;

    int rc = VFS_OK;
    if (f->mount && f->mount->ops->close) {
        rc = f->mount->ops->close(f->mount->ctx, f->node);
        if (rc > 0)
            rc = -EIO;
    }

    memset(f, 0, sizeof(*f));
    return rc;
}

int vfs_stat(const char *path, vfs_stat_t *out) {
    if (!path || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));

    char norm[VFS_PATH_MAX];
    vfs_mount_t *m = NULL;
    const char *rel = NULL;
    int rc = resolve_path(path, norm, sizeof(norm), &m, &rel);
    if (rc != VFS_OK)
        return rc;

    vfs_node_t *node = NULL;
    rc = m->ops->lookup(m->ctx, rel, &node);
    if (rc != VFS_OK)
        return rc < 0 ? rc : -EIO;
    if (!node)
        return -EIO;

    if (m->ops->stat) {
        rc = m->ops->stat(m->ctx, node, out);
        if (rc != VFS_OK)
            return rc < 0 ? rc : -EIO;
        return VFS_OK;
    }

    out->type = node->type;
    out->mode = node->mode;
    out->size = node->size;
    return VFS_OK;
}

int vfs_readdir(const char *path, vfs_dirent_t *out, uint32_t *index) {
    if (!path || !out || !index)
        return -EINVAL;

    char norm[VFS_PATH_MAX];
    vfs_mount_t *m = NULL;
    const char *rel = NULL;
    int rc = resolve_path(path, norm, sizeof(norm), &m, &rel);
    if (rc != VFS_OK)
        return rc;

    vfs_node_t *node = NULL;
    rc = m->ops->lookup(m->ctx, rel, &node);
    if (rc != VFS_OK)
        return rc < 0 ? rc : -EIO;
    if (!node)
        return -EIO;

    if (node->type != VFS_TYPE_DIR)
        return -ENOTDIR;
    if (!m->ops->readdir)
        return -ENOTSUP;
    if (*index == 0xFFFFFFFFu)
        return -EOVERFLOW;

    memset(out, 0, sizeof(*out));
    rc = m->ops->readdir(m->ctx, node, *index, out);
    if (rc != VFS_OK)
        return rc < 0 ? rc : -EIO;

    out->name[VFS_NAME_MAX] = '\0';
    (*index)++;
    return VFS_OK;
}

/* ============================================================================
 * In-kernel self-test (fake read-only backend)
 * ============================================================================ */

typedef enum {
    FAKE_DIR_ROOT = 1,
    FAKE_DIR_SUB = 2,
    FAKE_DIR_MNT = 3
} fake_dir_t;

typedef struct fake_node {
    vfs_node_t vnode;
    const char *path;   /* relative to the mount root, "" for root */
    const char *data;   /* file contents (NULL for directories) */
    uint32_t dir_id;    /* listing id for directories */
} fake_node_t;

typedef struct fake_ctx {
    fake_node_t *nodes;
    size_t node_count;
    int mount_calls;
    int open_calls;
    int close_calls;
    int read_calls;
    int readdir_calls;
} fake_ctx_t;

typedef struct fake_dirent {
    const char *name;
    vfs_node_type_t type;
    uint64_t size;
} fake_dirent_t;

static fake_node_t g_fake_root_nodes[] = {
    { .path = "", .data = NULL, .dir_id = FAKE_DIR_ROOT,
      .vnode = { VFS_TYPE_DIR, 0755u, 0, NULL } },
    { .path = "hello.txt", .data = "Hello VFS!\n", .dir_id = 0,
      .vnode = { VFS_TYPE_FILE, 0644u, 0, NULL } },
    { .path = "empty.txt", .data = "", .dir_id = 0,
      .vnode = { VFS_TYPE_FILE, 0644u, 0, NULL } },
    { .path = "dir", .data = NULL, .dir_id = FAKE_DIR_SUB,
      .vnode = { VFS_TYPE_DIR, 0755u, 0, NULL } },
    { .path = "dir/nested.txt", .data = "nested\n", .dir_id = 0,
      .vnode = { VFS_TYPE_FILE, 0600u, 0, NULL } },
};

static fake_node_t g_fake_mnt_nodes[] = {
    { .path = "", .data = NULL, .dir_id = FAKE_DIR_MNT,
      .vnode = { VFS_TYPE_DIR, 0755u, 0, NULL } },
    { .path = "second.txt", .data = "second mount\n", .dir_id = 0,
      .vnode = { VFS_TYPE_FILE, 0644u, 0, NULL } },
};

static const fake_dirent_t g_fake_root_list[] = {
    { "hello.txt", VFS_TYPE_FILE, 11 },
    { "empty.txt", VFS_TYPE_FILE, 0 },
    { "dir", VFS_TYPE_DIR, 0 },
};

static const fake_dirent_t g_fake_sub_list[] = {
    { "nested.txt", VFS_TYPE_FILE, 7 },
};

static const fake_dirent_t g_fake_mnt_list[] = {
    { "second.txt", VFS_TYPE_FILE, 13 },
};

static void fake_setup_nodes(fake_node_t *nodes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        nodes[i].vnode.private_data = &nodes[i];
        if (nodes[i].data)
            nodes[i].vnode.size = (uint64_t)strlen(nodes[i].data);
    }
}

static int fake_mount(void *ctx) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    if (fc)
        fc->mount_calls++;
    return VFS_OK;
}

static int fake_lookup(void *ctx, const char *relpath, vfs_node_t **out) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!fc || !relpath)
        return -EINVAL;

    for (size_t i = 0; i < fc->node_count; i++) {
        if (vfs_streq(fc->nodes[i].path, relpath)) {
            *out = &fc->nodes[i].vnode;
            return VFS_OK;
        }
    }
    return -ENOENT;
}

static int fake_open(void *ctx, vfs_node_t *node, uint32_t flags) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    (void)node;
    (void)flags;
    if (fc)
        fc->open_calls++;
    return VFS_OK;
}

static int64_t fake_read(void *ctx, vfs_node_t *node, uint64_t offset,
                         void *buf, size_t len) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    if (fc)
        fc->read_calls++;
    if (!node || !buf)
        return -EINVAL;

    fake_node_t *fn = (fake_node_t *)node->private_data;
    if (!fn)
        return -EIO;
    if (node->type == VFS_TYPE_DIR)
        return -EISDIR;

    uint64_t size = node->size;
    if (offset >= size)
        return 0;

    uint64_t avail = size - offset;
    size_t n = len;
    if ((uint64_t)n > avail)
        n = (size_t)avail;

    memcpy(buf, fn->data + (size_t)offset, n);
    return (int64_t)n;
}

static int fake_close(void *ctx, vfs_node_t *node) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    (void)node;
    if (fc)
        fc->close_calls++;
    return VFS_OK;
}

static int fake_stat(void *ctx, vfs_node_t *node, vfs_stat_t *out) {
    (void)ctx;
    if (!node || !out)
        return -EINVAL;
    out->type = node->type;
    out->mode = node->mode;
    out->size = node->size;
    return VFS_OK;
}

static int fake_readdir(void *ctx, vfs_node_t *node, uint32_t index,
                        vfs_dirent_t *out) {
    fake_ctx_t *fc = (fake_ctx_t *)ctx;
    if (fc)
        fc->readdir_calls++;
    if (!node || !out)
        return -EINVAL;

    fake_node_t *fn = (fake_node_t *)node->private_data;
    if (!fn)
        return -EIO;

    const fake_dirent_t *list = NULL;
    size_t count = 0;
    if (fn->dir_id == FAKE_DIR_ROOT) {
        list = g_fake_root_list;
        count = sizeof(g_fake_root_list) / sizeof(g_fake_root_list[0]);
    } else if (fn->dir_id == FAKE_DIR_SUB) {
        list = g_fake_sub_list;
        count = sizeof(g_fake_sub_list) / sizeof(g_fake_sub_list[0]);
    } else if (fn->dir_id == FAKE_DIR_MNT) {
        list = g_fake_mnt_list;
        count = sizeof(g_fake_mnt_list) / sizeof(g_fake_mnt_list[0]);
    } else {
        return -ENOTDIR;
    }

    if ((size_t)index >= count)
        return -ENOENT;

    const fake_dirent_t *e = &list[index];
    size_t nlen = strlen(e->name);
    if (nlen > VFS_NAME_MAX)
        return -ENAMETOOLONG;

    memset(out, 0, sizeof(*out));
    memcpy(out->name, e->name, nlen + 1);
    out->type = e->type;
    out->size = e->size;
    return VFS_OK;
}

static const vfs_ops_t g_fake_root_ops = {
    .mount = fake_mount,
    .lookup = fake_lookup,
    .open = fake_open,
    .read = fake_read,
    .close = fake_close,
    .stat = NULL,       /* exercise core fallback from the node */
    .readdir = fake_readdir,
};

static const vfs_ops_t g_fake_mnt_ops = {
    .mount = fake_mount,
    .lookup = fake_lookup,
    .open = fake_open,
    .read = fake_read,
    .close = fake_close,
    .stat = fake_stat,  /* exercise backend stat callback */
    .readdir = fake_readdir,
};

static int selftest_fail(const char *what) {
    debug_print("VFS: selftest FAIL: ");
    debug_print(what);
    debug_print("\n");
    return -EIO;
}

#define SELFTEST_CHECK(cond, what) \
    do { \
        if (!(cond)) \
            return selftest_fail(what); \
    } while (0)

int vfs_selftest(void) {
    fake_ctx_t root_ctx = { g_fake_root_nodes, 0, 0, 0, 0, 0, 0 };
    fake_ctx_t mnt_ctx = { g_fake_mnt_nodes, 0, 0, 0, 0, 0, 0 };
    root_ctx.node_count = sizeof(g_fake_root_nodes) / sizeof(g_fake_root_nodes[0]);
    mnt_ctx.node_count = sizeof(g_fake_mnt_nodes) / sizeof(g_fake_mnt_nodes[0]);

    fake_setup_nodes(g_fake_root_nodes, root_ctx.node_count);
    fake_setup_nodes(g_fake_mnt_nodes, mnt_ctx.node_count);

    char buf[VFS_PATH_MAX];
    vfs_node_t *node = NULL;
    vfs_stat_t st;
    vfs_dirent_t de;
    char rbuf[32];

    SELFTEST_CHECK(vfs_init() == VFS_OK, "vfs_init");

    /* ---- Mounting -------------------------------------------------------- */
    SELFTEST_CHECK(vfs_mount("/", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount /");
    SELFTEST_CHECK(root_ctx.mount_calls == 1, "mount hook /");
    SELFTEST_CHECK(vfs_mount_ex("/mnt", &g_fake_mnt_ops, &mnt_ctx,
                                VFS_MOUNT_READONLY) == VFS_OK,
                   "mount /mnt");
    SELFTEST_CHECK(mnt_ctx.mount_calls == 1, "mount hook /mnt");

    SELFTEST_CHECK(vfs_mount("/", &g_fake_root_ops, &root_ctx) == -EEXIST,
                   "duplicate mount");
    SELFTEST_CHECK(vfs_mount("/mnt/", &g_fake_mnt_ops, &mnt_ctx) == -EEXIST,
                   "duplicate mount normalized");
    SELFTEST_CHECK(vfs_mount(NULL, &g_fake_root_ops, &root_ctx) == -EINVAL,
                   "mount NULL path");
    SELFTEST_CHECK(vfs_mount("/x", NULL, NULL) == -EINVAL,
                   "mount NULL ops");
    SELFTEST_CHECK(vfs_mount_ex("/x", &g_fake_root_ops, &root_ctx, 0x100u)
                       == -EINVAL, "mount bad flags");
    SELFTEST_CHECK(vfs_mount_ex("/x", &g_fake_root_ops, &root_ctx, 0)
                       == -ENOTSUP, "mount writable unsupported");

    /* ---- Path normalization --------------------------------------------- */
    SELFTEST_CHECK(vfs_normalize_path("/", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/"), "normalize /");
    SELFTEST_CHECK(vfs_normalize_path("//a//b/./c", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/a/b/c"), "normalize collapse");
    SELFTEST_CHECK(vfs_normalize_path("/a/b/../../..", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/"), "normalize clamp root");
    SELFTEST_CHECK(vfs_normalize_path("/../../x", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/x"), "normalize root ..");
    SELFTEST_CHECK(vfs_normalize_path("hello.txt", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/hello.txt"), "normalize relative");
    SELFTEST_CHECK(vfs_normalize_path("/a/../b", buf, sizeof(buf)) == VFS_OK &&
                       vfs_streq(buf, "/b"), "normalize pop");
    SELFTEST_CHECK(vfs_normalize_path("", buf, sizeof(buf)) == -ENOENT,
                   "normalize empty");
    SELFTEST_CHECK(vfs_normalize_path(NULL, buf, sizeof(buf)) == -EINVAL,
                   "normalize NULL path");
    SELFTEST_CHECK(vfs_normalize_path("/a", NULL, 4) == -EINVAL,
                   "normalize NULL out");
    SELFTEST_CHECK(vfs_normalize_path("/abcdef", buf, 4) == -ENAMETOOLONG,
                   "normalize small out");
    {
        char longpath[VFS_PATH_MAX + 8];
        for (size_t i = 0; i < sizeof(longpath) - 1; i++)
            longpath[i] = '/';
        longpath[sizeof(longpath) - 1] = '\0';
        SELFTEST_CHECK(vfs_normalize_path(longpath, buf, sizeof(buf))
                           == -ENAMETOOLONG, "normalize too long");
    }

    /* ---- Lookup ---------------------------------------------------------- */
    SELFTEST_CHECK(vfs_lookup("/hello.txt", &node) == VFS_OK && node &&
                       node->type == VFS_TYPE_FILE && node->size == 11,
                   "lookup /hello.txt");
    SELFTEST_CHECK(vfs_lookup("/hello.txt/", &node) == VFS_OK && node,
                   "lookup trailing slash");
    SELFTEST_CHECK(vfs_lookup("/dir/nested.txt", &node) == VFS_OK && node &&
                       node->size == 7, "lookup nested");
    SELFTEST_CHECK(vfs_lookup("/dir/../hello.txt", &node) == VFS_OK && node &&
                       node->size == 11, "lookup dotdot");
    SELFTEST_CHECK(vfs_lookup("/../../..", &node) == VFS_OK && node &&
                       node == &g_fake_root_nodes[0].vnode &&
                       node->type == VFS_TYPE_DIR, "lookup root dotdot");
    SELFTEST_CHECK(vfs_lookup("/mnt/second.txt", &node) == VFS_OK && node &&
                       node == &g_fake_mnt_nodes[1].vnode &&
                       node->size == 13, "lookup longest mount prefix");
    SELFTEST_CHECK(vfs_lookup("/mnt", &node) == VFS_OK && node &&
                       node == &g_fake_mnt_nodes[0].vnode &&
                       node->type == VFS_TYPE_DIR, "lookup mount root");
    SELFTEST_CHECK(vfs_lookup("/mnt/../hello.txt", &node) == VFS_OK && node &&
                       node == &g_fake_root_nodes[1].vnode,
                   "lookup mount dotdot");
    SELFTEST_CHECK(vfs_lookup("/mnt2", &node) == -ENOENT && node == NULL,
                   "lookup mount boundary");
    SELFTEST_CHECK(vfs_lookup("/missing", &node) == -ENOENT && node == NULL,
                   "lookup ENOENT");
    SELFTEST_CHECK(vfs_lookup("/hello.txt", NULL) == -EINVAL,
                   "lookup NULL out");

    /* ---- Stat ------------------------------------------------------------ */
    SELFTEST_CHECK(vfs_stat("/hello.txt", &st) == VFS_OK &&
                       st.type == VFS_TYPE_FILE && st.mode == 0644u &&
                       st.size == 11, "stat fallback");
    SELFTEST_CHECK(vfs_stat("/mnt/second.txt", &st) == VFS_OK &&
                       st.type == VFS_TYPE_FILE && st.mode == 0644u &&
                       st.size == 13, "stat callback");
    SELFTEST_CHECK(vfs_stat("/dir", &st) == VFS_OK &&
                       st.type == VFS_TYPE_DIR, "stat dir");
    SELFTEST_CHECK(vfs_stat("/nope", &st) == -ENOENT, "stat ENOENT");
    SELFTEST_CHECK(vfs_stat("/hello.txt", NULL) == -EINVAL,
                   "stat NULL out");

    /* ---- Readdir --------------------------------------------------------- */
    {
        uint32_t idx = 0;
        SELFTEST_CHECK(vfs_readdir("/", &de, &idx) == VFS_OK && idx == 1 &&
                           vfs_streq(de.name, "hello.txt") &&
                           de.type == VFS_TYPE_FILE && de.size == 11,
                       "readdir root[0]");
        SELFTEST_CHECK(vfs_readdir("/", &de, &idx) == VFS_OK && idx == 2 &&
                           vfs_streq(de.name, "empty.txt") &&
                           de.type == VFS_TYPE_FILE && de.size == 0,
                       "readdir root[1]");
        SELFTEST_CHECK(vfs_readdir("/", &de, &idx) == VFS_OK && idx == 3 &&
                           vfs_streq(de.name, "dir") &&
                           de.type == VFS_TYPE_DIR,
                       "readdir root[2]");
        SELFTEST_CHECK(vfs_readdir("/", &de, &idx) == -ENOENT && idx == 3,
                       "readdir end");
        idx = 0;
        SELFTEST_CHECK(vfs_readdir("/dir", &de, &idx) == VFS_OK && idx == 1 &&
                           vfs_streq(de.name, "nested.txt") &&
                           de.size == 7, "readdir sub");
        SELFTEST_CHECK(vfs_readdir("/dir", &de, &idx) == -ENOENT,
                       "readdir sub end");
        idx = 0;
        SELFTEST_CHECK(vfs_readdir("/mnt", &de, &idx) == VFS_OK && idx == 1 &&
                           vfs_streq(de.name, "second.txt") &&
                           de.size == 13, "readdir mount");
        SELFTEST_CHECK(vfs_readdir("/mnt", &de, &idx) == -ENOENT,
                       "readdir mount end");
        SELFTEST_CHECK(vfs_readdir("/hello.txt", &de, &idx) == -ENOTDIR,
                       "readdir file ENOTDIR");
        SELFTEST_CHECK(vfs_readdir("/nope", &de, &idx) == -ENOENT,
                       "readdir ENOENT");
        SELFTEST_CHECK(vfs_readdir("/", NULL, &idx) == -EINVAL,
                       "readdir NULL out");
        SELFTEST_CHECK(vfs_readdir("/", &de, NULL) == -EINVAL,
                       "readdir NULL index");
    }

    /* ---- Open / read / close -------------------------------------------- */
    {
        int fd = vfs_open("/hello.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd == 0, "open /hello.txt");
        SELFTEST_CHECK(vfs_read(fd, rbuf, 5) == 5 &&
                           memcmp(rbuf, "Hello", 5) == 0, "read first chunk");
        SELFTEST_CHECK(vfs_read(fd, rbuf, sizeof(rbuf)) == 6 &&
                           memcmp(rbuf, " VFS!\n", 6) == 0, "read second chunk");
        SELFTEST_CHECK(vfs_read(fd, rbuf, sizeof(rbuf)) == 0, "read EOF");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK, "close fd");
        SELFTEST_CHECK(vfs_close(fd) == -EBADF, "double close");
        SELFTEST_CHECK(vfs_read(fd, rbuf, 1) == -EBADF, "read closed fd");
    }
    {
        int fd = vfs_open("/dir/../empty.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd >= 0, "open empty.txt");
        SELFTEST_CHECK(vfs_read(fd, rbuf, sizeof(rbuf)) == 0, "empty EOF");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK, "close empty");
    }
    {
        int fd = vfs_open("/../../hello.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd >= 0, "open root dotdot");
        SELFTEST_CHECK(vfs_read(fd, NULL, 0) == 0, "zero-length read");
        SELFTEST_CHECK(vfs_read(fd, rbuf, sizeof(rbuf)) == 11 &&
                           memcmp(rbuf, "Hello VFS!\n", 11) == 0,
                       "read full after zero read");
        SELFTEST_CHECK(vfs_read(fd, rbuf, (size_t)INT64_MAX + 1) == -EOVERFLOW,
                       "read huge len overflow");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK, "close full");
    }
    {
        int fd = vfs_open("/mnt/second.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd >= 0, "open mnt file");
        SELFTEST_CHECK(vfs_read(fd, rbuf, sizeof(rbuf)) == 13 &&
                           memcmp(rbuf, "second mount\n", 13) == 0,
                       "read mnt file");
        SELFTEST_CHECK(mnt_ctx.open_calls == 1 && mnt_ctx.close_calls == 0,
                       "mnt open hook");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK && mnt_ctx.close_calls == 1,
                       "mnt close hook");
    }

    /* ---- Error paths ----------------------------------------------------- */
    SELFTEST_CHECK(vfs_open("/missing", VFS_O_RDONLY) == -ENOENT,
                   "open ENOENT");
    SELFTEST_CHECK(vfs_open("/dir", VFS_O_RDONLY) == -EISDIR,
                   "open dir EISDIR");
    SELFTEST_CHECK(vfs_open("/hello.txt", VFS_O_WRONLY) == -EROFS,
                   "open WRONLY EROFS");
    SELFTEST_CHECK(vfs_open("/hello.txt", VFS_O_RDWR) == -EROFS,
                   "open RDWR EROFS");
    SELFTEST_CHECK(vfs_open("/hello.txt", 0x8000u) == -EINVAL,
                   "open bad flags");
    SELFTEST_CHECK(vfs_open(NULL, VFS_O_RDONLY) == -EINVAL,
                   "open NULL path");
    SELFTEST_CHECK(vfs_read(-1, rbuf, 1) == -EBADF, "read fd -1");
    SELFTEST_CHECK(vfs_read(VFS_MAX_FDS, rbuf, 1) == -EBADF, "read fd high");
    SELFTEST_CHECK(vfs_read(VFS_MAX_FDS - 1, rbuf, 1) == -EBADF,
                   "read unused fd");
    SELFTEST_CHECK(vfs_close(-1) == -EBADF, "close fd -1");
    SELFTEST_CHECK(vfs_close(VFS_MAX_FDS) == -EBADF, "close fd high");
    SELFTEST_CHECK(vfs_close(VFS_MAX_FDS - 1) == -EBADF, "close unused fd");
    {
        int fd = vfs_open("/hello.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd >= 0, "open for bad read");
        SELFTEST_CHECK(vfs_read(fd, NULL, 4) == -EINVAL, "read NULL buf");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK, "close bad read");
    }

    /* ---- fd table bound (EMFILE) ---------------------------------------- */
    root_ctx.open_calls = 0;
    root_ctx.close_calls = 0;
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        int fd = vfs_open("/hello.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd == i, "open until table full");
    }
    SELFTEST_CHECK(root_ctx.open_calls == VFS_MAX_FDS, "open hook count");
    SELFTEST_CHECK(vfs_open("/hello.txt", VFS_O_RDONLY) == -EMFILE,
                   "open EMFILE");
    SELFTEST_CHECK(root_ctx.open_calls == VFS_MAX_FDS,
                   "failed open no hook");
    for (int i = 0; i < VFS_MAX_FDS; i++)
        SELFTEST_CHECK(vfs_close(i) == VFS_OK, "close table slot");
    SELFTEST_CHECK(root_ctx.close_calls == VFS_MAX_FDS, "close hook count");
    {
        int fd = vfs_open("/hello.txt", VFS_O_RDONLY);
        SELFTEST_CHECK(fd == 0, "reuse fd slot after close");
        SELFTEST_CHECK(vfs_close(fd) == VFS_OK, "close reused fd");
    }

    /* ---- Mount table bound (ENOSPC) ------------------------------------- */
    SELFTEST_CHECK(vfs_mount("/m1", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m1");
    SELFTEST_CHECK(vfs_mount("/m2", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m2");
    SELFTEST_CHECK(vfs_mount("/m3", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m3");
    SELFTEST_CHECK(vfs_mount("/m4", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m4");
    SELFTEST_CHECK(vfs_mount("/m5", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m5");
    SELFTEST_CHECK(vfs_mount("/m6", &g_fake_root_ops, &root_ctx) == VFS_OK,
                   "mount m6");
    SELFTEST_CHECK(vfs_mount("/m7", &g_fake_root_ops, &root_ctx) == -ENOSPC,
                   "mount table ENOSPC");

    /* Leave VFS in a clean, unmounted state. */
    SELFTEST_CHECK(vfs_init() == VFS_OK, "final vfs_init");
    SELFTEST_CHECK(vfs_lookup("/hello.txt", &node) == -ENOENT,
                   "lookup after reset");

    debug_print("VFS: selftest PASS\n");
    return VFS_OK;
}
