#ifndef AUTISMOS_ERRNO_H
#define AUTISMOS_ERRNO_H

/*
 * AutismOS kernel error codes.
 *
 * Kernel APIs (VFS, block layer, drivers) return VFS_OK (0) on success or
 * the negative of one of these codes on failure, e.g. -ENOENT, -EISDIR.
 */

#ifndef VFS_OK
#define VFS_OK 0
#endif

#define EPERM        1
#define ENOENT       2
#define EIO          5
#define EBADF        9
#define ENOMEM      12
#define EACCES      13
#define EEXIST      17
#define ENOTDIR     20
#define EISDIR      21
#define EINVAL      22
#define EMFILE      24
#define ENOSPC      28
#define EROFS       30
#define ERANGE      34
#define ENAMETOOLONG 36
#define EOVERFLOW   75
#define ENOTSUP     95

#endif /* AUTISMOS_ERRNO_H */
