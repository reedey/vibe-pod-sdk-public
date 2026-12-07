#pragma once

// An opt-in game overlay. All coordinates use the game's logical canvas.
#include "raylib_lite_game_module.h"
#include "raylib_lite_raylib.h"
#include "vibe_pod_gamepad.h"
#include <string.h>
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif

#if defined(ESP_PLATFORM) && (CONFIG_BT_HID_HOST_ENABLED || CONFIG_BT_NIMBLE_ENABLED)
#define VIBE_POD_PANEL_HAS_RADIO 1
#else
#define VIBE_POD_PANEL_HAS_RADIO 0
#endif

typedef enum {
    VP_PANEL_NONE, VP_PANEL_BACK, VP_PANEL_SEARCH, VP_PANEL_PAIR, VP_PANEL_RECONNECT
} vp_panel_button_t;

typedef struct {
    bool open;
    int width, height;
    int32_t pointer_id, second_pointer;
    bool tracking, second_down;
    uint32_t held_actions;
    vp_panel_button_t pressed_button;
} vibe_pod_gamepad_panel_t;

static inline void vibe_pod_gamepad_panel_open(vibe_pod_gamepad_panel_t *panel,
                                                int width, int height)
{
    if (panel->open || width <= 0 || height <= 0) return;
    panel->width = width;
    panel->height = height;
    panel->open = true;
    panel->pressed_button = VP_PANEL_NONE;
}

static inline vibe_pod_pad_state_t vp_panel_snapshot(void)
{
#if VIBE_POD_PANEL_HAS_RADIO
    return vibe_pod_pad_state();
#else
    vibe_pod_pad_state_t preview = {0};
    return preview;
#endif
}

static inline vp_panel_button_t vp_panel_connection_button(vibe_pod_pad_state_t state)
{
    if (state.has_candidate) return VP_PANEL_PAIR;
    if (state.has_saved) return VP_PANEL_RECONNECT;
    return VP_PANEL_NONE;
}

static inline Rectangle vp_panel_rect(const vibe_pod_gamepad_panel_t *panel,
                                      vp_panel_button_t button)
{
    int w = panel->width, h = panel->height;
    int margin = w / 16;
    if (button == VP_PANEL_BACK) {
        Rectangle back = {(float)(w * 66 / 100), (float)(h / 24),
                          (float)(w - margin - w * 66 / 100), (float)(h * 14 / 100)};
        return back;
    }
    Rectangle row = {(float)margin, (float)(h * (button == VP_PANEL_SEARCH ? 55 : 75) / 100),
                     (float)(w - 2 * margin), (float)(h * 16 / 100)};
    return row;
}

