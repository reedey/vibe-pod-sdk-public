#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "driver/i2c_master.h"
#include "sdmmc_cmd.h"
#include "vibe_pod_power.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    VIBE_POD_PLAYBACK_HZ = 48000,
    VIBE_POD_MIC_HZ = 16000,
};

typedef struct {
    float acceleration_g[3];
    float angular_velocity_dps[3];
} vibe_pod_motion_t;

typedef struct {
    bool battery_present;
    bool usb_present;
    bool charging;
    unsigned battery_mv;
    int battery_percent;  // -1 when the fuel gauge has no valid estimate
} vibe_pod_power_t;

typedef struct {
    bool lower_pressed;
    uint32_t lower_presses;
    uint32_t power_short_presses;
    uint32_t power_long_presses;
    bool power_pressed;
} vibe_pod_keys_t;

typedef struct {
    unsigned startup_ms;
    unsigned hardware_shutdown_ms;
    unsigned software_shutdown_ms;
} vibe_pod_power_key_timing_t;

// Initialize the V1 devices on the existing display/touch I2C0 bus.
// Accessors report their own device's initialization errors.
esp_err_t vibe_pod_board_init(i2c_master_bus_handle_t i2c0);
typedef struct {
    float center_x, center_y;
    uint8_t reverse_x, reverse_y;
} vibe_pod_tilt_profile_t;
vibe_pod_tilt_profile_t vibe_pod_tilt_profile(void);
esp_err_t vibe_pod_tilt_save(vibe_pod_tilt_profile_t profile);
esp_err_t vibe_pod_tilt_read(vibe_pod_motion_t *motion);
esp_err_t vibe_pod_motion_read(vibe_pod_motion_t *motion);
esp_err_t vibe_pod_power_read(vibe_pod_power_t *power);
esp_err_t vibe_pod_keys_read(vibe_pod_keys_t *keys);
esp_err_t vibe_pod_power_key_timing_read(vibe_pod_power_key_timing_t *timing);

// Calendar fields use struct tm conventions. RTC uses the caller's time basis.
// ESP_ERR_INVALID_STATE on read means the oscillator-stop flag is set.
esp_err_t vibe_pod_rtc_read(struct tm *calendar);
esp_err_t vibe_pod_rtc_set(const struct tm *calendar);

// One VFS mount at a time. Close all files and use the successful mount path
// when unmounting. A completed teardown consumes the card even on cleanup error.
// A block-transfer error disables writes until a new mount after unmounting.
// Duplicate mount attempts retain this fault. Reads remain available.
esp_err_t vibe_pod_tf_mount(const char *path, sdmmc_card_t **card);
// Returns the current app's persistent TF directory. Mount TF before calling.
esp_err_t vibe_pod_app_data_dir(char *out, size_t capacity);
// Save or load a named byte payload on the mounted TF card. Names contain 1–32
// lowercase letters, digits, underscores or hyphens. Calls may block on I/O.
// Loads use the newest valid generation. A short output buffer reports the
// required size with ESP_ERR_INVALID_SIZE. Empty slots return ESP_ERR_NOT_FOUND.
// Concurrent storage calls report ESP_ERR_INVALID_STATE. Read buffers are valid on success.
esp_err_t vibe_pod_app_save(const char *name, const void *data, size_t size);
esp_err_t vibe_pod_app_load(const char *name, void *data, size_t capacity, size_t *size);
esp_err_t vibe_pod_tf_unmount(const char *path, sdmmc_card_t *card);
// First retained block-transfer error, or ESP_OK for a healthy mounted card.
// Returns ESP_ERR_INVALID_STATE when no card or I/O fault is retained.
esp_err_t vibe_pod_tf_io_error(void);
/* Freeze new path/block operations, close every FILE/DIR, then logically detach
 * FatFs. VFS/context/card stay alive until PMU poweroff to protect late callers.
 * Requires shutdown admission closed; any error must keep the device powered. */
esp_err_t vibe_pod_tf_prepare_shutdown(uint32_t timeout_ms);

// Single-owner streams. Playback samples are signed, left-aligned PCM24 in
// int32_t, interleaved L/R. Volume is attenuation in whole dB, 0 to 100.
esp_err_t vibe_pod_audio_probe(uint32_t *chip_id);
esp_err_t vibe_pod_audio_open(unsigned attenuation_db);
esp_err_t vibe_pod_audio_set_volume(unsigned attenuation_db);
enum { VIBE_POD_VOLUME_MAX = 100 };
// Persistent master level. 0 mutes playback, 100 preserves app attenuation.
unsigned vibe_pod_audio_master_volume(void);
esp_err_t vibe_pod_audio_set_master_volume(unsigned percent);
esp_err_t vibe_pod_audio_write(const int32_t *stereo, size_t frames,
                              size_t *written_frames, uint32_t timeout_ms);
esp_err_t vibe_pod_audio_close(void);

// I2S0 hardware PDM-to-PCM, signed 16-bit. Both edge slots are exposed
// because the mic's channel-select routing may differ between board revisions.
esp_err_t vibe_pod_mic_open(void);
esp_err_t vibe_pod_mic_read(int16_t *stereo, size_t frames,
                           size_t *read_frames, uint32_t timeout_ms);
esp_err_t vibe_pod_mic_close(void);

#ifdef __cplusplus
}
#endif
