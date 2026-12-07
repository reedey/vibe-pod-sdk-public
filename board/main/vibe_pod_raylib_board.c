#include "vibe_pod_raylib_board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "raylib_lite_game_app.h"
#include "raylib_lite_raylib.h"
#include "raylib_lite_rgb565.h"
#include "vibe_pod_entry.h"
#include "vibe_pod_image_ops.h"
#include "vibe_pod_power.h"
#include "vibe_pod_gamepad.h"
#ifdef VIBEPOD_GAME_USES_IMU
#include "vibe_pod_board.h"
#endif
#ifdef VIBEPOD_IRIS
#include "raylib_lite_native_services.h"
#endif

enum { SCREEN = 460, STRIPE_LINES = 20, SAMPLE_FRAMES = 120, FRAME_ALIGNMENT = 128 };
enum { TOUCH_POINTS = 2, TOUCH_IDS = 16, TOUCH_BYTES = 6, TOUCH_LOCAL_TRACK_BASE = 256 };
typedef struct {
    int x, y;
} touch_position_t;

enum { PPA_FRAME_BYTES = (SCREEN * SCREEN * 2 + FRAME_ALIGNMENT - 1) & ~(FRAME_ALIGNMENT - 1) };
#ifndef VIBEPOD_PRESENT_FILTER
#define VIBEPOD_PRESENT_FILTER 0
#endif
#ifndef VIBEPOD_PRESENT_ROTATION
#define VIBEPOD_PRESENT_ROTATION 0
#endif
#ifndef VIBEPOD_PRESENT_ACCELERATOR
#define VIBEPOD_PRESENT_ACCELERATOR 0
#endif

typedef struct {
    esp_lcd_panel_handle_t panel;
    SemaphoreHandle_t dma_done;
    i2c_master_dev_handle_t touch;
    uint16_t *stripe;
    uint16_t *pixels;
    vibe_pod_image_ops_t *image_ops;
    uint16_t *scaled;
    size_t pixels_capacity;
    bool ppa_suppressed;
    bool panel_on;
    bool panel_transfer_pending;
    bool touch_wait_for_release;
    bool entry_frame_visible;
#ifdef VIBEPOD_IRIS
    uint16_t *latest;
    SemaphoreHandle_t frame_lock;
    bool latest_valid;
    raylib_lite_input_queue_t queue;
    raylib_lite_input_event_t events[32];
    portMUX_TYPE input_lock;
    raylib_lite_game_input_v1_t remote_contact;
#endif
    uint16_t columns[SCREEN];
    const raylib_lite_game_module_v1_t *game;
    void *game_state;
    uint16_t touch_mask;
    uint8_t pad_actions;
    touch_position_t touch_positions[TOUCH_IDS];
    uint32_t display_frames;
    uint32_t sample_frames;
    uint64_t render_us, copy_us, panel_us;
    int64_t interval_us;
} vibe_pod_raylib_board_t;

static raylib_lite_result_t video_info(void *context, raylib_lite_video_info_t *info)
{
    const vibe_pod_raylib_board_t *board = context;
    const uint16_t width = board->game->descriptor.width;
    *info = (raylib_lite_video_info_t){width, board->game->descriptor.height, width, RAYLIB_LITE_PIXEL_RGB565_NATIVE};
    return RAYLIB_LITE_OK;
}

static raylib_lite_result_t acquire(void *context, raylib_lite_frame_t *frame)
{
    const vibe_pod_raylib_board_t *board = context;
    const uint16_t width = board->game->descriptor.width;
    *frame = (raylib_lite_frame_t){board->pixels, width, board->game->descriptor.height, width, 1};
    return RAYLIB_LITE_OK;
}

