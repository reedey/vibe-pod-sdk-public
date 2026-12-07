#include "raylib_lite_game_module_contract.h"
#include "raylib_lite_raylib.h"

#include <stdio.h>

enum { SIZE = 460 };

typedef struct {
    int x, y;
    bool pressed;
} starter_state_t;

static int initialize(void *value, const char *assets)
{
    (void)assets;
    starter_state_t *state = value;
    *state = (starter_state_t){.x = SIZE / 2, .y = SIZE / 2};
#ifndef RAYLIB_LITE_GAME_NATIVE
    InitWindow(SIZE, SIZE, "Vibe Pod Starter");
    SetTargetFPS(30);
#endif
    return 0;
}

static void shutdown(void *value) { (void)value; }
static void update(void *value) { (void)value; }

static void input(void *value, const raylib_lite_game_input_v1_t *event)
{
    if (event->type != RAYLIB_LITE_GAME_INPUT_POINTER) return;
    starter_state_t *state = value;
    state->pressed = event->pressed;
    if (event->pressed) {
        state->x = event->x;
        state->y = event->y;
    }
}

static int render(void *value)
{
    const starter_state_t *state = value;
    BeginDrawing();
    ClearBackground((Color){18, 29, 38, 255});
    DrawCircle(state->x, state->y, state->pressed ? 32 : 20, (Color){78, 211, 166, 255});
    EndDrawing();
    return 0;
}

static uint32_t hash(const void *value)
{
    const starter_state_t *state = value;
    return (uint32_t)state->x | ((uint32_t)state->y << 10) | ((uint32_t)state->pressed << 20);
}

static int describe(const void *value, char *out, size_t capacity)
{
    const starter_state_t *state = value;
    return snprintf(out, capacity, "{\"x\":%d,\"y\":%d,\"pressed\":%s}",
                    state->x, state->y, state->pressed ? "true" : "false");
}

const raylib_lite_game_module_v1_t *raylib_lite_game_module_v1(void)
{
    static const raylib_lite_game_module_v1_t module = {
        .descriptor = {RAYLIB_LITE_GAME_MODULE_ABI, "vibepod_starter", "Vibe Pod Starter", SIZE, SIZE, 30, 1},
        .state_size = sizeof(starter_state_t), .initialize = initialize, .shutdown = shutdown,
        .input = input, .update = update, .render = render, .state_hash = hash, .state_json = describe,
    };
    return &module;
}
