#pragma once

#include <stdint.h>

#include "esp_err.h"

uint8_t vibe_pod_level_load(const char *key, uint8_t min, uint8_t fallback);
esp_err_t vibe_pod_level_save(const char *key, uint8_t percent);