static bool scale_for_panel(vibe_pod_raylib_board_t *board, const raylib_lite_frame_t *frame)
{
    if (!board->image_ops) return false;
    const vibe_pod_image_surface_t source = {
        .pixels = frame->pixels, .width = frame->width, .height = frame->height,
        .stride_pixels = frame->stride_pixels, .capacity_bytes = board->pixels_capacity,
    };
    vibe_pod_image_surface_t destination = {
        .pixels = board->scaled, .width = SCREEN, .height = SCREEN,
        .stride_pixels = SCREEN, .capacity_bytes = PPA_FRAME_BYTES,
    };
    // Measured 460-panel profiles. A plain native frame and nearest scaling
    // bypass this path; neither benefits from adding a hardware transform.
    const bool measured_scale = VIBEPOD_PRESENT_FILTER && !VIBEPOD_PRESENT_ROTATION &&
                                frame->width == SCREEN / 2 && frame->height == SCREEN / 2;
    const bool measured_rotation = VIBEPOD_PRESENT_ROTATION == 90 &&
                                   frame->width == SCREEN && frame->height == SCREEN;
    const bool hardware = VIBEPOD_PRESENT_ACCELERATOR == 0 && !board->ppa_suppressed &&
                          (measured_scale || measured_rotation);
    const vibe_pod_image_transform_t config = {
        .filter = VIBEPOD_PRESENT_FILTER ? VIBE_POD_IMAGE_BILINEAR : VIBE_POD_IMAGE_NEAREST,
        .rotation = (vibe_pod_image_rotation_t)VIBEPOD_PRESENT_ROTATION,
        .policy = hardware ? VIBE_POD_IMAGE_PPA : VIBE_POD_IMAGE_CPU,
    };
    const int64_t started = esp_timer_get_time();
    const esp_err_t error = vibe_pod_image_transform_ex(board->image_ops, &source, &destination, &config,
        measured_scale ? VIBE_POD_IMAGE_MAX_CHANNEL_ERROR_1 : VIBE_POD_IMAGE_EXACT);
    board->copy_us += esp_timer_get_time() - started;
    if (error == ESP_OK) {
        vibe_pod_image_stats_t stats = {0};
        (void)vibe_pod_image_ops_get_stats(board->image_ops, &stats);
        if (hardware && stats.last_backend != VIBE_POD_IMAGE_BACKEND_PPA) board->ppa_suppressed = true;
        if (!board->display_frames)
            printf("VIBE PRESENT transform backend=%s source=%ux%u filter=%u rotation=%u\n",
                   stats.last_backend == VIBE_POD_IMAGE_BACKEND_PPA ? "ppa" : "cpu",
                   frame->width, frame->height, (unsigned)VIBEPOD_PRESENT_FILTER,
                   (unsigned)VIBEPOD_PRESENT_ROTATION);
        return true;
    }
    printf("VIBE PRESENT transform error: %s\n", esp_err_to_name(error));
    return false;
}

static bool wait_for_panel_transfer(vibe_pod_raylib_board_t *board)
{
    if (!board->panel_transfer_pending) return true;
    if (!xSemaphoreTake(board->dma_done, pdMS_TO_TICKS(500))) return false;
    board->panel_transfer_pending = false;
    return true;
}

