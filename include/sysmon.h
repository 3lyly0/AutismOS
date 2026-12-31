#ifndef SYSMON_H
#define SYSMON_H

#include "types.h"
#include "gfx.h"
#include "wm.h"
#include "app.h"

/*
 * System/Debug Viewer.
 *
 * Read-only diagnostics window with Display, Frame, Memory, Input, Windows and
 * VFS sections.  Refreshes at ~4 Hz while visible using bounded static storage
 * and invalidates only changed label regions.
 */

const app_t* sysmon_app(void);
int sysmon_init(void);
wm_window_t* sysmon_launch(void);

/* Boot-time formatter/refresh sanity check; logs "SYSMON: selftest PASS". */
int sysmon_selftest(void);

#endif /* SYSMON_H */
