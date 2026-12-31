#include "file_manager.h"
#include "vfs.h"
#include "errno.h"
#include "string.h"
#include "video.h"
#include "gfx_theme.h"
#include "gfx_display.h"

/*
 * Phase 5.9 read-only File Manager.
 *
 * Static storage only: no heap allocation per directory entry or preview.
 * Directory listings are bounded to FM_MAX_ENTRIES entries and previews to
 * FM_PREVIEW_MAX bytes.  A scratch entry array lets failed navigation leave
 * the currently displayed listing/path untouched.
 */

#define FM_MAX_ENTRIES 256u
#define FM_PREVIEW_MAX 4096u
#define FM_TEXT_MAX (FM_PREVIEW_MAX * 4u + 1u)
#define FM_MAX_ROOTS 2u
#define FM_STATUS_MAX 112u
#define FM_INFO_PATH_MAX (VFS_PATH_MAX + 16u)
#define FM_INFO_META_MAX 96u
#define FM_INFO_STATE_MAX 80u
#define FM_MODE_TEXT_MAX 16u

#define FM_WINDOW_X 64u
#define FM_WINDOW_Y 40u
#define FM_WINDOW_W 1024u
#define FM_WINDOW_H 640u

#define FM_ID_ROOT          200u
#define FM_ID_SIDEBAR_LABEL 201u
#define FM_ID_SIDEBAR_NOTE  202u
#define FM_ID_PATH          203u
#define FM_ID_UP            204u
#define FM_ID_REFRESH       205u
#define FM_ID_HOME          206u
#define FM_ID_MODE          207u
#define FM_ID_LIST          208u
#define FM_ID_INFO_PATH     209u
#define FM_ID_INFO_META     210u
#define FM_ID_INFO_STATE    211u
#define FM_ID_STATUS        212u
#define FM_ID_TEXT_PREVIEW  213u
#define FM_ID_HEX_PREVIEW   214u
#define FM_ID_ROOT_BASE     220u

#define FM_MODE_TEXT 0u
#define FM_MODE_HEX  1u

typedef struct fm_entry {
    char name[VFS_NAME_MAX + 1u];
    char detail[16];
    uint64 size;
    uint8 type;
    uint8 reserved[7];
} fm_entry_t;

typedef struct fm_state {
    uint8 active;
    uint8 root_count;
    uint8 fat_available;
    uint8 preview_active;
    uint8 preview_mode;
    uint8 preview_truncated;
    uint8 listing_truncated;
    uint8 status_role;
    uint8 reserved[4];
    uint32 window_id;
    uint32 width;
    uint32 height;
    char path[VFS_PATH_MAX];
    char roots[FM_MAX_ROOTS][VFS_PATH_MAX];
    char preview_path[VFS_PATH_MAX];
    char status[FM_STATUS_MAX];
    char info_path[FM_INFO_PATH_MAX];
    char info_meta[FM_INFO_META_MAX];
    char info_state[FM_INFO_STATE_MAX];
    char mode_text[FM_MODE_TEXT_MAX];
    uint32 preview_bytes;
    uint64 preview_full_size;
    uint32 entry_count;
    uint8 preview_data[FM_PREVIEW_MAX];
    char preview_text[FM_TEXT_MAX];

    fm_entry_t entries[FM_MAX_ENTRIES];
    gfx_list_item_t items[FM_MAX_ENTRIES];

    gfx_rect_t list_rect;
    gfx_rect_t preview_rect;

    gfx_layout_t layout;
    gfx_panel_t root_panel;
    gfx_label_t sidebar_label;
    gfx_label_t sidebar_note;
    gfx_button_t root_buttons[FM_MAX_ROOTS];
    gfx_label_t path_label;
    gfx_button_t up_button;
    gfx_button_t refresh_button;
    gfx_button_t home_button;
    gfx_button_t mode_button;
    gfx_list_view_t list;
    gfx_label_t info_path_label;
    gfx_label_t info_meta_label;
    gfx_label_t info_state_label;
    gfx_text_preview_t text_preview;
    gfx_hex_preview_t hex_preview;
    gfx_label_t status_label;
    gfx_widget_tree_t tree;
} fm_state_t;

static fm_state_t g_fm;
static fm_entry_t g_fm_scratch[FM_MAX_ENTRIES];
static uint8 g_fm_fat_absent_logged;
static uint8 g_fm_initialized;

static void fm_layout(fm_state_t* fm, uint32 w, uint32 h);

/* ------------------------------------------------------------------ */
/* Small bounded string/number/log helpers                            */
/* ------------------------------------------------------------------ */

