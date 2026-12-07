#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { VIBE_POD_LCD_WIDTH = 460, VIBE_POD_LCD_HEIGHT = 460, VIBE_POD_LCD_LINES = 20 };
enum { VIBE_POD_BRIGHTNESS_MIN = 10, VIBE_POD_BRIGHTNESS_MAX = 100 };

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    SemaphoreHandle_t transfer_done;
    uint16_t *stripe;
} vibe_pod_display_t;

// Once per boot. Pass the shared bus to peripheral and touch initialization.
esp_err_t vibe_pod_i2c_start(i2c_master_bus_handle_t *bus);
esp_err_t vibe_pod_display_start(bool fast, vibe_pod_display_t *display);
unsigned vibe_pod_display_brightness(void);
// The display owner must finish any outstanding color transfers before setting brightness.
esp_err_t vibe_pod_display_set_brightness(vibe_pod_display_t *display, unsigned percent);
// The touch IRQ notifies the task calling this function.
esp_err_t vibe_pod_touch_start(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t *touch);

#ifdef __cplusplus
}
#endif