static raylib_lite_result_t present(void *context, raylib_lite_frame_t *frame)
{
    vibe_pod_raylib_board_t *board = context;
    if (!board->panel_on) return RAYLIB_LITE_OK;
    if (!wait_for_panel_transfer(board)) return RAYLIB_LITE_PLATFORM_ERROR;
    const uint16_t *panel_pixels = NULL;
    if (!board->display_frames && !board->image_ops)
        printf("VIBE PRESENT %s source=%ux%u no_extra_ppa=1\n",
               frame->width == SCREEN && frame->height == SCREEN ? "native_direct" : "nearest_fused_cpu",
               frame->width, frame->height);
    if (scale_for_panel(board, frame)) panel_pixels = board->scaled;
    else if (board->image_ops) return RAYLIB_LITE_PLATFORM_ERROR;
    for (int y = 0; y < SCREEN; y += STRIPE_LINES) {
        const int64_t start = esp_timer_get_time();
        for (int row = 0; row < STRIPE_LINES; ++row) {
            const size_t source_y = (y + row) * frame->height / SCREEN;
            uint16_t *dst = board->stripe + row * SCREEN;
            if (panel_pixels) {
                const uint16_t *src = panel_pixels + (y + row) * SCREEN;
                for (int x = 0; x < SCREEN; ++x) dst[x] = __builtin_bswap16(src[x]);
            } else {
                const uint16_t *src = frame->pixels + source_y * frame->stride_pixels;
                for (int x = 0; x < SCREEN; ++x) dst[x] = __builtin_bswap16(src[board->columns[x]]);
            }
        }
        const int64_t copied = esp_timer_get_time();
        board->copy_us += copied - start;
        if (esp_lcd_panel_draw_bitmap(board->panel, 0, y, SCREEN, y + STRIPE_LINES, board->stripe) != ESP_OK)
            return RAYLIB_LITE_PLATFORM_ERROR;
        board->panel_transfer_pending = true;
        if (!wait_for_panel_transfer(board)) return RAYLIB_LITE_PLATFORM_ERROR;
        board->panel_us += esp_timer_get_time() - copied;
    }
    ++board->display_frames;
    if (board->display_frames == 1) {
        printf("VIBE_APP_FIRST_FRAME boot_ms=%lld\n", (long long)(esp_timer_get_time() / 1000));
    }
#ifdef VIBEPOD_IRIS
    xSemaphoreTake(board->frame_lock, portMAX_DELAY);
    uint16_t *previous = board->latest;
    board->latest = board->pixels;
    board->pixels = previous;
    board->latest_valid = true;
    xSemaphoreGive(board->frame_lock);
#endif
    return RAYLIB_LITE_OK;
}

static void discard(void *context, raylib_lite_frame_t *frame) {}

static raylib_lite_result_t flush(void *context, uint32_t timeout_ms)
{
    return RAYLIB_LITE_OK;
}

static uint64_t clock_now(void *context)
{
    return esp_timer_get_time();
}

static void clock_sleep(void *context, uint64_t us)
{
    if (us) vTaskDelay((us + portTICK_PERIOD_MS * 1000 - 1) / (portTICK_PERIOD_MS * 1000));
}

static raylib_lite_result_t start(void *context)
{
    vibe_pod_raylib_board_t *board = context;
    return board->game->initialize(board->game_state, NULL) == 0 ? RAYLIB_LITE_OK : RAYLIB_LITE_PLATFORM_ERROR;
}

static raylib_lite_result_t ready(void *context)
{
    vibe_pod_raylib_board_t *board = context;
#ifdef VIBEPOD_IRIS
    raylib_lite_result_t result = raylib_lite_native_services_get()->first_present();
    if (result != RAYLIB_LITE_OK) return result;
#endif
    vibe_pod_pad_resume();
    printf("VIBE APP READY %s logical=%ux%u panel=460x460 qspi_mhz=80 dma_frames=%lu\n",
           board->game->descriptor.game_id, board->game->descriptor.width, board->game->descriptor.height,
           (unsigned long)board->display_frames);
    return RAYLIB_LITE_OK;
}

#ifdef VIBEPOD_IRIS
static raylib_lite_result_t copy_latest(void *context, uint16_t *dst, size_t capacity)
{
    vibe_pod_raylib_board_t *board = context;
    const size_t count = (size_t)board->game->descriptor.width * board->game->descriptor.height;
    if (!dst || capacity < count) return RAYLIB_LITE_INVALID_ARGUMENT;
    if (xSemaphoreTake(board->frame_lock, 0) != pdTRUE) return RAYLIB_LITE_BUSY;
    const bool valid = board->latest_valid;
    if (valid) memcpy(dst, board->latest, count * sizeof(*dst));
    xSemaphoreGive(board->frame_lock);
    return valid ? RAYLIB_LITE_OK : RAYLIB_LITE_NOT_READY;
}

static void input_lock(void *context) { portENTER_CRITICAL((portMUX_TYPE *)context); }
static void input_unlock(void *context) { portEXIT_CRITICAL((portMUX_TYPE *)context); }

