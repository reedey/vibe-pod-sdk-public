#include "vibe_pod_gamepad_panel.h"
#include <assert.h>

static vibe_pod_pad_state_t radio;
static unsigned searches, connections;
vibe_pod_pad_state_t vibe_pod_pad_state(void) { return radio; }
void vibe_pod_pad_scan(void) { searches++; radio.scanning = true; }
void vibe_pod_pad_connect(void) { connections++; radio.connecting = true; }

static bool point(vibe_pod_gamepad_panel_t *p, int id, int x, int y, bool down)
{
    raylib_lite_game_input_v1_t event = {.type=RAYLIB_LITE_GAME_INPUT_POINTER,
        .track_id=id, .x=x, .y=y, .pressed=down};
    return vibe_pod_gamepad_panel_input(p, &event);
}

static bool action(vibe_pod_gamepad_panel_t *p, int code, bool down)
{
    raylib_lite_game_input_v1_t event = {.type=RAYLIB_LITE_GAME_INPUT_ACTION,
        .code=code, .pressed=down};
    return vibe_pod_gamepad_panel_input(p, &event);
}

static void tap(vibe_pod_gamepad_panel_t *p, int x, int y)
{
    assert(point(p, 9, x, y, true));
    assert(point(p, 9, x, y, false));
}

int main(void)
{
    vibe_pod_gamepad_panel_t p = {0};
    assert(!action(&p, VIBE_POD_ACTION_PRIMARY, true));
    vibe_pod_gamepad_panel_open(&p, 460, 460);
    assert(p.open);
    assert(action(&p, VIBE_POD_ACTION_PAUSE, false) && p.open);
    tap(&p, 230, 375); // no saved controller and no candidate
    assert(connections == 0);
    assert(point(&p, 9, 230, 285, true));
    assert(point(&p, 9, 10, 285, true));
    assert(point(&p, 9, 230, 285, false));
    assert(searches == 0);
    assert(point(&p, 9, 230, 285, true));
    assert(point(&p, 10, 20, 20, true));
    assert(point(&p, 9, 230, 285, false));
    assert(point(&p, 10, 230, 285, true));
    assert(point(&p, 10, 230, 285, false));
    assert(searches == 0);
    assert(point(&p, 9, 230, 285, true));
    assert(point(&p, 10, 230, 285, true));
    assert(point(&p, 10, 230, 285, false));
    assert(point(&p, 9, 230, 285, false));
    assert(searches == 0);
    radio.connecting = true; // An automatic reconnect is already in progress.
    tap(&p, 230, 285);
    tap(&p, 230, 285);
    assert(searches == VIBE_POD_PANEL_HAS_RADIO);
    radio = (vibe_pod_pad_state_t){.has_saved=true};
    assert(point(&p, 9, 230, 375, true));
    radio.has_candidate = true; // the action changed between press and release
    assert(point(&p, 9, 230, 375, false));
    assert(connections == 0);
    tap(&p, 230, 375);
    assert(connections == VIBE_POD_PANEL_HAS_RADIO);
    radio = (vibe_pod_pad_state_t){.has_saved=true, .failed=true};
    tap(&p, 230, 375);
    assert(connections == 2 * VIBE_POD_PANEL_HAS_RADIO);
    radio.connected = true;
    tap(&p, 230, 285);
    tap(&p, 230, 375);
    assert(searches == VIBE_POD_PANEL_HAS_RADIO && connections == 2 * VIBE_POD_PANEL_HAS_RADIO);
    assert(action(&p, VIBE_POD_ACTION_PRIMARY, true));
    tap(&p, 360, 55);
    assert(!p.open && action(&p, VIBE_POD_ACTION_PRIMARY, false));
    assert(!action(&p, VIBE_POD_ACTION_PRIMARY, true));
    vibe_pod_gamepad_panel_open(&p, 240, 240);
    tap(&p, 180, 24);
    assert(!p.open);
    vibe_pod_gamepad_panel_open(&p, 320, 240);
    assert(point(&p, 20, 160, 150, true));
    assert(action(&p, VIBE_POD_ACTION_START, true));
    assert(action(&p, VIBE_POD_ACTION_START, false) && !p.open);
    assert(point(&p, 20, 160, 150, false)); // a key closed the panel during a touch
    vibe_pod_gamepad_panel_open(&p, 320, 240);
    raylib_lite_game_input_v1_t reset = {.type=RAYLIB_LITE_GAME_INPUT_CONTROL,
        .code=RAYLIB_LITE_GAME_CONTROL_RESET};
    assert(!vibe_pod_gamepad_panel_input(&p, &reset) && !p.open && !p.tracking);
    return 0;
}
