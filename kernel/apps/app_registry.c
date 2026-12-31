#include "app.h"
#include "file_manager.h"
#include "sysmon.h"
#include "string.h"
#include "video.h"

static const app_t* g_apps[APP_MAX];
static uint32 g_app_count;
static uint8 g_app_ready;

static void app_log(const char* text) {
    debug_print("[app] ");
    debug_print(text);
    debug_print("\n");
}

int app_register(const app_t* app) {
    if (!app || !app->id || !app->name) {
        return -1;
    }
    if (g_app_count >= APP_MAX) {
        return -1;
    }
    for (uint32 i = 0; i < g_app_count; i++) {
        if (strcmp(g_apps[i]->id, app->id) == 0) {
            return -1;
        }
    }
    g_apps[g_app_count++] = app;
    return 0;
}

int app_registry_init(void) {
    if (g_app_ready) {
        return 0;
    }
    memset(g_apps, 0, sizeof(g_apps));
    g_app_count = 0;
    if (app_register(file_manager_app()) != 0) {
        app_log("register failed file-manager");
        return -1;
    }
    if (app_register(sysmon_app()) != 0) {
        app_log("register failed sysmon");
        return -1;
    }
    for (uint32 i = 0; i < g_app_count; i++) {
        const app_t* app = g_apps[i];
        if (app->init) {
            (void)app->init();
        }
    }
    g_app_ready = 1;
    debug_print("[app] registered=");
    {
        char buf[8];
        uint32 n = g_app_count;
        uint32 pos = 0;
        if (n == 0) {
            buf[pos++] = '0';
        } else {
            char rev[8];
            uint32 r = 0;
            while (n != 0 && r < sizeof(rev)) {
                rev[r++] = (char)('0' + (n % 10u));
                n /= 10u;
            }
            while (r > 0 && pos < sizeof(buf) - 1u) {
                buf[pos++] = rev[--r];
            }
        }
        buf[pos] = '\0';
        debug_print(buf);
    }
    debug_print("\n");
    return 0;
}

uint32 app_count(void) {
    return g_app_count;
}

const app_t* app_at(uint32 index) {
    if (index >= g_app_count) {
        return NULL;
    }
    return g_apps[index];
}

const app_t* app_find(const char* id) {
    if (!id) {
        return NULL;
    }
    for (uint32 i = 0; i < g_app_count; i++) {
        if (strcmp(g_apps[i]->id, id) == 0) {
            return g_apps[i];
        }
    }
    return NULL;
}

wm_window_t* app_launch(uint32 index) {
    const app_t* app = app_at(index);
    if (!app || !app->launch) {
        return NULL;
    }
    wm_window_t* w = app->launch();
    if (!w) {
        debug_print("[app] launch failed id=");
        debug_print(app->id);
        debug_print("\n");
        return NULL;
    }
    if (app->draw) {
        w->on_draw = app->draw;
    }
    if (app->event) {
        w->on_event = app->event;
    }
    if (app->resize) {
        w->on_resize = app->resize;
    }
    w->on_close = app->destroy;
    wm_invalidate_client(w);
    wm_invalidate_chrome(w);
    debug_print("[app] launch id=");
    debug_print(app->id);
    debug_print(" window=");
    {
        char buf[12];
        uint32 n = w->id;
        uint32 pos = 0;
        if (n == 0) {
            buf[pos++] = '0';
        } else {
            char rev[12];
            uint32 r = 0;
            while (n != 0 && r < sizeof(rev)) {
                rev[r++] = (char)('0' + (n % 10u));
                n /= 10u;
            }
            while (r > 0 && pos < sizeof(buf) - 1u) {
                buf[pos++] = rev[--r];
            }
        }
        buf[pos] = '\0';
        debug_print(buf);
    }
    debug_print("\n");
    return w;
}

wm_window_t* app_launch_id(const char* id) {
    if (!id) {
        return NULL;
    }
    for (uint32 i = 0; i < g_app_count; i++) {
        if (strcmp(g_apps[i]->id, id) == 0) {
            return app_launch(i);
        }
    }
    return NULL;
}
