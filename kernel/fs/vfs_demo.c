#include "vfs.h"
#include "graphics.h"
#include "gfx.h"
#include "gfx_theme.h"
#include "string.h"
#include "video.h"

/*
 * AutismOS boot-time VFS demo.
 *
 * Lists the initrd root and verifies the tracked fixture files through the
 * public VFS API:
 *   /hello.txt   24 B  "Hello from AutismOS VFS\n"
 *   /etc/version 18 B  "autismos 0.64-p34\n"
 *   /big.bin     5000 B pattern (i*37+11)&0xFF, read in bounded chunks
 *
 * Serial output is produced by debug_print(); a compact status panel is cached and
 * drawn by desktop_draw() on every repaint so it survives the desktop loop.
 * The demo never panics on failure.
 */

#define VFS_DEMO_LINES      6u
#define VFS_DEMO_LINE_MAX   40u
#define VFS_DEMO_ROOT_MAX   64u
#define VFS_DEMO_SMALL_MAX  64u
#define VFS_DEMO_CHUNK_MAX  128u

static const char g_expected_hello[] = "Hello from AutismOS VFS\n";
static const char g_expected_version[] = "autismos 0.64-p34\n";

static char g_demo_lines[VFS_DEMO_LINES][VFS_DEMO_LINE_MAX];
static uint32_t g_demo_line_count;
static uint8_t g_demo_ready;
static uint8_t g_demo_status; /* 0 none, 1 pass, 2 fail, 3 no bootfs */

static uint8_t g_demo_small[VFS_DEMO_SMALL_MAX];
static uint8_t g_demo_chunk[VFS_DEMO_CHUNK_MAX];
static char g_demo_text[VFS_DEMO_SMALL_MAX + 1];

static void demo_line_copy(uint32_t idx, const char *text) {
    if (idx >= VFS_DEMO_LINES || !text)
        return;
    size_t n = strlen(text);
    if (n >= VFS_DEMO_LINE_MAX)
        n = VFS_DEMO_LINE_MAX - 1u;
    memcpy(g_demo_lines[idx], text, n);
    g_demo_lines[idx][n] = '\0';
}

static void demo_line_append(uint32_t idx, const char *text) {
    if (idx >= VFS_DEMO_LINES || !text)
        return;
    size_t have = strlen(g_demo_lines[idx]);
    if (have >= VFS_DEMO_LINE_MAX - 1u)
        return;
    size_t room = VFS_DEMO_LINE_MAX - 1u - have;
    size_t add = strlen(text);
    if (add > room)
        add = room;
    memcpy(g_demo_lines[idx] + have, text, add);
    g_demo_lines[idx][have + add] = '\0';
}

static void demo_line_append_u64(uint32_t idx, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0u) {
        demo_line_append(idx, "0");
        return;
    }
    while (v != 0u && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    char out[24];
    int i = 0;
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
    demo_line_append(idx, out);
}

static void demo_put_u64(char *out, uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0u) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (v != 0u && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    int i = 0;
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
}

static const char *demo_err_name(int rc) {
    int code = rc < 0 ? -rc : rc;
    switch (code) {
    case ENOENT:
        return "-ENOENT";
    case EIO:
        return "-EIO";
    case EBADF:
        return "-EBADF";
    case ENOMEM:
        return "-ENOMEM";
    case EEXIST:
        return "-EEXIST";
    case ENOTDIR:
        return "-ENOTDIR";
    case EISDIR:
        return "-EISDIR";
    case EINVAL:
        return "-EINVAL";
    case EMFILE:
        return "-EMFILE";
    case ENOSPC:
        return "-ENOSPC";
    case EROFS:
        return "-EROFS";
    case ENAMETOOLONG:
        return "-ENAMETOOLONG";
    case EOVERFLOW:
        return "-EOVERFLOW";
    case ENOTSUP:
        return "-ENOTSUP";
    default:
        return "error";
    }
}

static void demo_print_content(const char *label, const uint8_t *buf,
                               size_t len) {
    size_t oi = 0;
    for (size_t i = 0; i < len && oi + 1u < sizeof(g_demo_text); i++) {
        uint8_t c = buf[i];
        if (c == '\n' || c == '\r')
            continue;
        g_demo_text[oi++] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : '?';
    }
    g_demo_text[oi] = '\0';
    debug_print(label);
    debug_print("\"");
    debug_print(g_demo_text);
    debug_print("\"\n");
}

