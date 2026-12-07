#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "iris_ota_support.h"
#include "nvs.h"
#include "raylib_lite_game_module_contract.h"
#include "vibe_pod_raylib_board.h"
#include "vibe_pod_app_identity.h"
#include "vibe_pod_board.h"
#include "vibe_pod_display.h"
#include "vibe_pod_entry.h"
#include "vibe_pod_shutdown_service.h"

static const char *TAG = "vibepod_app";
void raylib_lite_register_native_assets(void);

static atomic_bool vibe_mode_entry;
static atomic_bool entry_frame_presented;

bool vibe_pod_entry_pending(void)
{
    return atomic_load(&vibe_mode_entry);
}

void vibe_pod_entry_frame_presented(void)
{
    if (vibe_pod_entry_pending() && !atomic_exchange(&entry_frame_presented, true))
        ESP_LOGI(TAG, "Vibe Mode entry page displayed");
}

static void enter_vibe_mode(void)
{
    const int64_t started = esp_timer_get_time();
    atomic_store(&entry_frame_presented, false);
    atomic_store(&vibe_mode_entry, true);
    const esp_err_t err = iris_ota_support_enter_recovery();
    if (err != ESP_OK) {
        atomic_store(&vibe_mode_entry, false);
        ESP_LOGW(TAG, "Enter Vibe Mode: %s", esp_err_to_name(err));
        return;
    }
    // Allow time for a single static frame, concurrent with boot validation.
    const int64_t frame_deadline = started + 220000;
    while (vibe_pod_power_screen_on_requested() &&
           !atomic_load(&entry_frame_presented) && esp_timer_get_time() < frame_deadline)
        vTaskDelay(1);
    // Iris keeps the earlier deadline and preserves the valid original request.
    const esp_err_t advanced = esp_iris_schedule_restart(100);
    ESP_LOGI(TAG, "Vibe Mode restart scheduled after %" PRIi64 " us: %s",
             esp_timer_get_time() - started, esp_err_to_name(advanced));
}

static void watch_vibe_mode_key(void *context)
{
    (void)context;
    const int64_t hold_us = 1000000;
    int64_t pressed_at = 0;
    for (;;) {
        vibe_pod_keys_t keys;
        if (vibe_pod_keys_read(&keys) == ESP_OK) {
            const int64_t now = esp_timer_get_time();
            if (keys.lower_pressed && pressed_at == 0) {
                pressed_at = now;
            } else if (!keys.lower_pressed && pressed_at != 0) {
                const bool held = now - pressed_at >= hold_us;
                pressed_at = 0;
                // GPIO61 is also a ROM strap. Schedule the reboot only after release.
                if (held && !vibe_pod_power_shutdown_pending() && !vibe_pod_entry_pending())
                    enter_vibe_mode();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
}

static esp_err_t remember_game_identity(const raylib_lite_game_module_v1_t *game)
{
    vibe_pod_app_identity_t identity = {
        .schema = VIBE_POD_APP_IDENTITY_SCHEMA,
        .app_id = VIBEPOD_APP_ID,
    };
    memcpy(identity.elf_sha256, esp_app_get_description()->app_elf_sha256,
           sizeof(identity.elf_sha256));
    if (game && game->descriptor.title)
        snprintf(identity.title, sizeof(identity.title), "%s", game->descriptor.title);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(VIBE_POD_APP_IDENTITY_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    vibe_pod_app_identity_t previous;
    size_t size = sizeof(previous);
    const esp_err_t read = nvs_get_blob(handle, VIBE_POD_APP_IDENTITY_KEY, &previous, &size);
    if (read != ESP_OK || size != sizeof(previous) || memcmp(&identity, &previous, size) != 0) {
        err = nvs_set_blob(handle, VIBE_POD_APP_IDENTITY_KEY, &identity, sizeof(identity));
        if (err == ESP_OK) err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t run_app(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(vibe_pod_shutdown_service_register());
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(vibe_pod_i2c_start(&bus), TAG, "I2C startup");
    vibe_pod_display_t display;
    ESP_RETURN_ON_ERROR(vibe_pod_display_start(true, &display), TAG, "Display startup");
    if (vibe_pod_board_init(bus) != ESP_OK) {
        ESP_LOGW(TAG, "Board keys unavailable");
    } else if (xTaskCreate(watch_vibe_mode_key, "vibe_mode_key", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "Vibe Mode key handler unavailable");
    }
    i2c_master_dev_handle_t touch;
    ESP_RETURN_ON_ERROR(vibe_pod_touch_start(bus, &touch), TAG, "Touch startup");
    raylib_lite_register_native_assets();
    const raylib_lite_game_module_v1_t *game = raylib_lite_game_module_v1();
    ESP_ERROR_CHECK_WITHOUT_ABORT(remember_game_identity(game));
    return vibe_pod_raylib_run(display.panel, display.transfer_done, display.stripe, touch, game);
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(run_app());
}
