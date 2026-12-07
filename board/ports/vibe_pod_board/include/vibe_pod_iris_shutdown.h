#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One-way shutdown barrier. Rejects new file traffic and lazy initialization,
 * drains admitted calls, then asks the file worker to close its own handles.
 * ESP_OK means it exited naturally without a recorded close/cleanup error.
 * Timeout/error leaves admission closed; never unmount or power off on error.
 * Call from task context, outside Iris/file callbacks and filesystem locks.
 * The checked build-local Iris backport must be enabled; no unsafe stub exists.
 */
esp_err_t vibe_pod_iris_files_quiesce(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