/* Read a small file, verify exact length/bytes and confirm EOF. */
static int demo_read_small_exact(const char *path, const char *expected,
                                 size_t expected_len, size_t *out_len) {
    vfs_stat_t st;
    int rc = vfs_stat(path, &st);
    if (rc != VFS_OK)
        return rc;
    if (st.type != VFS_TYPE_FILE)
        return -EISDIR;
    if (st.size != (uint64_t)expected_len)
        return -EIO;
    if (expected_len > sizeof(g_demo_small))
        return -EOVERFLOW;

    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0)
        return fd;

    size_t total = 0;
    while (total < expected_len) {
        int64_t n = vfs_read(fd, g_demo_small + total,
                             expected_len - total);
        if (n < 0) {
            vfs_close(fd);
            return (int)n;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    uint8_t extra = 0;
    int64_t more = vfs_read(fd, &extra, 1u);
    int close_rc = vfs_close(fd);
    if (more < 0)
        return (int)more;
    if (more != 0)
        return -EOVERFLOW;
    if (close_rc != VFS_OK)
        return close_rc;
    if (total != expected_len ||
        memcmp(g_demo_small, expected, expected_len) != 0)
        return -EIO;
    *out_len = total;
    return VFS_OK;
}

/* Verify /big.bin with bounded chunks and the fixture's byte pattern. */
static int demo_verify_big(const char *path, uint64_t expected_size,
                           uint64_t *out_size) {
    vfs_stat_t st;
    int rc = vfs_stat(path, &st);
    if (rc != VFS_OK)
        return rc;
    if (st.type != VFS_TYPE_FILE)
        return -EISDIR;
    if (st.size != expected_size)
        return -EIO;

    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0)
        return fd;

    uint64_t total = 0;
    while (total < expected_size) {
        size_t want = sizeof(g_demo_chunk);
        if ((uint64_t)want > expected_size - total)
            want = (size_t)(expected_size - total);
        int64_t n = vfs_read(fd, g_demo_chunk, want);
        if (n < 0) {
            vfs_close(fd);
            return (int)n;
        }
        if (n == 0) {
            vfs_close(fd);
            return -EIO;
        }
        for (int64_t j = 0; j < n; j++) {
            uint64_t off = total + (uint64_t)j;
            uint8_t exp = (uint8_t)((off * 37u + 11u) & 0xFFu);
            if (g_demo_chunk[j] != exp) {
                vfs_close(fd);
                return -EIO;
            }
        }
        total += (uint64_t)n;
    }
    uint8_t extra = 0;
    int64_t more = vfs_read(fd, &extra, 1u);
    int close_rc = vfs_close(fd);
    if (more < 0)
        return (int)more;
    if (more != 0)
        return -EOVERFLOW;
    if (close_rc != VFS_OK)
        return close_rc;
    *out_size = total;
    return VFS_OK;
}

static int demo_fail(const char *where, int rc) {
    demo_line_copy(0, "VFS: FAIL");
    demo_line_copy(1, where);
    demo_line_copy(2, demo_err_name(rc));
    g_demo_line_count = 3u;
    g_demo_status = 2u;
    debug_print("VFS: FAIL ");
    debug_print(where);
    debug_print(" rc=");
    debug_print(demo_err_name(rc));
    debug_print("\n");
    return rc != 0 ? rc : -EIO;
}

