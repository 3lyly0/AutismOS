#ifndef VFS_H
#define VFS_H

/*
 * AutismOS Virtual File System (VFS) — backend-independent contract.
 *
 * Single-address-space, synchronous, read-only milestone.  All public APIs
 * return VFS_OK (0) on success or a negative errno code on failure.
 *
 * Paths are absolute (relative paths are treated as rooted at "/"); the core
 * normalizes them (collapsing "//", ".", ".." with ".." clamped at root) and
 * selects the longest matching mount prefix.  Backend callbacks receive the
 * path relative to their mountpoint, without a leading slash ("" = root of
 * the mount).
 *
 * Node pointers returned by vfs_lookup()/callbacks are owned by the backend;
 * callers must not free them.
 */

#include <stdint.h>
#include <stddef.h>
#include "types.h"
#include "errno.h"

#define VFS_PATH_MAX    256     /* including NUL */
#define VFS_NAME_MAX    255
#define VFS_MAX_FDS     32
#define VFS_MAX_MOUNTS  8

/* Open flags (read-only milestone: writable opens fail with -EROFS/-ENOTSUP). */
#define VFS_O_RDONLY    0x0000u
#define VFS_O_WRONLY    0x0001u
#define VFS_O_RDWR      0x0002u
#define VFS_O_ACCMODE   0x0003u
#define VFS_O_VALID_MASK (VFS_O_ACCMODE)

/* Mount flags */
#define VFS_MOUNT_READONLY 0x0001u
#define VFS_MOUNT_VALID_MASK (VFS_MOUNT_READONLY)

typedef enum {
    VFS_TYPE_NONE = 0,
    VFS_TYPE_FILE = 1,
    VFS_TYPE_DIR = 2,
    VFS_TYPE_CHARDEV = 3
} vfs_node_type_t;

typedef struct vfs_mount vfs_mount_t;

typedef struct vfs_node {
    vfs_node_type_t type;
    uint32_t mode;
    uint64_t size;
    void *private_data;     /* backend-owned */
} vfs_node_t;

typedef struct vfs_stat {
    vfs_node_type_t type;
    uint32_t mode;
    uint64_t size;
} vfs_stat_t;

typedef struct vfs_dirent {
    char name[VFS_NAME_MAX + 1];
    vfs_node_type_t type;
    uint64_t size;
} vfs_dirent_t;

/*
 * Backend operations.  Every callback returns VFS_OK or a negative errno.
 * read() returns bytes read (>= 0) or a negative errno.
 *
 * lookup(ctx, relpath, out): resolve relpath within the mount and return a
 *   backend-owned node.  Required.
 * open/close: optional per-open hooks; open is called only after fd capacity
 *   and type/flag checks pass, close is called once per successful open.
 * read: required for readable nodes; offset is 64-bit.
 * stat: optional; the core fills vfs_stat_t from the node when NULL.
 * readdir: required for directories; index is 0-based, returns -ENOENT past
 *   the last entry.  out->name must be NUL-terminated within VFS_NAME_MAX.
 * mount: optional hook invoked when the mount is registered.
 */
typedef struct vfs_ops {
    int (*mount)(void *ctx);
    int (*lookup)(void *ctx, const char *relpath, vfs_node_t **out);
    int (*open)(void *ctx, vfs_node_t *node, uint32_t flags);
    int64_t (*read)(void *ctx, vfs_node_t *node, uint64_t offset,
                    void *buf, size_t len);
    int (*close)(void *ctx, vfs_node_t *node);
    int (*stat)(void *ctx, vfs_node_t *node, vfs_stat_t *out);
    int (*readdir)(void *ctx, vfs_node_t *node, uint32_t index,
                   vfs_dirent_t *out);
} vfs_ops_t;

/* Reset the VFS state (unmounts everything, clears the fd table). */
int vfs_init(void);

/* Mount a backend at mountpoint (read-only by default). */
int vfs_mount(const char *mountpoint, const vfs_ops_t *ops, void *ctx);
int vfs_mount_ex(const char *mountpoint, const vfs_ops_t *ops, void *ctx,
                 uint32_t flags);

/* Read-only mount table snapshot for diagnostics; returns entries written. */
typedef struct vfs_mount_info {
    char mountpoint[VFS_PATH_MAX];
    const vfs_ops_t *ops;
    void *ctx;
    uint32_t flags;
} vfs_mount_info_t;

uint32_t vfs_enumerate_mounts(vfs_mount_info_t *out, uint32_t max);

/*
 * Normalize a path into out.
 * Returns VFS_OK, -EINVAL (bad args), -ENOENT (empty path), or
 * -ENAMETOOLONG (path/component/out buffer too small).
 */
int vfs_normalize_path(const char *path, char *out, size_t out_size);

/* Resolve a path to a backend-owned node. *out is NULL on failure. */
int vfs_lookup(const char *path, vfs_node_t **out);

/* Open a file/char device; returns fd >= 0 or a negative errno. */
int vfs_open(const char *path, uint32_t flags);

/* Read from fd; returns bytes read (0 at EOF) or a negative errno. */
int64_t vfs_read(int fd, void *buf, size_t len);

/* Close fd; returns VFS_OK or -EBADF. */
int vfs_close(int fd);

/* Stat a path; fills *out. */
int vfs_stat(const char *path, vfs_stat_t *out);

/*
 * Read one directory entry at *index (0-based), advance *index on success.
 * Returns VFS_OK, -ENOENT at end of directory, -ENOTDIR if path is not a
 * directory, or another negative errno.
 */
int vfs_readdir(const char *path, vfs_dirent_t *out, uint32_t *index);

/* In-kernel self-test with a fake read-only backend.  Returns VFS_OK on pass. */
int vfs_selftest(void);

/*
 * Boot-time VFS demo: lists the mounted root, verifies /hello.txt,
 * /etc/version and /big.bin through the public VFS API, and logs results to
 * serial.  Returns VFS_OK on pass; never panics boot on failure.
 */
int vfs_boot_demo(void);

/* Cached VFS demo status lines for retained widget-based overlays. */
uint32_t vfs_demo_get_line_count(void);
const char *vfs_demo_get_line(uint32_t index);
uint8_t vfs_demo_get_status(void);

/* Draw the cached VFS demo status panel using gfx primitives. */
void vfs_demo_draw_overlay(void);

#endif /* VFS_H */
