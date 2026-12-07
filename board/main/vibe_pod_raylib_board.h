#pragma once

#include "driver/i2c_master.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "raylib_lite_game_module.h"

#ifdef VIBEPOD_RAYLIB_BOOT_DIAGNOSTIC
/* Native diagnostics finish all LCD transfers before returning to the runtime. */
void vibe_pod_raylib_boot_diagnostic(esp_lcd_panel_handle_t panel,
                                     SemaphoreHandle_t dma_done, uint16_t *stripe);
#endif

esp_err_t vibe_pod_raylib_run(esp_lcd_panel_handle_t panel, SemaphoreHandle_t dma_done,
                              uint16_t *stripe, i2c_master_dev_handle_t touch,
                              const raylib_lite_game_module_v1_t *game);
