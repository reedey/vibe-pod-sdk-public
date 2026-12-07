#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_vfs.h"

enum { VIBE_POD_APP_DATA_PATH_CAPACITY = ESP_VFS_PATH_MAX + sizeof("/apps/" VIBEPOD_APP_ID "/data") };

// Keeps the mount available and the power schedule open across a save or load.
// Read-only callers get the path without creating any directories.
esp_err_t vibe_pod_app_storage_begin(char *path, size_t capacity, bool writable);
void vibe_pod_app_storage_end(void);