static void iris_input(void *context, const raylib_lite_input_event_t *input)
{
    vibe_pod_raylib_board_t *board = context;
    if (input->type != RAYLIB_LITE_INPUT_POINTER && input->type != RAYLIB_LITE_INPUT_TOUCH) return;
    if (!board->panel_on || !vibe_pod_power_screen_on_requested() || vibe_pod_entry_pending()) return;
    board->remote_contact = (raylib_lite_game_input_v1_t){
        .type = RAYLIB_LITE_GAME_INPUT_POINTER, .pressed = input->pressed,
        .x = input->x, .y = input->y, .track_id = input->value,
    };
    board->game->input(board->game_state, &board->remote_contact);
}
#endif

static void touch_event(vibe_pod_raylib_board_t *board, unsigned id, touch_position_t pt, bool pressed)
{
    const raylib_lite_game_input_v1_t event = {
        .type = RAYLIB_LITE_GAME_INPUT_POINTER, .pressed = pressed,
        .x = pt.x, .y = pt.y, .track_id = TOUCH_LOCAL_TRACK_BASE + (int)id,
    };
    board->game->input(board->game_state, &event);
}

static bool sync_screen(vibe_pod_raylib_board_t *board)
{
    const bool wanted = vibe_pod_power_screen_on_requested();
    if (board->panel_on == wanted) return wanted;
    // The display owner waits for the current DMA window before sending a panel command.
    if (!wait_for_panel_transfer(board)) return false;
    if (esp_lcd_panel_disp_on_off(board->panel, wanted) != ESP_OK) return false;
    board->panel_on = wanted;
    vibe_pod_power_screen_applied(wanted);
    if (!wanted) {
        for (unsigned id = 0; id < TOUCH_IDS; ++id)
            if (board->touch_mask & (1u << id)) touch_event(board, id, board->touch_positions[id], false);
        board->touch_mask = 0;
        board->touch_wait_for_release = true;
#ifdef VIBEPOD_IRIS
        if (board->remote_contact.pressed) {
            board->remote_contact.pressed = false;
            board->game->input(board->game_state, &board->remote_contact);
        }
#endif
        board->sample_frames = 0;
        board->interval_us = 0;
        board->render_us = board->copy_us = board->panel_us = 0;
    }
    return wanted;
}

static void read_touch(vibe_pod_raylib_board_t *board)
{
    const uint8_t points_reg = 0x02;
    uint8_t packet[1 + TOUCH_POINTS * TOUCH_BYTES];
    if (i2c_master_transmit_receive(board->touch, &points_reg, 1, packet, sizeof(packet), 8) != ESP_OK)
        return;

    // Confirmed on the Vibe Pod CST820 module: one count byte, then two
    // six-byte contacts. Each contact stores its ID in the high Y nibble.
    const unsigned count = packet[0] & 0xf;
    if (count > TOUCH_POINTS) return;
    if (board->touch_wait_for_release) {
        if (!count) board->touch_wait_for_release = false;
        return;
    }
    uint16_t present = 0;
    touch_position_t contacts[TOUCH_IDS];
    for (unsigned index = 0; index < count; ++index) {
        const uint8_t *point = packet + 1 + index * TOUCH_BYTES;
        const unsigned event = point[0] >> 6;
        if (event == 1 || event == 3) continue;
        int panel_x = ((point[0] & 0xf) << 8) | point[1];
        int panel_y = ((point[2] & 0xf) << 8) | point[3];
        if (panel_x >= SCREEN || panel_y >= SCREEN) continue;
        const int original_x = panel_x;
        if (VIBEPOD_PRESENT_ROTATION == 90) { panel_x = panel_y; panel_y = SCREEN - 1 - original_x; }
        else if (VIBEPOD_PRESENT_ROTATION == 180) { panel_x = SCREEN - 1 - panel_x; panel_y = SCREEN - 1 - panel_y; }
        else if (VIBEPOD_PRESENT_ROTATION == 270) { panel_x = SCREEN - 1 - panel_y; panel_y = original_x; }
        const unsigned id = point[2] >> 4;
        present |= 1u << id;
        contacts[id] = (touch_position_t){
            panel_x * board->game->descriptor.width / SCREEN,
            panel_y * board->game->descriptor.height / SCREEN,
        };
    }

    // Release disappearing IDs first so the surviving finger can continue
    // cleanly even if the controller moves it into the first record.
    for (unsigned id = 0; id < TOUCH_IDS; ++id) {
        const unsigned mask = 1u << id;
        if ((board->touch_mask & mask) && !(present & mask)) {
            touch_event(board, id, board->touch_positions[id], false);
            printf("FP SKY TOUCH up id=%u\n", id);
        }
    }
    // Announce new contacts before moving existing ones in the same frame.
    for (unsigned id = 0; id < TOUCH_IDS; ++id) {
        const unsigned mask = 1u << id;
        if ((present & mask) && !(board->touch_mask & mask)) {
            touch_event(board, id, contacts[id], true);
            printf("FP SKY TOUCH down id=%u %d %d\n", id, contacts[id].x, contacts[id].y);
        }
    }
    for (unsigned id = 0; id < TOUCH_IDS; ++id) {
        const unsigned mask = 1u << id;
        if (!(present & mask)) continue;
        const touch_position_t pt = contacts[id], previous = board->touch_positions[id];
        if ((board->touch_mask & mask) && (pt.x != previous.x || pt.y != previous.y))
            touch_event(board, id, pt, true);
        board->touch_positions[id] = pt;
    }
    board->touch_mask = present;
}

