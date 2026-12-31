#ifndef GFX_STATS_H
#define GFX_STATS_H

#include "gfx_display.h"
#include "gfx_compositor.h"
#include "gfx_alloc.h"
#include "input_manager.h"
#include "wm.h"
#include "vfs.h"

/*
 * Aggregate read-only diagnostics snapshot.  Each field is filled through its
 * owning module's public getter; callers never touch private module state.
 */
typedef struct gfx_stats_snapshot {
    gfx_display_stats_t display;
    gfx_frame_stats_t frame;
    gfx_alloc_stats_t alloc;
    gfx_input_stats_t input;
    wm_stats_t wm;
    uint32 mount_count;
    vfs_mount_info_t mounts[VFS_MAX_MOUNTS];
} gfx_stats_t;

void gfx_stats_snapshot(gfx_stats_t* out);

#endif /* GFX_STATS_H */