int vfs_boot_demo(void) {
    memset(g_demo_lines, 0, sizeof(g_demo_lines));
    g_demo_line_count = 0;
    g_demo_ready = 1;
    g_demo_status = 0;

    vfs_stat_t root_st;
    int rc = vfs_stat("/", &root_st);
    if (rc != VFS_OK || root_st.type != VFS_TYPE_DIR) {
        demo_line_copy(0, "VFS: no bootfs");
        demo_line_copy(1, "desktop continues");
        g_demo_line_count = 2u;
        g_demo_status = 3u;
        debug_print("VFS: demo skipped (no bootfs)\n");
        return rc != VFS_OK ? rc : -ENOTDIR;
    }

    /* Root directory listing (bounded). */
    uint32_t index = 0;
    uint32_t root_count = 0;
    vfs_dirent_t de;
    debug_print("VFS: initrd root:");
    while (root_count < VFS_DEMO_ROOT_MAX) {
        rc = vfs_readdir("/", &de, &index);
        if (rc == -ENOENT)
            break;
        if (rc != VFS_OK)
            return demo_fail("readdir /", rc);
        debug_print(" ");
        debug_print(de.name);
        if (de.type == VFS_TYPE_DIR)
            debug_print("/");
        root_count++;
    }
    debug_print("\n");

    demo_line_copy(1, "initrd: ");
    demo_line_append_u64(1, root_count);
    demo_line_append(1, " root entries");

    char num[24];
    debug_print("VFS: initrd root entries=");
    demo_put_u64(num, root_count);
    debug_print(num);
    debug_print("\n");

    /* /hello.txt */
    size_t hello_len = 0;
    size_t exp_hello_len = sizeof(g_expected_hello) - 1u;
    rc = demo_read_small_exact("/hello.txt", g_expected_hello,
                               exp_hello_len, &hello_len);
    if (rc != VFS_OK)
        return demo_fail("read /hello.txt", rc);

    debug_print("VFS: /hello.txt size=");
    demo_put_u64(num, (uint64_t)hello_len);
    debug_print(num);
    debug_print(" bytes=PASS\n");
    demo_print_content("VFS: content: ", g_demo_small, hello_len);

    demo_line_copy(2, "/hello.txt ");
    demo_line_append_u64(2, (uint64_t)hello_len);
    demo_line_append(2, " B OK");

    /* /etc/version */
    size_t version_len = 0;
    size_t exp_version_len = sizeof(g_expected_version) - 1u;
    rc = demo_read_small_exact("/etc/version", g_expected_version,
                               exp_version_len, &version_len);
    if (rc != VFS_OK)
        return demo_fail("read /etc/version", rc);

    debug_print("VFS: /etc/version size=");
    demo_put_u64(num, (uint64_t)version_len);
    debug_print(num);
    debug_print(" bytes=PASS\n");
    demo_print_content("VFS: version: ", g_demo_small, version_len);

    demo_line_copy(3, "/etc/version ");
    demo_line_append_u64(3, (uint64_t)version_len);
    demo_line_append(3, " B OK");

    /* /big.bin (5000-byte multi-chunk pattern) */
    uint64_t big_size = 0;
    const uint64_t exp_big_size = 5000u;
    rc = demo_verify_big("/big.bin", exp_big_size, &big_size);
    if (rc != VFS_OK)
        return demo_fail("read /big.bin", rc);

    debug_print("VFS: /big.bin size=");
    demo_put_u64(num, big_size);
    debug_print(num);
    debug_print(" bytes=");
    demo_put_u64(num, big_size);
    debug_print(num);
    debug_print(" pattern=PASS\n");

    demo_line_copy(4, "/big.bin ");
    demo_line_append_u64(4, big_size);
    demo_line_append(4, " B OK");

    demo_line_copy(5, "\"Hello from AutismOS VFS\"");
    demo_line_copy(0, "VFS: PASS");
    g_demo_line_count = VFS_DEMO_LINES;
    g_demo_status = 1u;
    debug_print("VFS: PASS\n");
    return VFS_OK;
}

uint32_t vfs_demo_get_line_count(void) {
    return g_demo_ready ? g_demo_line_count : 0u;
}

const char *vfs_demo_get_line(uint32_t index) {
    if (!g_demo_ready || index >= g_demo_line_count ||
        index >= VFS_DEMO_LINES)
        return "";
    return g_demo_lines[index];
}

uint8_t vfs_demo_get_status(void) {
    return g_demo_status;
}

void vfs_demo_draw_overlay(void) {
    if (!g_demo_ready || g_demo_line_count == 0)
        return;
    gfx_surface_t *s = graphics_get_target();
    if (!s || !s->pixels)
        return;
    const gfx_theme_t *theme = gfx_theme_get();
    if (!theme)
        return;

    gfx_layout_t layout;
    gfx_theme_layout(s->width, s->height, &layout);
    uint32_t pad = layout.padding;
    uint32_t lh = layout.line_height ? layout.line_height : 12u;
    uint32_t scale = layout.font_scale ? layout.font_scale : 1u;

    uint32_t max_w = 0;
    for (uint32_t i = 0; i < g_demo_line_count; i++) {
        uint32_t tw = gfx_text_width(g_demo_lines[i], scale);
        if (tw > max_w)
            max_w = tw;
    }
    uint32_t w = max_w + pad * 2u;
    uint32_t h = g_demo_line_count * lh + pad * 2u;
    uint32_t margin = layout.display_margin ? layout.display_margin : 8u;
    uint32_t x = margin;
    uint32_t y = margin * 2u;
    if (w > s->width)
        w = s->width;
    if (h > s->height)
        h = s->height;

    gfx_fill(s, gfx_rect_make((sint32)x, (sint32)y, w, h),
             theme->colors.background);
    gfx_stroke_rect(s, gfx_rect_make((sint32)x, (sint32)y, w, h),
                    theme->colors.border);

    gfx_rect_t clip = gfx_rect_make((sint32)(x + pad),
                                    (sint32)(y + pad),
                                    w > pad * 2u ? w - pad * 2u : w,
                                    h > pad * 2u ? h - pad * 2u : h);
    for (uint32_t i = 0; i < g_demo_line_count; i++) {
        gfx_color_t color = theme->colors.text;
        if (i == 0) {
            if (g_demo_status == 1u)
                color = theme->colors.success;
            else if (g_demo_status == 2u)
                color = theme->colors.error;
            else if (g_demo_status == 3u)
                color = theme->colors.warning;
        }
        gfx_text_clipped(s, clip,
                         (sint32)(x + pad),
                         (sint32)(y + pad + i * lh),
                         g_demo_lines[i], color, scale);
    }
}