static void update(void *context)
{
    vibe_pod_raylib_board_t *board = context;
    const bool lit = sync_screen(board);
    if (vibe_pod_entry_pending()) return;
    if (lit) read_touch(board);
    uint8_t actions = vibe_pod_pad_state().actions;
    for (unsigned i = 0; i < VIBE_POD_ACTION_COUNT; ++i) {
        uint8_t mask = 1u << i;
        if ((actions ^ board->pad_actions) & mask) {
            raylib_lite_game_input_v1_t event = {.type = RAYLIB_LITE_GAME_INPUT_ACTION,
                .code = i, .pressed = (actions & mask) != 0};
            board->game->input(board->game_state, &event);
        }
    }
    board->pad_actions = actions;
#ifdef VIBEPOD_GAME_USES_IMU
    vibe_pod_motion_t motion;
    if (vibe_pod_tilt_read(&motion) == ESP_OK) {
        const raylib_lite_game_input_v1_t tilt = {
            .type = RAYLIB_LITE_GAME_INPUT_IMU,
            .value_x = motion.acceleration_g[0],
            .value_y = motion.acceleration_g[1],
            .value_z = motion.acceleration_g[2],
        };
        board->game->input(board->game_state, &tilt);
    }
#endif
    board->game->update(board->game_state);
}

static void draw_vibe_mode_entry(vibe_pod_raylib_board_t *board)
{
    if (board->entry_frame_visible) return;

    const int width = board->game->descriptor.width;
    const int height = board->game->descriptor.height;
    const int side = width < height ? width : height;
    const char *label = "Entering Vibe Mode";
    int font_size = side / 24 + 1;
    if (font_size > 20) font_size = 20;
    if (font_size < 8) font_size = 8;
    while (font_size > 8 && MeasureText(label, font_size) > width - 12) --font_size;

    const uint32_t before = board->display_frames;
    BeginDrawing();
    ClearBackground((Color){10, 22, 25, 255});
    if (MeasureText(label, font_size) > width - 12) {
        const char *line1 = "Entering";
        const char *line2 = "Vibe Mode";
        DrawText(line1, (width - MeasureText(line1, font_size)) / 2,
                 height / 2 - font_size - 2, font_size, RAYWHITE);
        DrawText(line2, (width - MeasureText(line2, font_size)) / 2,
                 height / 2 + 2, font_size, RAYWHITE);
    } else {
        DrawText(label, (width - MeasureText(label, font_size)) / 2,
                 (height - font_size) / 2, font_size, RAYWHITE);
    }
    EndDrawing();
    if (board->display_frames != before) {
        board->entry_frame_visible = true;
        vibe_pod_entry_frame_presented();
    }
}

