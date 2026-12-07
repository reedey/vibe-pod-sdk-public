#include "vibe_pod_levels.h"

#include "nvs_flash.h"

static const char *const LEVEL_NAMESPACE = "vp_levels";

uint8_t vibe_pod_level_load(const char *key, uint8_t min, uint8_t fallback)
{
    nvs_handle_t handle;
    uint8_t percent;
    if (nvs_flash_init() != ESP_OK ||
        nvs_open(LEVEL_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return fallback;
    const esp_err_t err = nvs_get_u8(handle, key, &percent);
    nvs_close(handle);
    return err == ESP_OK && percent >= min && percent <= 100 ? percent : fallback;
}

esp_err_t vibe_pod_level_save(const char *key, uint8_t percent)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) return err;
    err = nvs_open(LEVEL_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, key, percent);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