static inline bool vp_panel_contains(Rectangle r, int x, int y)
{
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

static inline vp_panel_button_t vp_panel_hit(const vibe_pod_gamepad_panel_t *panel, int x, int y)
{
    if (vp_panel_contains(vp_panel_rect(panel, VP_PANEL_BACK), x, y)) return VP_PANEL_BACK;
#if VIBE_POD_PANEL_HAS_RADIO
    vibe_pod_pad_state_t state = vp_panel_snapshot();
    if (!state.connected && !state.scanning) {
        if (vp_panel_contains(vp_panel_rect(panel, VP_PANEL_SEARCH), x, y)) return VP_PANEL_SEARCH;
        if (!state.connecting && vp_panel_contains(vp_panel_rect(panel, VP_PANEL_PAIR), x, y))
            return vp_panel_connection_button(state);
    }
#endif
    return VP_PANEL_NONE;
}

// Call first, even when closed, so a release consumed by the panel stays there.
// Lifecycle controls (pause, resume, reset) always reach the application.
static inline bool vibe_pod_gamepad_panel_input(vibe_pod_gamepad_panel_t *panel,
                                                const raylib_lite_game_input_v1_t *event)
{
    if (event->type == RAYLIB_LITE_GAME_INPUT_CONTROL) {
        if (event->code == RAYLIB_LITE_GAME_CONTROL_RESET) {
            memset(panel, 0, sizeof(*panel));
        }
        return false;
    }
    if (event->type == RAYLIB_LITE_GAME_INPUT_ACTION && event->code >= 0 && event->code < 32) {
        uint32_t bit = UINT32_C(1) << event->code;
        bool held = (panel->held_actions & bit) != 0;
        if (!panel->open && !held) return false;
        if (event->pressed) panel->held_actions |= bit;
        else {
            panel->held_actions &= ~bit;
            if (held && (event->code == VIBE_POD_ACTION_PAUSE || event->code == VIBE_POD_ACTION_START)) {
                panel->open = false;
                panel->pressed_button = VP_PANEL_NONE;
            }
        }
        return true;
    }
    if (event->type != RAYLIB_LITE_GAME_INPUT_POINTER) return panel->open;
    if (panel->second_down && panel->second_pointer == event->track_id) {
        if (!event->pressed) panel->second_down = false;
        return true;
    }
    if (!panel->open && !(panel->tracking && panel->pointer_id == event->track_id)) return false;
    if (panel->tracking && panel->pointer_id != event->track_id) {
        if (event->pressed) {
            panel->second_down = true;
            panel->second_pointer = event->track_id;
            panel->pressed_button = VP_PANEL_NONE;
        }
        return true;
    }
    vp_panel_button_t hit = panel->open ? vp_panel_hit(panel, event->x, event->y) : VP_PANEL_NONE;
    if (event->pressed) {
        if (!panel->tracking) {
            panel->tracking = true;
            panel->pointer_id = event->track_id;
            panel->pressed_button = panel->second_down ? VP_PANEL_NONE : hit;
        } else if (panel->pressed_button != hit) {
            panel->pressed_button = VP_PANEL_NONE;
        }
    } else if (panel->tracking) {
        vp_panel_button_t chosen = panel->pressed_button;
        panel->tracking = false;
        panel->pressed_button = VP_PANEL_NONE;
        if (chosen == hit) {
            if (hit == VP_PANEL_BACK) panel->open = false;
#if VIBE_POD_PANEL_HAS_RADIO
            if (hit == VP_PANEL_SEARCH) vibe_pod_pad_scan();
            if (hit == VP_PANEL_RECONNECT || hit == VP_PANEL_PAIR) vibe_pod_pad_connect();
#endif
        }
    }
    return true;
}

static inline void vp_panel_draw_button(Rectangle rect, const char *label, int font,
                                        Color background, Color ink)
{
    DrawRectangleRounded(rect, 0.25f, 4, background);
    DrawText(label, (int)(rect.x + (rect.width - MeasureText(label, font)) / 2),
             (int)(rect.y + (rect.height - 7 * (font / 8)) / 2), font, ink);
}

// Draw after ending any game camera/scissor, inside the existing drawing frame.
static inline void vibe_pod_gamepad_panel_draw(const vibe_pod_gamepad_panel_t *panel)
{
    if (!panel->open) return;
    const Color paper = {17, 23, 34, 255}, surface = {39, 51, 66, 255};
    const Color ink = {236, 242, 247, 255}, soft = {161, 177, 195, 255};
    const Color mint = {122, 229, 192, 255}, amber = {255, 190, 118, 255};
    int w = panel->width, h = panel->height;
    int unit = (w < h ? w : h) / 150;
    if (unit < 1) unit = 1;
    int font = unit * 8, margin = w / 16, text_x = margin + unit * 7;
    vibe_pod_pad_state_t state = vp_panel_snapshot();
    bool can_search = VIBE_POD_PANEL_HAS_RADIO && !state.connected && !state.scanning;
    vp_panel_button_t connection = vp_panel_connection_button(state);
    const char *title = "Not connected", *detail = "Put your pad in pairing mode";
    if (!VIBE_POD_PANEL_HAS_RADIO) {
#if defined(ESP_PLATFORM)
        title = "Bluetooth unavailable"; detail = "Check the app build";
#else
        title = "Game preview"; detail = "Pair on your Vibe Pod";
#endif
    } else if (state.connected) {
        title = "Connected"; detail = state.candidate;
    } else if (state.scanning && state.connecting) {
        title = "Search queued"; detail = "Finishing connection attempt";
    } else if (state.scanning) {
        title = "Searching"; detail = "Keep your pad nearby";
    } else if (state.connecting) {
        title = "Connecting"; detail = state.candidate;
    } else if (state.failed) {
        title = "Try again"; detail = state.has_candidate ? state.candidate : "Wake your pad and retry";
    } else if (state.has_candidate) {
        title = "Controller found"; detail = state.candidate;
    } else if (state.scan_finished) {
        title = "No controller found"; detail = "Check pairing mode";
    } else if (state.has_saved) {
        title = "Controller saved"; detail = "Wake your pad to reconnect";
    }
    DrawRectangle(0, 0, w, h, paper);
    DrawText("Gamepad", margin, h / 12, font + 8, ink);
    vp_panel_draw_button(vp_panel_rect(panel, VP_PANEL_BACK), "Back", font,
                         panel->pressed_button == VP_PANEL_BACK ? mint : surface,
                         panel->pressed_button == VP_PANEL_BACK ? paper : ink);
    DrawRectangle(margin, h / 5, w - 2 * margin, unit, surface);
    DrawCircle(margin + unit * 2, h * 31 / 100 + 3 * unit, unit * 2,
               state.connected ? mint : state.failed ? amber : soft);
    DrawText(title, text_x, h * 31 / 100, font, ink);
    // The pinned renderer's font is fixed-width. Clip long Bluetooth display names.
    int detail_font = unit > 1 ? font - 8 : 8;
    char line[48];
    size_t limit = (size_t)((w - margin - text_x) / (6 * (detail_font / 8)));
    if (limit >= sizeof(line)) limit = sizeof(line) - 1;
    size_t n = strlen(detail);
    if (n > limit) n = limit;
    memcpy(line, detail, n);
    if (detail[n] && n >= 3) memcpy(line + n - 3, "...", 3);
    line[n] = 0;
    DrawText(line, text_x, h * 41 / 100, detail_font, soft);
    if (state.connected) return;
    vp_panel_draw_button(vp_panel_rect(panel, VP_PANEL_SEARCH), "Search nearby", font,
                         can_search ? (panel->pressed_button == VP_PANEL_SEARCH ? ink : mint) : surface,
                         can_search ? paper : soft);
    if (connection != VP_PANEL_NONE) {
        vp_panel_draw_button(vp_panel_rect(panel, connection),
                             connection == VP_PANEL_PAIR ? "Pair controller" : "Reconnect", font,
                             panel->pressed_button == connection ? mint : surface,
                             panel->pressed_button == connection ? paper : can_search && !state.connecting ? ink : soft);
    }
}