static void render(void *context)
{
    vibe_pod_raylib_board_t *board = context;
    // Always submit the first frame so Iris can validate the application.
    if (board->display_frames && !sync_screen(board)) return;
    if (vibe_pod_entry_pending()) {
        draw_vibe_mode_entry(board);
        return;
    }
    board->entry_frame_visible = false;
    const uint64_t present_before = board->panel_us + board->copy_us;
    const int64_t start_us = esp_timer_get_time();
    if (board->game->render(board->game_state) != 0) return;
    const int64_t finish = esp_timer_get_time();
    board->render_us += finish - start_us - (board->panel_us + board->copy_us - present_before);
    if (++board->sample_frames != SAMPLE_FRAMES) return;
    if (board->interval_us) {
        char state[192];
        board->game->state_json(board->game_state, state, sizeof(state));
        printf("FP SKY PERF n=%d render_us=%llu convert_us=%llu dma_us=%llu elapsed_us=%lld %s\n",
               SAMPLE_FRAMES, (unsigned long long)(board->render_us / SAMPLE_FRAMES),
               (unsigned long long)(board->copy_us / SAMPLE_FRAMES),
               (unsigned long long)(board->panel_us / SAMPLE_FRAMES),
               (long long)(finish - board->interval_us), state);
    }
    board->interval_us = finish;
    board->sample_frames = 0;
    board->render_us = board->copy_us = board->panel_us = 0;
}

static void stop(void *context)
{
    vibe_pod_raylib_board_t *board = context;
    board->game->shutdown(board->game_state);
}

static void test_fill(uint16_t *pixels)
{
    enum { WIDTH = 480, ROWS = 128, PIXELS = WIDTH * ROWS, REPEATS = 48 };
    uint64_t scalar = 0, pie = 0;
    for (unsigned i = 0; i < REPEATS; ++i) {
        const uint16_t color = (i & 1) ? 0x29e6 : 0xf927;
        int64_t started = esp_timer_get_time();
        for (unsigned n = 0; n < PIXELS; ++n) pixels[n] = color;
        __asm__ volatile("" : : "r"(pixels) : "memory");
        scalar += esp_timer_get_time() - started;
        started = esp_timer_get_time();
        for (unsigned y = 0; y < ROWS; ++y) raylib_lite_rgb565_fill(pixels + y * WIDTH, color ^ 0xffff, WIDTH);
        pie += esp_timer_get_time() - started;
        for (unsigned n = 0; n < PIXELS; ++n) {
            if (pixels[n] != (uint16_t)(color ^ 0xffff)) { printf("FP SKY FILL_ERROR\n"); return; }
        }
    }
    printf("FP SKY FILL psram_pixels=%u n=%u scalar_us=%llu pie_us=%llu pixel_check=ok\n",
           PIXELS, REPEATS, (unsigned long long)(scalar / REPEATS), (unsigned long long)(pie / REPEATS));
}

