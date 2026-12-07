#include <stdint.h>
#include <stdlib.h>

#include "raylib_lite_host_game.h"

static const raylib_lite_host_game_descriptor_v1_t *descriptor;
static void *game;
static uint16_t *pixels;
static char state[2048];

int vp_init(void)
{
    if (game) return 0;
    descriptor = raylib_lite_host_game_v1();
    if (descriptor->abi_version != RAYLIB_LITE_HOST_GAME_ABI_V1) return -1;
    pixels = malloc(sizeof(*pixels) * descriptor->width * descriptor->height);
    if (!pixels) return -1;
    game = raylib_lite_host_game_create_v1("/assets");
    if (game) return 0;
    free(pixels);
    pixels = NULL;
    return -1;
}

int vp_width(void) { return descriptor->width; }
int vp_height(void) { return descriptor->height; }
int vp_tick_hz(void) { return descriptor->tick_hz; }

void vp_input(int type, int code, int x, int y, int id, int pressed)
{
    raylib_lite_host_input_v1_t input = {
        .type = type, .code = code, .x = x, .y = y, .track_id = id, .pressed = pressed,
    };
    raylib_lite_host_game_input_v1(game, &input);
}

void vp_update(void)
{
    raylib_lite_host_game_update_v1(game);
}

const uint16_t *vp_render(void)
{
    if (raylib_lite_host_game_render_rgb565_v1(game, pixels, descriptor->width)) return NULL;
    return pixels;
}

const char *vp_state(void)
{
    int used = raylib_lite_host_game_state_json_v1(game, state, sizeof(state));
    if (used < 0 || (size_t)used >= sizeof(state)) return NULL;
    return state;
}
