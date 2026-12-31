#ifndef FILE_MANAGER_H
#define FILE_MANAGER_H

#include "types.h"
#include "gfx.h"
#include "wm.h"
#include "app.h"

/*
 * Phase 5.9 read-only File Manager backed by the real VFS.
 *
 * Browses "/" (ramdisk) and "/mnt/fat" when mounted, enumerates at most 256
 * directory entries with visible truncation status, and previews at most
 * 4 KiB of a file in text or hex mode.  All VFS access happens in main-loop
 * context and every successful vfs_open() is paired with vfs_close().
 */

const app_t* file_manager_app(void);
int file_manager_init(void);
wm_window_t* file_manager_launch(void);

/* Offscreen path join/parent logic selftest; logs "[fm] selftest PASS". */
int file_manager_selftest(void);

#endif /* FILE_MANAGER_H */
