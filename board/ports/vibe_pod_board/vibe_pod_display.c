#include "vibe_pod_display.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/task.h"
#include "vibe_pod_levels.h"

static const char *TAG = "vibe_display";
static const char *const BRIGHTNESS_KEY = "brightness";
static int brightness_percent = -1;

enum {
    LCD_X_OFFSET = 10, LCD_VCI_EN = 44, LCD_RESET = 36, LCD_CS = 37,
    LCD_CLK = 38, LCD_D0 = 39, LCD_D1 = 40, LCD_D2 = 42, LCD_D3 = 43,
    I2C_SDA = 48, I2C_SCL = 47, TOUCH_IRQ = 45, TOUCH_RESET = 46,
    CST820_ADDRESS = 0x15, CST820_ID = 0xA7,
    AXP2101_ADDRESS = 0x34,
};

static bool on_color_done(esp_lcd_panel_io_handle_t io,
                          esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)ctx, &wake);
    // The pinned SPI panel driver discards this callback's yield return value.
    if (wake == pdTRUE) {
        portYIELD_FROM_ISR();
    }
    return wake == pdTRUE;
}

unsigned vibe_pod_display_brightness(void)
{
    if (brightness_percent < 0)
        brightness_percent = vibe_pod_level_load(BRIGHTNESS_KEY, VIBE_POD_BRIGHTNESS_MIN, 45);
    return brightness_percent;
}

esp_err_t vibe_pod_display_set_brightness(vibe_pod_display_t *display, unsigned percent)
{
    if (!display || !display->panel ||
        percent < VIBE_POD_BRIGHTNESS_MIN || percent > VIBE_POD_BRIGHTNESS_MAX) return ESP_ERR_INVALID_ARG;
    const unsigned before = vibe_pod_display_brightness();
    if (before == percent) return ESP_OK;
    esp_err_t err = esp_lcd_panel_co5300_set_brightness(display->panel, percent);
    if (err != ESP_OK) return err;
    err = vibe_pod_level_save(BRIGHTNESS_KEY, percent);
    if (err == ESP_OK) brightness_percent = percent;
    else ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_co5300_set_brightness(display->panel, before));
    return err;
}

esp_err_t vibe_pod_display_start(bool fast, vibe_pod_display_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    const gpio_config_t power = {
        .pin_bit_mask = 1ULL << LCD_VCI_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&power), TAG, "display power GPIO");
    ESP_RETURN_ON_ERROR(gpio_set_level(LCD_VCI_EN, 0), TAG, "display power off");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(gpio_set_level(LCD_VCI_EN, 1), TAG, "display power on");
    vTaskDelay(pdMS_TO_TICKS(130));

    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(
        LCD_CLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3, VIBE_POD_LCD_WIDTH * VIBE_POD_LCD_LINES * sizeof(uint16_t));
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "QSPI bus");

    SemaphoreHandle_t transfer_done = xSemaphoreCreateBinary();
    uint16_t *stripe = heap_caps_malloc(VIBE_POD_LCD_WIDTH * VIBE_POD_LCD_LINES * sizeof(*stripe), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(transfer_done && stripe, ESP_ERR_NO_MEM, TAG, "display DMA buffer");
    esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(LCD_CS, on_color_done, transfer_done);
    if (fast) io_cfg.pclk_hz = 80 * 1000 * 1000;
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_cfg, &io), TAG, "QSPI panel IO");

    co5300_vendor_config_t vendor = {.flags.use_qspi_interface = 1};
    const esp_lcd_panel_dev_config_t display = {
        .reset_gpio_num = LCD_RESET,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    esp_lcd_panel_handle_t panel;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(io, &display, &panel), TAG, "CO5300 create");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "CO5300 reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "CO5300 init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, LCD_X_OFFSET, 0), TAG, "CO5300 offset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_co5300_set_brightness(panel, vibe_pod_display_brightness()), TAG,
                        "CO5300 brightness");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "CO5300 power on");
    *out = (vibe_pod_display_t){.panel = panel, .io = io, .transfer_done = transfer_done, .stripe = stripe};
    return ESP_OK;
}

static void on_touch_irq(void *ctx)
{
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)ctx, &wake);
    if (wake == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t vibe_pod_i2c_start(i2c_master_bus_handle_t *bus)
{
    if (!bus) return ESP_ERR_INVALID_ARG;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, bus), TAG, "I2C bus");
    esp_err_t pmu = i2c_master_probe(*bus, AXP2101_ADDRESS, 30);
    ESP_LOGI(TAG, "AXP2101 probe: %s", esp_err_to_name(pmu));
    return ESP_OK;
}

esp_err_t vibe_pod_touch_start(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t *out)
{
    if (!bus || !out) return ESP_ERR_INVALID_ARG;
    const gpio_config_t reset = {.pin_bit_mask = 1ULL << TOUCH_RESET, .mode = GPIO_MODE_OUTPUT};
    const gpio_config_t irq = {
        .pin_bit_mask = 1ULL << TOUCH_IRQ,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&reset), TAG, "touch reset GPIO");
    ESP_RETURN_ON_ERROR(gpio_set_level(TOUCH_RESET, 0), TAG, "touch reset low");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(gpio_set_level(TOUCH_RESET, 1), TAG, "touch reset high");
    vTaskDelay(pdMS_TO_TICKS(210));

    const i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = CST820_ADDRESS, .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t touch;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &touch), TAG, "CST820 create");
    const uint8_t id_reg = CST820_ID;
    uint8_t id;
    esp_err_t err = i2c_master_transmit_receive(touch, &id_reg, 1, &id, 1, 30);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "CST820 ID: 0x%02x", id);
    } else {
        ESP_LOGW(TAG, "CST820 ID read: %s; waiting for touch IRQ", esp_err_to_name(err));
    }
    ESP_RETURN_ON_ERROR(gpio_config(&irq), TAG, "touch IRQ GPIO");
    err = gpio_install_isr_service(0);
    if (err != ESP_ERR_INVALID_STATE) ESP_RETURN_ON_ERROR(err, TAG, "GPIO interrupt service");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(TOUCH_IRQ, on_touch_irq, xTaskGetCurrentTaskHandle()), TAG, "touch IRQ handler");
    *out = touch;
    return ESP_OK;
}
