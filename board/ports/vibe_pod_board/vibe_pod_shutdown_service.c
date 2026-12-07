#include "vibe_pod_shutdown_service.h"

#include <stdio.h>

#include "vibe_pod_board.h"
#include "esp_log.h"

#ifdef VIBEPOD_IRIS_SHUTDOWN
#include "esp_iris.h"
#include "esp_timer.h"
#include "vibe_pod_iris_shutdown.h"
#include "nvs.h"
#include "nvs_flash.h"
#ifdef VIBEPOD_RECOVERY_SERVICE
#include "factory_system_update.h"
#endif
#endif

static const char *TAG = "vibe_shutdown";

static esp_err_t prepare_shutdown(void *context)
{
    (void)context;
#ifndef VIBEPOD_IRIS_SHUTDOWN
    return ESP_ERR_NOT_SUPPORTED;
#else
#ifdef VIBEPOD_RECOVERY_SERVICE
    // This reservation atomically excludes queued OTA/system writers. Never
    // abort a live Flash transaction or race it with an unreserved busy probe.
    if (factory_system_update_read_acquire() != ESP_OK) {
        ESP_LOGW(TAG, "Shutdown deferred: firmware installation is active");
        return ESP_ERR_NOT_FINISHED;
    }
    // Keep the reservation through poweroff, including a failed cleanup.
#endif
    ESP_LOGI(TAG, "Shutdown requested: draining local file owners");
    const int64_t started_us = esp_timer_get_time();
    esp_err_t err = vibe_pod_power_wait_idle(20000);
    const int64_t owners_done_us = esp_timer_get_time();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Local owners idle; closing Iris file worker");
        err = vibe_pod_iris_files_quiesce(5000);
    }
    const int64_t files_done_us = esp_timer_get_time();
    if (err == ESP_OK) err = esp_iris_stop();
    const int64_t iris_done_us = esp_timer_get_time();
    if (err == ESP_OK) err = vibe_pod_tf_prepare_shutdown(5000);
    const int64_t tf_done_us = esp_timer_get_time();
    if (err == ESP_OK) {
        // A preparation receipt, not a claim that PMU poweroff already happened.
        nvs_handle_t receipt;
        err = nvs_open("vp_power", NVS_READWRITE, &receipt);
        if (err == ESP_OK) {
            err = nvs_set_u8(receipt, "prepared", 1);
            if (err == ESP_OK) err = nvs_commit(receipt);
            nvs_close(receipt);
        }
    }
    printf("VIBE POWER PREPARE local_us=%lld iris_files_us=%lld iris_stop_us=%lld"
           " tf_us=%lld receipt_us=%lld result=%s\n",
           (long long)(owners_done_us - started_us), (long long)(files_done_us - owners_done_us),
           (long long)(iris_done_us - files_done_us), (long long)(tf_done_us - iris_done_us),
           (long long)(esp_timer_get_time() - tf_done_us), esp_err_to_name(err));
    if (err != ESP_OK) ESP_LOGE(TAG, "Shutdown cleanup failed: %s; keeping power on", esp_err_to_name(err));
    return err;
#endif
}

esp_err_t vibe_pod_shutdown_service_register(void)
{
    esp_err_t storage_error = ESP_OK;
#ifdef VIBEPOD_IRIS_SHUTDOWN
    // Iris initializes sysmeta, not necessarily default NVS. Pinned IDF's
    // default init is idempotent. Never erase user data to recover an error.
    storage_error = nvs_flash_init();
    if (storage_error != ESP_OK) {
        ESP_LOGE(TAG, "Shutdown receipt NVS init failed: %s; shutdown guard retained",
                 esp_err_to_name(storage_error));
    } else {
        nvs_handle_t receipt;
        if (nvs_open("vp_power", NVS_READWRITE, &receipt) == ESP_OK) {
            uint8_t prepared = 0;
            if (nvs_get_u8(receipt, "prepared", &prepared) == ESP_OK && prepared) {
                ESP_LOGI(TAG, "Previous shutdown preparation completed: file owners closed and TF sealed");
                if (nvs_erase_key(receipt, "prepared") == ESP_OK) (void)nvs_commit(receipt);
            }
            nvs_close(receipt);
        }
    }
#endif
    // Even failed storage startup must not leave the key's prepare hook empty.
    // The hook still requires its final receipt commit before PMU poweroff.
    const esp_err_t registered = vibe_pod_power_set_prepare(prepare_shutdown, NULL);
    return registered != ESP_OK ? registered : storage_error;
}
