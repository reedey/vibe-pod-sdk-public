#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VIBE_POD_POWER_RUNNING,
    VIBE_POD_POWER_PREPARING,
    VIBE_POD_POWER_READY,
    VIBE_POD_POWER_FAILED,
} vibe_pod_power_state_t;

/* Called from the key task, never an ISR. NOT_FINISHED means an active Flash
 * transaction rejected admission without stopping services. Other failures
 * keep new work blocked and the device powered on until an explicit restart. */
typedef esp_err_t (*vibe_pod_power_prepare_t)(void *context);
esp_err_t vibe_pod_power_set_prepare(vibe_pod_power_prepare_t prepare, void *context);
bool vibe_pod_power_shutdown_pending(void);
vibe_pod_power_state_t vibe_pod_power_state(esp_err_t *last_error);

/* Own a complete operation, from before task creation/open to after its last
 * close. New operations are rejected once orderly shutdown has been requested. */
esp_err_t vibe_pod_power_activity_begin(void);
void vibe_pod_power_activity_end(void);
esp_err_t vibe_pod_power_wait_idle(uint32_t timeout_ms);

/* Only the active display owner may acknowledge a successful panel change.
 * The idle timer starts when the panel has actually gone dark. */
bool vibe_pod_power_screen_on_requested(void);
void vibe_pod_power_screen_applied(bool on);

/* Background owners delay automatic poweroff while the screen is off.
 * Ordinary SDK PCM output refreshes the deadline without taking a lease. */
esp_err_t vibe_pod_power_background_begin(void);
void vibe_pod_power_background_end(void);
void vibe_pod_power_note_playback(void);

/* BSP key/PMU glue. No power cut is authorized unless prepare returns OK. */
void vibe_pod_power_screen_toggle(void);
bool vibe_pod_power_standby_due(void);
esp_err_t vibe_pod_power_prepare_standby(void);
esp_err_t vibe_pod_power_prepare_shutdown(void);
/* An explicitly confirmed restart may repeat cleanup after a failure. File
 * admission remains closed throughout retries. Concurrent requests lose. */
esp_err_t vibe_pod_power_prepare_restart(void);
void vibe_pod_power_shutdown_failed(esp_err_t error);

#ifdef __cplusplus
}
#endif