esp_err_t vibe_pod_raylib_run(esp_lcd_panel_handle_t panel, SemaphoreHandle_t dma_done,
                              uint16_t *stripe, i2c_master_dev_handle_t touch,
                              const raylib_lite_game_module_v1_t *game)
{
    if (!game || game->descriptor.abi_version != RAYLIB_LITE_GAME_MODULE_ABI_V1 || !game->state_size ||
        !game->descriptor.width || !game->descriptor.height || !game->descriptor.tick_hz ||
        !game->initialize || !game->input || !game->update || !game->render ||
        !game->shutdown || !game->state_json) return ESP_ERR_INVALID_ARG;
    vibe_pod_raylib_board_t board = {.panel = panel, .dma_done = dma_done, .stripe = stripe, .touch = touch,
                         .panel_on = true, .game = game};
    const unsigned width = board.game->descriptor.width, height = board.game->descriptor.height;
    board.pixels_capacity = ((size_t)width * height * sizeof(uint16_t) + FRAME_ALIGNMENT - 1) & ~(size_t)(FRAME_ALIGNMENT - 1);
    board.pixels = heap_caps_aligned_alloc(FRAME_ALIGNMENT, board.pixels_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    board.game_state = calloc(1, board.game->state_size);
    if (!board.pixels || !board.game_state) {
        printf("FP SKY ERROR framebuffer or game-state allocation failed\n");
        free(board.pixels);
        free(board.game_state);
        return ESP_ERR_NO_MEM;
    }
    for (unsigned x = 0; x < SCREEN; ++x) board.columns[x] = x * width / SCREEN;
    if (width == 480 && height == 480) test_fill(board.pixels);
    if (VIBEPOD_PRESENT_ROTATION || (VIBEPOD_PRESENT_FILTER && (width != SCREEN || height != SCREEN))) {
        board.scaled = heap_caps_aligned_alloc(FRAME_ALIGNMENT, PPA_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!board.scaled || vibe_pod_image_ops_create(&board.image_ops) != ESP_OK) {
            free(board.scaled);
            free(board.game_state);
            free(board.pixels);
            return ESP_ERR_NO_MEM;
        }
    }
    const raylib_lite_game_app_t app = {
        .tag = board.game->descriptor.game_id, .window_title = board.game->descriptor.title,
        .logic_hz = board.game->descriptor.tick_hz, .target_fps = 60,
        .platform = {
            .video = {.context = &board, .get_info = video_info, .acquire = acquire, .present = present,
                      .discard = discard, .flush = flush,
#ifdef VIBEPOD_IRIS
                      .copy_latest = copy_latest,
#endif
            },
            .clock = {.monotonic_us = clock_now, .sleep_for_us = clock_sleep},
        },
        .user = &board, .on_start = start, .on_first_present = ready,
        .on_update = update, .on_render = render, .on_stop = stop,
#ifdef VIBEPOD_IRIS
        .input = &board.queue, .on_event = iris_input,
#endif
    };
#ifdef VIBEPOD_IRIS
    board.latest = heap_caps_aligned_alloc(FRAME_ALIGNMENT, board.pixels_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    board.frame_lock = xSemaphoreCreateMutex();
    portMUX_INITIALIZE(&board.input_lock);
    const raylib_lite_input_sync_t sync = {.context = &board.input_lock, .lock = input_lock, .unlock = input_unlock};
    const raylib_lite_native_services_t *iris = raylib_lite_native_services_get();
    raylib_lite_result_t result = RAYLIB_LITE_NO_MEMORY;
    if (board.latest && board.frame_lock) {
        result = raylib_lite_input_queue_init(&board.queue, board.events, sizeof(board.events) / sizeof(board.events[0]), &sync);
        if (result == RAYLIB_LITE_OK) result = iris->boot();
        if (result == RAYLIB_LITE_OK) {
#ifdef VIBEPOD_RAYLIB_BOOT_DIAGNOSTIC
            vibe_pod_raylib_boot_diagnostic(panel, dma_done, stripe);
#endif
            result = iris->attach(app.platform.video, &board.queue);
            if (result == RAYLIB_LITE_OK) {
                result = raylib_lite_game_app_run(&app);
                if (iris->detach() != RAYLIB_LITE_OK) abort();
            }
        }
    }
#else
    const raylib_lite_result_t result = raylib_lite_game_app_run(&app);
#endif
    if (board.image_ops) {
        const esp_err_t destroyed = vibe_pod_image_ops_destroy(board.image_ops);
        if (destroyed != ESP_OK) {
            // Retain the helper and its buffers while a failed unregister may
            // still own them. Recovery can restart the application safely.
            printf("VIBE PRESENT cleanup stopped: %s\n", esp_err_to_name(destroyed));
            for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
#ifdef VIBEPOD_IRIS
    free(board.latest);
    if (board.frame_lock) vSemaphoreDelete(board.frame_lock);
#endif
    free(board.scaled);
    free(board.pixels);
    free(board.game_state);
    printf("VIBE APP EXIT %d\n", result);
    return result == RAYLIB_LITE_OK ? ESP_OK : ESP_FAIL;
}
