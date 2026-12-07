// Minimal game-module fixture for the SDK panel, built unchanged on Host, Web and S31.
#include "raylib_lite_game_module_contract.h"
#include "vibe_pod_gamepad_panel.h"
#include <stdio.h>

enum { SIZE = 460 };
static const Rectangle start_button = {72, 156, 316, 72};
static const Rectangle connect_button = {72, 248, 316, 72};
static const Rectangle ingame_button = {24, 24, 190, 68};
typedef enum { NO_BUTTON, START_GAME, OPEN_GAMEPAD } menu_button_t;

typedef struct {
    vibe_pod_gamepad_panel_t panel;
    bool playing, moving, menu_down;
    menu_button_t pressed_button;
    int32_t menu_pointer;
    unsigned steps, jumps;
} game_t;

static int initialize(void *memory, const char *assets)
{
    (void)assets;
    game_t *game = memory;
    *game = (game_t){0};
#ifndef RAYLIB_LITE_GAME_NATIVE
    InitWindow(SIZE, SIZE, "Gamepad panel");
    SetTargetFPS(30);
#endif
    return 0;
}

static menu_button_t button_at(const game_t *game, Vector2 point)
{
    if (!game->playing && CheckCollisionPointRec(point, start_button)) return START_GAME;
    if (CheckCollisionPointRec(point, game->playing ? ingame_button : connect_button)) return OPEN_GAMEPAD;
    return NO_BUTTON;
}

static void input(void *memory, const raylib_lite_game_input_v1_t *event)
{
    game_t *game = memory;
    if (vibe_pod_gamepad_panel_input(&game->panel, event)) return;
    if (event->type == RAYLIB_LITE_GAME_INPUT_POINTER) {
        Vector2 point = {(float)event->x, (float)event->y};
        menu_button_t hit = button_at(game, point);
        if (event->pressed && !game->menu_down) {
            game->menu_down = true;
            game->menu_pointer = event->track_id;
            game->pressed_button = hit;
        } else if (game->menu_down && event->track_id == game->menu_pointer) {
            if (hit != game->pressed_button) game->pressed_button = NO_BUTTON;
            if (!event->pressed) {
                game->menu_down = false;
                if (game->pressed_button == START_GAME) game->playing = true;
                if (game->pressed_button == OPEN_GAMEPAD) {
                    game->moving = false;
                    vibe_pod_gamepad_panel_open(&game->panel, SIZE, SIZE);
                }
            }
        }
    } else if (event->type == RAYLIB_LITE_GAME_INPUT_ACTION) {
        if (!game->playing) {
            if (event->code == VIBE_POD_ACTION_START && event->pressed) game->playing = true;
            return;
        }
        if (event->code == VIBE_POD_ACTION_RIGHT) game->moving = event->pressed;
        if (event->code == VIBE_POD_ACTION_PRIMARY && event->pressed) game->jumps++;
    }
}

static void update(void *memory)
{
    game_t *game = memory;
    if (game->playing && !game->panel.open && game->moving) game->steps++;
}

static int render(void *memory)
{
    game_t *game = memory;
    BeginDrawing();
    if (game->panel.open) {
        vibe_pod_gamepad_panel_draw(&game->panel);
    } else if (!game->playing) {
        const Color ink = {14, 25, 31, 255}, mint = {92, 200, 172, 255};
        const Color light = {228, 239, 246, 255}, surface = {39, 52, 69, 255};
        ClearBackground((Color){20, 30, 45, 255});
        DrawText("Gamepad demo", 72, 77, 32, light);
        DrawRectangleRounded(start_button, 0.25f, 4, mint);
        DrawText("Start game", 100, 180, 24, ink);
        DrawRectangleRounded(connect_button, 0.25f, 4, surface);
        DrawText("Gamepad", 100, 272, 24, light);
    } else {
        ClearBackground((Color){20, 30, 45, 255});
        DrawRectangleRec(ingame_button, (Color){92, 200, 172, 255});
        DrawText("Gamepad", 44, 46, 24, (Color){14, 25, 31, 255});
        DrawCircle(56 + (game->steps % 348), 240, 14, (Color){150, 202, 247, 255});
    }
    EndDrawing();
    return 0;
}

static void shutdown(void *memory) { (void)memory; }
static uint32_t hash(const void *memory)
{
    const game_t *game = memory;
    return game->steps + 31u * game->jumps + 97u * game->panel.open + 193u * game->playing;
}

static int describe(const void *memory, char *out, size_t size)
{
    const game_t *game = memory;
    return snprintf(out, size, "{\"playing\":%s,\"panel\":%s,\"steps\":%u,\"jumps\":%u}",
                    game->playing ? "true" : "false", game->panel.open ? "true" : "false",
                    game->steps, game->jumps);
}

const raylib_lite_game_module_v1_t *raylib_lite_game_module_v1(void)
{
    static const raylib_lite_game_module_v1_t module = {
        .descriptor = {RAYLIB_LITE_GAME_MODULE_ABI, "panel-check", "Gamepad panel", SIZE, SIZE, 30, 2},
        .state_size = sizeof(game_t), .initialize = initialize, .shutdown = shutdown,
        .input = input, .update = update, .render = render, .state_hash = hash, .state_json = describe,
    };
    return &module;
}