static void fm_copy_str(char* dst, uint32 cap, const char* src) {
    if (!dst || cap == 0) {
        return;
    }
    uint32 i = 0;
    if (src) {
        while (i + 1u < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void fm_append_str(char* dst, uint32 cap, uint32* pos,
                          const char* src) {
    if (!dst || !pos || cap == 0 || !src) {
        return;
    }
    while (*pos + 1u < cap && *src) {
        dst[(*pos)++] = *src++;
    }
    dst[*pos] = '\0';
}

static void fm_append_char(char* dst, uint32 cap, uint32* pos, char c) {
    if (!dst || !pos || cap == 0) {
        return;
    }
    if (*pos + 1u < cap) {
        dst[(*pos)++] = c;
    }
    dst[*pos] = '\0';
}

static void fm_append_u64(char* dst, uint32 cap, uint32* pos, uint64 value) {
    char rev[24];
    uint32 n = 0;
    if (value == 0) {
        fm_append_char(dst, cap, pos, '0');
        return;
    }
    while (value != 0 && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (uint32)(value % 10u));
        value /= 10u;
    }
    while (n > 0) {
        fm_append_char(dst, cap, pos, rev[--n]);
    }
}

static void fm_print_u64(uint64 value) {
    char buf[24];
    char rev[24];
    uint32 n = 0;
    uint32 pos = 0;
    if (value == 0) {
        buf[pos++] = '0';
    } else {
        while (value != 0 && n < sizeof(rev)) {
            rev[n++] = (char)('0' + (uint32)(value % 10u));
            value /= 10u;
        }
        while (n > 0 && pos + 1u < sizeof(buf)) {
            buf[pos++] = rev[--n];
        }
    }
    buf[pos] = '\0';
    debug_print(buf);
}

static const char* fm_err_name(int rc) {
    int code = rc < 0 ? -rc : rc;
    switch (code) {
        case EPERM: return "-EPERM";
        case ENOENT: return "-ENOENT";
        case EIO: return "-EIO";
        case EBADF: return "-EBADF";
        case ENOMEM: return "-ENOMEM";
        case EACCES: return "-EACCES";
        case EEXIST: return "-EEXIST";
        case ENOTDIR: return "-ENOTDIR";
        case EISDIR: return "-EISDIR";
        case EINVAL: return "-EINVAL";
        case EMFILE: return "-EMFILE";
        case ENOSPC: return "-ENOSPC";
        case EROFS: return "-EROFS";
        case ERANGE: return "-ERANGE";
        case ENAMETOOLONG: return "-ENAMETOOLONG";
        case EOVERFLOW: return "-EOVERFLOW";
        case ENOTSUP: return "-ENOTSUP";
        default: return "error";
    }
}

static void fm_log_root(const char* path, uint32 count) {
    debug_print("[fm] root ");
    debug_print(path ? path : "/");
    debug_print(" entries=");
    fm_print_u64(count);
    debug_print("\n");
}

static void fm_log_navigate(const char* path, uint32 count) {
    debug_print("[fm] navigate ");
    debug_print(path ? path : "/");
    debug_print(" entries=");
    fm_print_u64(count);
    debug_print("\n");
}

static void fm_log_preview(const fm_state_t* fm) {
    if (!fm) {
        return;
    }
    debug_print("[fm] preview ");
    debug_print(fm->preview_path);
    debug_print(" bytes=");
    fm_print_u64(fm->preview_bytes);
    debug_print(" mode=");
    debug_print(fm->preview_mode == FM_MODE_HEX ? "hex" : "text");
    debug_print(" truncated=");
    debug_print(fm->preview_truncated ? "1" : "0");
    debug_print("\n");
}

static void fm_log_error(const char* op, const char* path, int rc) {
    debug_print("[fm] error ");
    if (op && op[0]) {
        debug_print(op);
        debug_print(" ");
    }
    debug_print(path ? path : "(null)");
    debug_print(" ");
    debug_print(fm_err_name(rc));
    debug_print("\n");
}

static void fm_set_status(fm_state_t* fm, const char* text, uint32 role) {
    if (!fm) {
        return;
    }
    fm_copy_str(fm->status, sizeof(fm->status), text ? text : "");
    fm->status_role = (uint8)role;
}

/* ------------------------------------------------------------------ */
/* Path join/parent helpers (bounded, normalized through VFS)         */
/* ------------------------------------------------------------------ */

static int fm_path_join(const char* dir, const char* name, char* out,
                        uint32 cap) {
    if (!dir || !name || !out || cap == 0) {
        return -EINVAL;
    }
    char raw[VFS_PATH_MAX * 2u + 4u];
    uint32 pos = 0;
    uint32 dlen = (uint32)strlen(dir);
    if (dlen + 2u >= sizeof(raw)) {
        return -ENAMETOOLONG;
    }
    memcpy(raw, dir, dlen);
    pos = dlen;
    if (pos == 0 || raw[pos - 1u] != '/') {
        raw[pos++] = '/';
    }
    uint32 nlen = (uint32)strlen(name);
    if (pos + nlen + 1u >= sizeof(raw)) {
        return -ENAMETOOLONG;
    }
    memcpy(raw + pos, name, nlen);
    pos += nlen;
    raw[pos] = '\0';
    return vfs_normalize_path(raw, out, (size_t)cap);
}

static int fm_path_parent(const char* path, char* out, uint32 cap) {
    if (!path || !out || cap < 2u) {
        return -EINVAL;
    }
    char norm[VFS_PATH_MAX];
    int rc = vfs_normalize_path(path, norm, sizeof(norm));
    if (rc != VFS_OK) {
        return rc;
    }
    if (strcmp(norm, "/") == 0 || strcmp(norm, "/mnt/fat") == 0) {
        fm_copy_str(out, cap, "/");
        return VFS_OK;
    }
    sint32 slash = -1;
    for (sint32 i = (sint32)strlen(norm) - 1; i >= 0; i--) {
        if (norm[i] == '/') {
            slash = i;
            break;
        }
    }
    if (slash <= 0) {
        fm_copy_str(out, cap, "/");
        return VFS_OK;
    }
    if ((uint32)slash + 1u > cap) {
        return -ENAMETOOLONG;
    }
    memcpy(out, norm, (uint32)slash);
    out[slash] = '\0';
    return VFS_OK;
}

static int fm_stat_dir(const char* path, vfs_stat_t* out) {
    int rc = vfs_stat(path, out);
    if (rc != VFS_OK) {
        return rc;
    }
    if (out->type != VFS_TYPE_DIR) {
        return -ENOTDIR;
    }
    return VFS_OK;
}

/* ------------------------------------------------------------------ */
/* Directory model                                                    */
/* ------------------------------------------------------------------ */

static void fm_format_detail(fm_entry_t* e) {
    if (!e) {
        return;
    }
    if (e->type == VFS_TYPE_DIR) {
        fm_copy_str(e->detail, sizeof(e->detail), "DIR");
        return;
    }
    uint32 pos = 0;
    e->detail[0] = '\0';
    fm_append_u64(e->detail, sizeof(e->detail), &pos, e->size);
}

static int fm_name_compare(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int fm_entry_before(const fm_entry_t* a, const fm_entry_t* b) {
    int adir = (a->type == VFS_TYPE_DIR) ? 1 : 0;
    int bdir = (b->type == VFS_TYPE_DIR) ? 1 : 0;
    if (adir != bdir) {
        return adir > bdir;
    }
    return fm_name_compare(a->name, b->name) < 0;
}

static void fm_sort_entries(fm_entry_t* arr, uint32 count) {
    for (uint32 i = 1u; i < count; i++) {
        fm_entry_t key = arr[i];
        uint32 j = i;
        while (j > 0u && fm_entry_before(&key, &arr[j - 1u])) {
            arr[j] = arr[j - 1u];
            j--;
        }
        arr[j] = key;
    }
}

static void fm_discover_roots(fm_state_t* fm) {
    if (!fm) {
        return;
    }
    fm->root_count = 0;
    fm->fat_available = 0;
    vfs_stat_t st;
    int rc = fm_stat_dir("/", &st);
    if (rc == VFS_OK) {
        fm_copy_str(fm->roots[fm->root_count], VFS_PATH_MAX, "/");
        fm->root_count++;
    } else {
        fm_log_error("root", "/", rc);
    }
    rc = fm_stat_dir("/mnt/fat", &st);
    if (rc == VFS_OK && fm->root_count < FM_MAX_ROOTS) {
        fm_copy_str(fm->roots[fm->root_count], VFS_PATH_MAX, "/mnt/fat");
        fm->root_count++;
        fm->fat_available = 1;
    } else {
        if (!g_fm_fat_absent_logged) {
            debug_print("[fm] root /mnt/fat unavailable ");
            debug_print(fm_err_name(rc == VFS_OK ? -ENOTDIR : rc));
            debug_print("\n");
            g_fm_fat_absent_logged = 1;
        }
    }
}

static void fm_reset_preview(fm_state_t* fm) {
    if (!fm) {
        return;
    }
    fm->preview_active = 0;
    fm->preview_bytes = 0;
    fm->preview_truncated = 0;
    fm->preview_full_size = 0;
    fm->preview_path[0] = '\0';
    fm->preview_text[0] = '\0';
    gfx_text_preview_set_text(&fm->text_preview, fm->preview_text);
    gfx_hex_preview_set_data(&fm->hex_preview, fm->preview_data, 0, 0);
}

static void fm_mark_dirty(void) {
    if (!g_fm.window_id) {
        return;
    }
    wm_window_t* w = wm_window_by_id(g_fm.window_id);
    if (w) {
        wm_invalidate_client(w);
    }
}

static int fm_navigate_internal(fm_state_t* fm, const char* path,
                                int log_as_root) {
    if (!fm || !path) {
        return -EINVAL;
    }
    char norm[VFS_PATH_MAX];
    int rc = vfs_normalize_path(path, norm, sizeof(norm));
    if (rc != VFS_OK) {
        fm_log_error("navigate", path, rc);
        fm_set_status(fm, "Invalid path", GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return rc;
    }
    vfs_stat_t st;
    rc = fm_stat_dir(norm, &st);
    if (rc != VFS_OK) {
        fm_log_error("navigate", norm, rc);
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_str(msg, sizeof(msg), &pos, "Cannot open ");
        fm_append_str(msg, sizeof(msg), &pos, norm);
        fm_append_str(msg, sizeof(msg), &pos, " (");
        fm_append_str(msg, sizeof(msg), &pos, fm_err_name(rc));
        fm_append_str(msg, sizeof(msg), &pos, ")");
        fm_set_status(fm, msg, GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return rc;
    }

    uint32 index = 0;
    uint32 count = 0;
    uint8 truncated = 0;
    int read_error = 0;
    while (count < FM_MAX_ENTRIES) {
        vfs_dirent_t de;
        rc = vfs_readdir(norm, &de, &index);
        if (rc == -ENOENT) {
            rc = VFS_OK;
            break;
        }
        if (rc != VFS_OK) {
            read_error = rc < 0 ? rc : -EIO;
            break;
        }
        fm_entry_t* e = &g_fm_scratch[count];
        memset(e, 0, sizeof(*e));
        fm_copy_str(e->name, sizeof(e->name), de.name);
        e->type = (uint8)de.type;
        e->size = de.size;
        fm_format_detail(e);
        count++;
    }
    if (read_error == 0 && count == FM_MAX_ENTRIES) {
        vfs_dirent_t extra;
        int extra_rc = vfs_readdir(norm, &extra, &index);
        if (extra_rc == VFS_OK) {
            truncated = 1;
        } else if (extra_rc != -ENOENT) {
            read_error = extra_rc < 0 ? extra_rc : -EIO;
        }
    }
    if (read_error != 0) {
        fm_log_error("readdir", norm, read_error);
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_str(msg, sizeof(msg), &pos, "Read error: ");
        fm_append_str(msg, sizeof(msg), &pos, fm_err_name(read_error));
        fm_set_status(fm, msg, GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return read_error;
    }

    fm_sort_entries(g_fm_scratch, count);
    if (count > 0) {
        memcpy(fm->entries, g_fm_scratch, count * sizeof(fm_entry_t));
    }
    fm->entry_count = count;
    fm->listing_truncated = truncated;
    fm_copy_str(fm->path, sizeof(fm->path), norm);
    fm_reset_preview(fm);
    for (uint32 i = 0; i < count; i++) {
        fm->items[i].text = fm->entries[i].name;
        fm->items[i].detail = fm->entries[i].detail;
        fm->items[i].id = i;
    }
    gfx_list_view_set_items(&fm->list, fm->items, count);
    fm->list.selected = count ? 0u : GFX_LIST_NONE;
    fm->list.first_row = 0;
    fm->list.hover_row = GFX_LIST_NONE;
    fm->list.base.scroll_x = 0;
    fm->list.base.scroll_y = 0;

    if (log_as_root) {
        fm_log_root(norm, count);
    } else {
        fm_log_navigate(norm, count);
    }
    if (truncated) {
        debug_print("[fm] listing truncated path=");
        debug_print(norm);
        debug_print(" limit=256\n");
        fm_set_status(fm, "Listing truncated at 256 entries",
                      GFX_TEXT_ROLE_WARNING);
    } else if (count == 0) {
        fm_set_status(fm, "Empty directory", GFX_TEXT_ROLE_MUTED);
    } else {
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_u64(msg, sizeof(msg), &pos, count);
        fm_append_str(msg, sizeof(msg), &pos,
                      count == 1u ? " entry" : " entries");
        fm_set_status(fm, msg, GFX_TEXT_ROLE_MUTED);
    }
    fm_mark_dirty();
    return VFS_OK;
}

/* ------------------------------------------------------------------ */
/* Preview                                                            */
/* ------------------------------------------------------------------ */

static int fm_data_is_binary(const uint8* data, uint32 size) {
    for (uint32 i = 0; i < size; i++) {
        uint8 b = data ? data[i] : 0;
        if (b == 0u) {
            return 1;
        }
        if (b < 0x20u && b != '\t' && b != '\n' && b != '\r') {
            return 1;
        }
        if (b >= 0x7Fu) {
            return 1;
        }
    }
    return 0;
}

static char fm_hex_digit(uint32 value) {
    value &= 0xFu;
    return (char)(value < 10u ? ('0' + value) : ('A' + (value - 10u)));
}

static void fm_build_text_preview(fm_state_t* fm) {
    uint32 pos = 0;
    fm->preview_text[0] = '\0';
    for (uint32 i = 0; i < fm->preview_bytes; i++) {
        uint8 b = fm->preview_data[i];
        if (pos + 6u >= FM_TEXT_MAX) {
            break;
        }
        if (b == '\n') {
            fm_append_char(fm->preview_text, FM_TEXT_MAX, &pos, '\n');
        } else if (b == '\t') {
            fm_append_str(fm->preview_text, FM_TEXT_MAX, &pos, "    ");
        } else if (b >= 0x20u && b <= 0x7Eu) {
            fm_append_char(fm->preview_text, FM_TEXT_MAX, &pos, (char)b);
        } else {
            fm_append_str(fm->preview_text, FM_TEXT_MAX, &pos, "\\x");
            fm_append_char(fm->preview_text, FM_TEXT_MAX, &pos,
                           fm_hex_digit(b >> 4));
            fm_append_char(fm->preview_text, FM_TEXT_MAX, &pos,
                           fm_hex_digit(b));
        }
    }
    fm->preview_text[pos] = '\0';
    gfx_text_preview_set_text(&fm->text_preview, fm->preview_text);
}

static void fm_apply_preview_mode(fm_state_t* fm) {
    if (!fm) {
        return;
    }
    if (fm->preview_mode == FM_MODE_HEX) {
        gfx_hex_preview_set_data(&fm->hex_preview, fm->preview_data,
                                 fm->preview_bytes, 0);
    } else {
        fm_build_text_preview(fm);
    }
}

static void fm_set_preview_status(fm_state_t* fm) {
    if (fm->preview_truncated) {
        fm_set_status(fm, "Preview truncated to first 4096 bytes",
                      GFX_TEXT_ROLE_WARNING);
    } else if (fm->preview_bytes == 0) {
        fm_set_status(fm, "Empty file", GFX_TEXT_ROLE_MUTED);
    } else {
        fm_set_status(fm, "Preview ready", GFX_TEXT_ROLE_MUTED);
    }
}

static int fm_preview_file(fm_state_t* fm, const char* path) {
    if (!fm || !path) {
        return -EINVAL;
    }
    vfs_stat_t st;
    int rc = vfs_stat(path, &st);
    if (rc != VFS_OK) {
        fm_log_error("preview", path, rc);
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_str(msg, sizeof(msg), &pos, "Preview failed (");
        fm_append_str(msg, sizeof(msg), &pos, fm_err_name(rc));
        fm_append_str(msg, sizeof(msg), &pos, ")");
        fm_set_status(fm, msg, GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return rc;
    }
    if (st.type != VFS_TYPE_FILE) {
        fm_log_error("preview", path, -EISDIR);
        fm_set_status(fm, "Preview failed (-EISDIR)", GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return -EISDIR;
    }
    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        fm_log_error("preview", path, fd);
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_str(msg, sizeof(msg), &pos, "Preview failed (");
        fm_append_str(msg, sizeof(msg), &pos, fm_err_name(fd));
        fm_append_str(msg, sizeof(msg), &pos, ")");
        fm_set_status(fm, msg, GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return fd;
    }

    uint32 total = 0;
    int read_rc = VFS_OK;
    while (total < FM_PREVIEW_MAX) {
        int64_t n = vfs_read(fd, fm->preview_data + total,
                             (size_t)(FM_PREVIEW_MAX - total));
        if (n < 0) {
            read_rc = (int)n;
            break;
        }
        if (n == 0) {
            break;
        }
        total += (uint32)n;
    }
    int close_rc = vfs_close(fd);
    if (read_rc == VFS_OK && close_rc != VFS_OK) {
        read_rc = close_rc;
    }
    if (read_rc != VFS_OK) {
        fm_log_error("preview", path, read_rc);
        char msg[FM_STATUS_MAX];
        uint32 pos = 0;
        msg[0] = '\0';
        fm_append_str(msg, sizeof(msg), &pos, "Preview failed (");
        fm_append_str(msg, sizeof(msg), &pos, fm_err_name(read_rc));
        fm_append_str(msg, sizeof(msg), &pos, ")");
        fm_set_status(fm, msg, GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return read_rc;
    }

    fm_copy_str(fm->preview_path, sizeof(fm->preview_path), path);
    fm->preview_bytes = total;
    fm->preview_full_size = st.size;
    fm->preview_truncated = (st.size > (uint64)total) ? 1u : 0u;
    fm->preview_active = 1;
    fm->preview_mode = fm_data_is_binary(fm->preview_data, total) ?
                       FM_MODE_HEX : FM_MODE_TEXT;
    fm_apply_preview_mode(fm);
    fm_log_preview(fm);
    fm_set_preview_status(fm);
    fm_mark_dirty();
    return VFS_OK;
}

/* ------------------------------------------------------------------ */
/* Widget callbacks                                                   */
/* ------------------------------------------------------------------ */

static void fm_list_select(gfx_widget_t* w, uint32 index, void* user_data) {
    (void)w;
    (void)index;
    fm_state_t* fm = (fm_state_t*)user_data;
    if (!fm) {
        return;
    }
    fm_reset_preview(fm);
    fm_mark_dirty();
}

static void fm_root_activate(gfx_widget_t* w, void* user_data) {
    (void)user_data;
    fm_state_t* fm = &g_fm;
    if (!w || !fm->active) {
        return;
    }
    if (w->id < FM_ID_ROOT_BASE) {
        return;
    }
    uint32 idx = w->id - FM_ID_ROOT_BASE;
    if (idx >= fm->root_count) {
        return;
    }
    char target[VFS_PATH_MAX];
    fm_copy_str(target, sizeof(target), fm->roots[idx]);
    if (fm_navigate_internal(fm, target, 0) == VFS_OK) {
        gfx_widget_tree_focus(&fm->tree, &fm->list.base);
    }
}

static void fm_up_activate(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    fm_state_t* fm = &g_fm;
    if (!fm->active) {
        return;
    }
    char parent[VFS_PATH_MAX];
    int rc = fm_path_parent(fm->path, parent, sizeof(parent));
    if (rc != VFS_OK) {
        fm_log_error("parent", fm->path, rc);
        fm_set_status(fm, "Invalid parent path", GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return;
    }
    if (strcmp(parent, fm->path) != 0) {
        (void)fm_navigate_internal(fm, parent, 0);
    }
}

static void fm_refresh_activate(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    fm_state_t* fm = &g_fm;
    if (!fm->active) {
        return;
    }
    char current[VFS_PATH_MAX];
    fm_copy_str(current, sizeof(current), fm->path);
    (void)fm_navigate_internal(fm, current, 0);
}

static void fm_home_activate(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    fm_state_t* fm = &g_fm;
    if (!fm->active) {
        return;
    }
    if (fm_navigate_internal(fm, "/", 0) == VFS_OK) {
        gfx_widget_tree_focus(&fm->tree, &fm->list.base);
    }
}

static void fm_mode_activate(gfx_widget_t* w, void* user_data) {
    (void)w;
    (void)user_data;
    fm_state_t* fm = &g_fm;
    if (!fm->active || !fm->preview_active) {
        return;
    }
    fm->preview_mode = (fm->preview_mode == FM_MODE_HEX) ?
                       FM_MODE_TEXT : FM_MODE_HEX;
    fm_apply_preview_mode(fm);
    fm_log_preview(fm);
    fm_set_preview_status(fm);
    fm_mark_dirty();
}

static uint32 fm_list_row_at(fm_state_t* fm, sint32 x, sint32 y) {
    if (!fm || fm->entry_count == 0) {
        return GFX_LIST_NONE;
    }
    gfx_rect_t r = fm->list.base.bounds;
    if (x < r.x || y < r.y) {
        return GFX_LIST_NONE;
    }
    uint32 lx = (uint32)(x - r.x);
    uint32 ly = (uint32)(y - r.y);
    if (lx >= r.w || ly >= r.h) {
        return GFX_LIST_NONE;
    }
    if (fm->list.show_scrollbar) {
        uint32 sbw = fm->layout.scrollbar_width ?
                     fm->layout.scrollbar_width : 12u;
        if (sbw < r.w && lx >= r.w - sbw) {
            return GFX_LIST_NONE;
        }
    }
    uint32 row_h = fm->list.row_height ? fm->list.row_height :
                   (fm->layout.list_row_height ?
                    fm->layout.list_row_height : 22u);
    if (row_h == 0) {
        row_h = 1;
    }
    uint32 row = ly / row_h;
    if (row >= fm->list.visible_rows) {
        return GFX_LIST_NONE;
    }
    uint32 index = fm->list.first_row + row;
    if (index >= fm->entry_count) {
        return GFX_LIST_NONE;
    }
    return index;
}

static void fm_open_row(fm_state_t* fm, uint32 row) {
    if (!fm || row >= fm->entry_count) {
        return;
    }
    fm_entry_t* e = &fm->entries[row];
    char joined[VFS_PATH_MAX];
    int rc = fm_path_join(fm->path, e->name, joined, sizeof(joined));
    if (rc != VFS_OK) {
        fm_log_error("join", e->name, rc);
        fm_set_status(fm, "Path too long (-ENAMETOOLONG)",
                      GFX_TEXT_ROLE_ERROR);
        fm_mark_dirty();
        return;
    }
    if (e->type == VFS_TYPE_DIR) {
        if (fm_navigate_internal(fm, joined, 0) == VFS_OK) {
            gfx_widget_tree_focus(&fm->tree, &fm->list.base);
        }
    } else {
        (void)fm_preview_file(fm, joined);
    }
}

/* ------------------------------------------------------------------ */
/* App callbacks                                                      */
/* ------------------------------------------------------------------ */

static void fm_on_draw(wm_window_t* w, gfx_surface_t* client) {
    if (!w || !client) {
        return;
    }
    fm_state_t* fm = (fm_state_t*)w->user_data;
    if (!fm) {
        return;
    }
    fm->width = client->width;
    fm->height = client->height;
    fm_layout(fm, client->width, client->height);
    if (fm->tree.surface != client) {
        gfx_widget_tree_set_surface(&fm->tree, client);
    }
    gfx_surface_reset_clip(client);
    gfx_widget_tree_draw(&fm->tree, client, gfx_theme_get(), &fm->layout);
}

static int fm_on_event(wm_window_t* w, const gfx_event_t* event) {
    if (!w || !event) {
        return 0;
    }
    fm_state_t* fm = (fm_state_t*)w->user_data;
    if (!fm || !fm->active) {
        return 0;
    }
    switch (event->type) {
        case GFX_EVENT_POINTER_DOWN: {
            if ((event->data.pointer.buttons & GFX_POINTER_BUTTON_LEFT) == 0) {
                return 0;
            }
            uint32 row = fm_list_row_at(fm, event->data.pointer.x,
                                        event->data.pointer.y);
            if (row == GFX_LIST_NONE) {
                return 0;
            }
            fm->list.selected = row;
            if (fm->entries[row].type == VFS_TYPE_DIR) {
                fm_reset_preview(fm);
                fm_mark_dirty();
            } else {
                fm_open_row(fm, row);
            }
            return 1;
        }
        case GFX_EVENT_POINTER_DOUBLE_CLICK: {
            uint32 row = fm_list_row_at(fm, event->data.pointer.x,
                                        event->data.pointer.y);
            if (row == GFX_LIST_NONE) {
                return 0;
            }
            fm->list.selected = row;
            if (fm->entries[row].type == VFS_TYPE_DIR) {
                fm_open_row(fm, row);
                return 1;
            }
            fm_open_row(fm, row);
            return 1;
        }
        case GFX_EVENT_KEY_DOWN: {
            uint32 key = event->data.key.keycode;
            char ch = event->data.key.character;
            if (key == GFX_KEY_BACKSPACE || ch == '\b') {
                char parent[VFS_PATH_MAX];
                int rc = fm_path_parent(fm->path, parent, sizeof(parent));
                if (rc != VFS_OK) {
                    fm_log_error("parent", fm->path, rc);
                    fm_set_status(fm, "Invalid parent path",
                                  GFX_TEXT_ROLE_ERROR);
                    fm_mark_dirty();
                    return 1;
                }
                if (strcmp(parent, fm->path) != 0) {
                    (void)fm_navigate_internal(fm, parent, 0);
                }
                return 1;
            }
            if ((key == GFX_KEY_ENTER || ch == '\n' || ch == '\r') &&
                (fm->tree.focused == NULL ||
                 fm->tree.focused == &fm->list.base)) {
                if (fm->list.selected != GFX_LIST_NONE &&
                    fm->list.selected < fm->entry_count) {
                    fm_open_row(fm, fm->list.selected);
                }
                return 1;
            }
            return 0;
        }
        case GFX_EVENT_POINTER_WHEEL:
        default:
            return 0;
    }
}

static void fm_on_resize(wm_window_t* w, uint32 client_w, uint32 client_h) {
    if (!w) {
        return;
    }
    fm_state_t* fm = (fm_state_t*)w->user_data;
    if (!fm) {
        return;
    }
    fm->width = client_w;
    fm->height = client_h;
    wm_invalidate_client(w);
}

static void fm_on_destroy(wm_window_t* w) {
    (void)w;
    g_fm.active = 0;
    g_fm.window_id = 0;
    g_fm.tree.root = NULL;
    g_fm.tree.focused = NULL;
    g_fm.tree.hovered = NULL;
    g_fm.tree.captured = NULL;
    g_fm.tree.surface = NULL;
    debug_print("[fm] close\n");
}

/* ------------------------------------------------------------------ */
/* Layout and widget initialization                                   */
/* ------------------------------------------------------------------ */

static void fm_layout(fm_state_t* fm, uint32 w, uint32 h) {
    const gfx_theme_t* theme = gfx_theme_get();
    if (!theme || !fm) {
        return;
    }
    uint32 dw = gfx_display_available() ? gfx_display_width() : w;
    uint32 dh = gfx_display_available() ? gfx_display_height() : h;
    if (dw == 0) dw = w;
    if (dh == 0) dh = h;
    gfx_theme_layout(dw, dh, &fm->layout);
    gfx_layout_t* L = &fm->layout;
    if (L->padding == 0) L->padding = 8u;
    if (L->padding_small == 0) L->padding_small = 4u;
    if (L->padding_large == 0) L->padding_large = 12u;
    if (L->button_height == 0) L->button_height = 22u;
    if (L->list_row_height == 0) L->list_row_height = 22u;
    if (L->line_height == 0) L->line_height = 12u;
    if (L->scrollbar_width == 0) L->scrollbar_width = 12u;
    if (L->font_scale == 0) L->font_scale = 1u;

    uint32 pad = L->padding;
    uint32 gap = L->padding_small;
    if (gap < 2u) gap = 2u;
    uint32 btn_h = L->button_height;
    if (btn_h < 16u) btn_h = 16u;
    uint32 line_h = L->line_height;
    if (line_h < 10u) line_h = 10u;

    uint32 toolbar_y = pad;
    uint32 content_y = pad + btn_h + pad;
    if (content_y > h) content_y = h;
    uint32 status_h = line_h;
    uint32 status_y = h > pad + status_h ? h - pad - status_h : 0u;
    uint32 content_bottom = status_y > pad ? status_y - pad :
                           (h > status_h ? h - status_h : 0u);
    uint32 content_h = content_bottom > content_y ?
                       content_bottom - content_y : 0u;

    uint32 sidebar_w = w / 6u;
    if (sidebar_w < 110u) sidebar_w = 110u;
    if (sidebar_w > 180u) sidebar_w = 180u;
    if (sidebar_w > w / 2u) sidebar_w = w / 2u;
    uint32 list_x = pad + sidebar_w + pad;
    if (list_x > w) list_x = w;
    uint32 avail = w > list_x + pad ? w - list_x - pad : 0u;
    uint32 pane_gap = pad;
    uint32 pane_w = avail > pane_gap ? (avail - pane_gap) / 2u : 0u;
    uint32 preview_x = list_x + pane_w + pane_gap;
    uint32 preview_w = avail > pane_w + pane_gap ?
                       avail - pane_w - pane_gap : 0u;

    /* Sidebar: mounts/roots + availability note. */
    gfx_widget_set_bounds(&fm->sidebar_label.base,
                          gfx_rect_make((sint32)pad, (sint32)content_y,
                                        sidebar_w, line_h));
    uint32 root_y = content_y + line_h + gap;
    for (uint32 i = 0; i < FM_MAX_ROOTS; i++) {
        gfx_button_t* btn = &fm->root_buttons[i];
        if (i < fm->root_count) {
            gfx_button_set_text(btn, fm->roots[i]);
            gfx_widget_set_bounds(&btn->base,
                                  gfx_rect_make((sint32)pad, (sint32)root_y,
                                                sidebar_w, btn_h));
            gfx_widget_set_visible(&btn->base, 1u);
            int selected = 0;
            if (strcmp(fm->roots[i], "/mnt/fat") == 0) {
                selected = (strcmp(fm->path, "/mnt/fat") == 0 ||
                            strncmp(fm->path, "/mnt/fat/", 9) == 0);
            } else {
                selected = !(strcmp(fm->path, "/mnt/fat") == 0 ||
                             strncmp(fm->path, "/mnt/fat/", 9) == 0);
            }
            gfx_widget_set_state_flag(&btn->base, GFX_WIDGET_STATE_SELECTED,
                                      selected ? 1u : 0u);
            root_y += btn_h + gap;
        } else {
            gfx_button_set_text(btn, "");
            gfx_widget_set_bounds(&btn->base, gfx_rect_make(0, 0, 0, 0));
            gfx_widget_set_visible(&btn->base, 0u);
            gfx_widget_set_state_flag(&btn->base, GFX_WIDGET_STATE_SELECTED,
                                      0u);
        }
    }
    gfx_widget_set_bounds(&fm->sidebar_note.base,
                          gfx_rect_make((sint32)pad,
                                        (sint32)(root_y + gap),
                                        sidebar_w, line_h));

    /* Toolbar: path text plus Up/Refresh/Home/Mode buttons. */
    uint32 up_w = 44u;
    uint32 refresh_w = 72u;
    uint32 home_w = 52u;
    uint32 mode_w = 92u;
    if (w < 640u) {
        up_w = 32u;
        refresh_w = 52u;
        home_w = 36u;
        mode_w = 64u;
    }
    uint32 total_btn_w = up_w + refresh_w + home_w + mode_w + gap * 3u;
    uint32 btn_start = w > pad + total_btn_w ? w - pad - total_btn_w : 0u;
    uint32 path_w = btn_start > pad + gap ? btn_start - pad - gap : 0u;
    gfx_widget_set_bounds(&fm->path_label.base,
                          gfx_rect_make((sint32)pad, (sint32)toolbar_y,
                                        path_w, btn_h));
    gfx_label_set_text(&fm->path_label, fm->path);
    uint32 bx = btn_start;
    gfx_widget_set_bounds(&fm->up_button.base,
                          gfx_rect_make((sint32)bx, (sint32)toolbar_y,
                                        up_w, btn_h));
    bx += up_w + gap;
    gfx_widget_set_bounds(&fm->refresh_button.base,
                          gfx_rect_make((sint32)bx, (sint32)toolbar_y,
                                        refresh_w, btn_h));
    bx += refresh_w + gap;
    gfx_widget_set_bounds(&fm->home_button.base,
                          gfx_rect_make((sint32)bx, (sint32)toolbar_y,
                                        home_w, btn_h));
    bx += home_w + gap;
    gfx_widget_set_bounds(&fm->mode_button.base,
                          gfx_rect_make((sint32)bx, (sint32)toolbar_y,
                                        mode_w, btn_h));
    if (fm->preview_active && fm->preview_mode == FM_MODE_HEX) {
        fm_copy_str(fm->mode_text, sizeof(fm->mode_text), "Mode: Hex");
    } else {
        fm_copy_str(fm->mode_text, sizeof(fm->mode_text), "Mode: Text");
    }
    gfx_button_set_text(&fm->mode_button, fm->mode_text);
    gfx_widget_set_enabled(&fm->mode_button.base,
                           fm->preview_active ? 1u : 0u);

    /* Directory list and preview pane. */
    fm->list_rect = gfx_rect_make((sint32)list_x, (sint32)content_y,
                                  pane_w, content_h);
    gfx_widget_set_bounds(&fm->list.base, fm->list_rect);
    uint32 info_h = line_h;
    gfx_widget_set_bounds(&fm->info_path_label.base,
                          gfx_rect_make((sint32)preview_x, (sint32)content_y,
                                        preview_w, info_h));
    gfx_widget_set_bounds(&fm->info_meta_label.base,
                          gfx_rect_make((sint32)preview_x,
                                        (sint32)(content_y + info_h + 2u),
                                        preview_w, info_h));
    gfx_widget_set_bounds(&fm->info_state_label.base,
                          gfx_rect_make((sint32)preview_x,
                                        (sint32)(content_y +
                                                 (info_h + 2u) * 2u),
                                        preview_w, info_h));
    uint32 preview_y = content_y + (info_h + 2u) * 3u;
    uint32 preview_h = content_h > (preview_y - content_y) ?
                       content_h - (preview_y - content_y) : 0u;
    fm->preview_rect = gfx_rect_make((sint32)preview_x, (sint32)preview_y,
                                     preview_w, preview_h);
    gfx_widget_set_bounds(&fm->text_preview.base, fm->preview_rect);
    gfx_widget_set_bounds(&fm->hex_preview.base, fm->preview_rect);
    int text_visible = fm->preview_active &&
                       fm->preview_mode == FM_MODE_TEXT;
    int hex_visible = fm->preview_active &&
                      fm->preview_mode == FM_MODE_HEX;
    gfx_widget_set_visible(&fm->text_preview.base,
                           text_visible ? 1u : 0u);
    gfx_widget_set_visible(&fm->hex_preview.base,
                           hex_visible ? 1u : 0u);

    /* Status line. */
    gfx_widget_set_bounds(&fm->status_label.base,
                          gfx_rect_make((sint32)pad, (sint32)status_y,
                                        w > pad * 2u ? w - pad * 2u : 0u,
                                        status_h));
    gfx_label_set_text(&fm->status_label, fm->status);
    gfx_label_set_color_role(&fm->status_label, fm->status_role);

    /* Preview info strings. */
    if (fm->preview_active) {
        uint32 pos = 0;
        fm->info_path[0] = '\0';
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos, "Path: ");
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos,
                      fm->preview_path);
        pos = 0;
        fm->info_meta[0] = '\0';
        fm_append_str(fm->info_meta, sizeof(fm->info_meta), &pos,
                      "file size=");
        fm_append_u64(fm->info_meta, sizeof(fm->info_meta), &pos,
                      fm->preview_full_size);
        fm_append_str(fm->info_meta, sizeof(fm->info_meta), &pos,
                      " shown=");
        fm_append_u64(fm->info_meta, sizeof(fm->info_meta), &pos,
                      fm->preview_bytes);
        fm_append_str(fm->info_meta, sizeof(fm->info_meta), &pos,
                      fm->preview_truncated ? " trunc=yes" : " trunc=no");
        fm_copy_str(fm->info_state, sizeof(fm->info_state),
                    fm->preview_bytes == 0 ?
                    "empty file" :
                    (fm->preview_mode == FM_MODE_HEX ?
                     "mode=hex" : "mode=text"));
    } else if (fm->list.selected != GFX_LIST_NONE &&
               fm->list.selected < fm->entry_count) {
        fm_entry_t* e = &fm->entries[fm->list.selected];
        char joined[VFS_PATH_MAX];
        if (fm_path_join(fm->path, e->name, joined, sizeof(joined)) != VFS_OK) {
            fm_copy_str(joined, sizeof(joined), e->name);
        }
        uint32 pos = 0;
        fm->info_path[0] = '\0';
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos, "Path: ");
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos, joined);
        pos = 0;
        fm->info_meta[0] = '\0';
        if (e->type == VFS_TYPE_DIR) {
            fm_append_str(fm->info_meta, sizeof(fm->info_meta), &pos,
                          "directory");
            fm_copy_str(fm->info_state, sizeof(fm->info_state),
                        "Double-click or Enter to open");
        } else {
            fm_append_str(fm->info_meta, sizeof(fm->info_meta), &pos,
                          "file size=");
            fm_append_u64(fm->info_meta, sizeof(fm->info_meta), &pos,
                          e->size);
            fm_copy_str(fm->info_state, sizeof(fm->info_state),
                        "Click or Enter to preview");
        }
    } else {
        uint32 pos = 0;
        fm->info_path[0] = '\0';
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos, "Path: ");
        fm_append_str(fm->info_path, sizeof(fm->info_path), &pos, fm->path);
        fm_copy_str(fm->info_meta, sizeof(fm->info_meta),
                    fm->entry_count == 0 ? "empty directory" : "no selection");
        fm->info_state[0] = '\0';
    }
    gfx_label_set_text(&fm->info_path_label, fm->info_path);
    gfx_label_set_text(&fm->info_meta_label, fm->info_meta);
    gfx_label_set_text(&fm->info_state_label, fm->info_state);

    gfx_widget_tree_relayout(&fm->tree,
                             gfx_rect_make(0, 0, w, h),
                             theme, L);
}

static void fm_init_widgets(fm_state_t* fm) {
    gfx_panel_init(&fm->root_panel, FM_ID_ROOT, NULL);
    fm->root_panel.fill = 1;
    fm->root_panel.border = 1;
    fm->root_panel.titlebar = 0;

    gfx_label_init(&fm->sidebar_label, FM_ID_SIDEBAR_LABEL, "Mounts",
                   GFX_TEXT_ROLE_MUTED);
    gfx_label_init(&fm->sidebar_note, FM_ID_SIDEBAR_NOTE, "Read-only VFS",
                   GFX_TEXT_ROLE_MUTED);
    gfx_label_init(&fm->path_label, FM_ID_PATH, "/", GFX_TEXT_ROLE_TEXT);
    gfx_button_init(&fm->up_button, FM_ID_UP, "Up", fm_up_activate, fm);
    gfx_button_init(&fm->refresh_button, FM_ID_REFRESH, "Refresh",
                    fm_refresh_activate, fm);
    gfx_button_init(&fm->home_button, FM_ID_HOME, "Home",
                    fm_home_activate, fm);
    gfx_button_init(&fm->mode_button, FM_ID_MODE, "Mode: Text",
                    fm_mode_activate, fm);
    gfx_list_view_init(&fm->list, FM_ID_LIST, NULL, 0);
    gfx_list_view_set_callbacks(&fm->list, fm_list_select, NULL, fm);
    gfx_label_init(&fm->info_path_label, FM_ID_INFO_PATH, "",
                   GFX_TEXT_ROLE_TEXT);
    gfx_label_init(&fm->info_meta_label, FM_ID_INFO_META, "",
                   GFX_TEXT_ROLE_MUTED);
    gfx_label_init(&fm->info_state_label, FM_ID_INFO_STATE, "",
                   GFX_TEXT_ROLE_ACCENT);
    gfx_text_preview_init(&fm->text_preview, FM_ID_TEXT_PREVIEW, "");
    gfx_hex_preview_init(&fm->hex_preview, FM_ID_HEX_PREVIEW,
                         fm->preview_data, 0, 0);
    fm->hex_preview.bytes_per_row = 8u;
    gfx_label_init(&fm->status_label, FM_ID_STATUS, "", GFX_TEXT_ROLE_MUTED);

    for (uint32 i = 0; i < FM_MAX_ROOTS; i++) {
        gfx_button_init(&fm->root_buttons[i], FM_ID_ROOT_BASE + i, "",
                        fm_root_activate, fm);
        gfx_widget_set_visible(&fm->root_buttons[i].base, 0u);
    }

    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->sidebar_label.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->root_buttons[0].base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->root_buttons[1].base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->sidebar_note.base);
    (void)gfx_widget_add_child(&fm->root_panel.base, &fm->path_label.base);
    (void)gfx_widget_add_child(&fm->root_panel.base, &fm->up_button.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->refresh_button.base);
    (void)gfx_widget_add_child(&fm->root_panel.base, &fm->home_button.base);
    (void)gfx_widget_add_child(&fm->root_panel.base, &fm->mode_button.base);
    (void)gfx_widget_add_child(&fm->root_panel.base, &fm->list.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->info_path_label.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->info_meta_label.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->info_state_label.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->text_preview.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->hex_preview.base);
    (void)gfx_widget_add_child(&fm->root_panel.base,
                               &fm->status_label.base);
    gfx_widget_tree_init(&fm->tree, &fm->root_panel.base, NULL);
}

/* ------------------------------------------------------------------ */
/* App contract and launch                                            */
/* ------------------------------------------------------------------ */

int file_manager_init(void) {
    g_fm_initialized = 1;
    return 0;
}

wm_window_t* file_manager_launch(void) {
    if (!wm_available()) {
        debug_print("[fm] launch failed: wm unavailable\n");
        return NULL;
    }
    if (g_fm.window_id != 0) {
        wm_window_t* existing = wm_window_by_id(g_fm.window_id);
        if (existing) {
            (void)wm_focus_window(existing->id);
            wm_invalidate_client(existing);
            return existing;
        }
        g_fm.window_id = 0;
    }
    memset(&g_fm, 0, sizeof(g_fm));
    g_fm.width = FM_WINDOW_W;
    g_fm.height = FM_WINDOW_H;
    fm_init_widgets(&g_fm);
    fm_discover_roots(&g_fm);
    if (g_fm.fat_available) {
        gfx_label_set_text(&g_fm.sidebar_note, "Read-only VFS");
    } else {
        gfx_label_set_text(&g_fm.sidebar_note, "FAT unavailable");
    }

    wm_window_t* w = wm_create_window("File Manager", FM_WINDOW_X,
                                      FM_WINDOW_Y, FM_WINDOW_W, FM_WINDOW_H);
    if (!w) {
        debug_print("[fm] launch failed: create window\n");
        g_fm.active = 0;
        return NULL;
    }
    g_fm.window_id = w->id;
    g_fm.active = 1;
    w->user_data = &g_fm;
    w->widget_tree = &g_fm.tree;
    if (fm_navigate_internal(&g_fm, "/", 1) != VFS_OK) {
        /* Initial root failure leaves an error status, never a panic. */
        fm_set_status(&g_fm, "Root listing failed", GFX_TEXT_ROLE_ERROR);
    }
    gfx_widget_tree_focus(&g_fm.tree, &g_fm.list.base);
    wm_invalidate_client(w);
    return w;
}

static const app_t g_file_manager_app = {
    "file-manager",
    "File Manager",
    "folder",
    file_manager_init,
    file_manager_launch,
    fm_on_draw,
    fm_on_event,
    fm_on_resize,
    fm_on_destroy
};

const app_t* file_manager_app(void) {
    return &g_file_manager_app;
}

/* ------------------------------------------------------------------ */
/* Offscreen selftest                                                 */
/* ------------------------------------------------------------------ */

static int fm_selftest_fail(const char* reason) {
    debug_print("[fm] selftest FAIL ");
    debug_print(reason ? reason : "unknown");
    debug_print("\n");
    return -1;
}

int file_manager_selftest(void) {
    char out[VFS_PATH_MAX];
    char parent[VFS_PATH_MAX];
    char longname[300];
    for (uint32 i = 0; i < sizeof(longname) - 1u; i++) {
        longname[i] = 'a';
    }
    longname[sizeof(longname) - 1u] = '\0';

    if (fm_path_join("/", "etc", out, sizeof(out)) != VFS_OK ||
        strcmp(out, "/etc") != 0) {
        return fm_selftest_fail("join-root");
    }
    if (fm_path_join("/etc", "version", out, sizeof(out)) != VFS_OK ||
        strcmp(out, "/etc/version") != 0) {
        return fm_selftest_fail("join-sub");
    }
    if (fm_path_join("/etc", "..", out, sizeof(out)) != VFS_OK ||
        strcmp(out, "/") != 0) {
        return fm_selftest_fail("join-dotdot");
    }
    if (fm_path_join("/mnt/fat", "etc", out, sizeof(out)) != VFS_OK ||
        strcmp(out, "/mnt/fat/etc") != 0) {
        return fm_selftest_fail("join-mount");
    }
    if (fm_path_join("/", longname, out, sizeof(out)) != -ENAMETOOLONG) {
        return fm_selftest_fail("join-bound");
    }

    if (fm_path_parent("/", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/") != 0) {
        return fm_selftest_fail("parent-root");
    }
    if (fm_path_parent("/etc", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/") != 0) {
        return fm_selftest_fail("parent-top");
    }
    if (fm_path_parent("/etc/version", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/etc") != 0) {
        return fm_selftest_fail("parent-sub");
    }
    if (fm_path_parent("/mnt/fat", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/") != 0) {
        return fm_selftest_fail("parent-mount-root");
    }
    if (fm_path_parent("/mnt/fat/etc", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/mnt/fat") != 0) {
        return fm_selftest_fail("parent-mount-sub");
    }
    if (fm_path_parent("/a/b/../..", parent, sizeof(parent)) != VFS_OK ||
        strcmp(parent, "/") != 0) {
        return fm_selftest_fail("parent-clamped");
    }
    (void)g_fm_initialized;
    debug_print("[fm] selftest PASS\n");
    return 0;
}
