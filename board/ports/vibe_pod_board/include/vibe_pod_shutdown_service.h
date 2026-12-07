#pragma once
#include "esp_err.h"

/* Product glue compiled with the app's Iris/Recovery profile. Register before
 * enabling the board's power key; no shutdown runs from an Iris callback.
 * Initializes default NVS without erasing data. An NVS failure is reported
 * while retaining the prepare hook, whose receipt commit gates PMU poweroff. */
esp_err_t vibe_pod_shutdown_service_register(void);
