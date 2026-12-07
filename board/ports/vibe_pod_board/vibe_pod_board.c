#include "vibe_pod_board.h"

#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include "nvs_flash.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_vfs.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_protocol_defs.h"
#include "esp_private/sdmmc_common.h"
#include "vibe_pod_tf_shutdown.h"

#ifdef VIBEPOD_APP_ID
#include "vibe_pod_app_storage.h"
#endif

static const char *TAG = "vibe_board";
enum {
    IMU_ADDR = 0x6B, IMU_ID = 0x05, IMU_AXIS_START = 0x35,
    RTC_ADDR = 0x51, RTC_CONTROL = 0x00, RTC_SECONDS = 0x04,
    RTC_OS = 1 << 7, RTC_STOP = 1 << 5, RTC_HOUR_12 = 1 << 1,
    PMU_ADDR = 0x34, PMU_ID = 0x4A, PMU_STATUS = 0x00,
    PMU_COMMON_CONFIG = 0x10, PMU_POWEROFF_ENABLE = 0x22, PMU_KEY_TIMING = 0x27,
    PMU_SOFT_OFF = 1 << 0, PMU_HARD_OFF = 1 << 1, PMU_KEY_RESTART = 1 << 0,
    PMU_OFFLEVEL_MASK = 3 << 2, PMU_OFFLEVEL_10S = 3 << 2,
    PMU_ONLEVEL_MASK = 3, PMU_ONLEVEL_512MS = 1,
    PMU_IRQ_ENABLE_2 = 0x41, PMU_IRQ_STATUS_2 = 0x49,
    PMU_SHORT = 1 << 3, PMU_LONG = 1 << 2,
    PMU_KEY_DOWN = 1 << 1, PMU_KEY_UP = 1 << 0,
    PMU_KEY_IRQS = PMU_SHORT | PMU_LONG | PMU_KEY_DOWN | PMU_KEY_UP,
    POWER_TAP_MAX_MS = 1000, POWER_SOFT_OFF_MS = 3000, STANDBY_RETRY_MS = 2000,
    PMU_BATT_ADC = 0x34, PMU_BATT_PERCENT = 0xA4,
    LOWER_KEY = GPIO_NUM_61, PMU_IRQ = GPIO_NUM_49,
    BUS_TIMEOUT = 40,
};

typedef struct {
    i2c_master_dev_handle_t dev;
    esp_err_t ready;
} board_chip_t;

static board_chip_t imu, rtc, pmu;
static portMUX_TYPE keys_lock = portMUX_INITIALIZER_UNLOCKED;
static vibe_pod_keys_t key_state;
static esp_err_t keys_ready = ESP_ERR_INVALID_STATE;
static esp_err_t power_key_ready = ESP_ERR_INVALID_STATE;
static bool initialized;
static _Atomic(SemaphoreHandle_t) tf_io_mutex;
static sdmmc_card_t *tf_mounted_card;
static char tf_mount_path[ESP_VFS_PATH_MAX + 1];
static bool tf_cleanup_pending;
static esp_err_t tf_io_error;
static bool tf_shutdown_sealed;
static bool tf_app_storage_active;

static SemaphoreHandle_t tf_take_lock(void)
{
    SemaphoreHandle_t mutex = atomic_load(&tf_io_mutex);
    if (!mutex) {
        SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
        if (!created) return NULL;
        if (atomic_compare_exchange_strong(&tf_io_mutex, &mutex, created)) mutex = created;
        else vSemaphoreDelete(created);
    }
    return xSemaphoreTakeRecursive(mutex, portMAX_DELAY) == pdTRUE ? mutex : NULL;
}

static esp_err_t tf_do_transaction(int slot, sdmmc_command_t *command)
{
    if (!command) return ESP_ERR_INVALID_ARG;
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) {
        command->error = ESP_ERR_NO_MEM;
        return ESP_ERR_NO_MEM;
    }
    const bool write = command->opcode == MMC_WRITE_BLOCK_SINGLE ||
                       command->opcode == MMC_WRITE_BLOCK_MULTIPLE;
    const bool block_data = write || command->opcode == MMC_READ_BLOCK_SINGLE ||
                           command->opcode == MMC_READ_BLOCK_MULTIPLE;
    if (block_data && tf_shutdown_sealed) {
        command->error = ESP_ERR_INVALID_STATE;
        xSemaphoreGiveRecursive(mutex);
        return command->error;
    }
    if (write && tf_io_error != ESP_OK) {
        command->error = tf_io_error;
        xSemaphoreGiveRecursive(mutex);
        return command->error;
    }
    const esp_err_t err = sdmmc_host_do_transaction(slot, command);
    const esp_err_t transfer_error = err != ESP_OK ? err : command->error;
    if (block_data && transfer_error != ESP_OK && tf_io_error == ESP_OK) {
        tf_io_error = transfer_error;
        ESP_LOGE(TAG, "TF block I/O fault: cmd=%lu err=%s; writes disabled until remount",
                 (unsigned long)command->opcode, esp_err_to_name(transfer_error));
    }
    xSemaphoreGiveRecursive(mutex);
    return err;
}

esp_err_t vibe_pod_tf_io_error(void)
{
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) return ESP_ERR_NO_MEM;
    const esp_err_t err = tf_io_error != ESP_OK ? tf_io_error :
                          tf_mounted_card ? ESP_OK : ESP_ERR_INVALID_STATE;
    xSemaphoreGiveRecursive(mutex);
    return err;
}

static esp_err_t read_reg(board_chip_t *chip, uint8_t reg, void *data, size_t len)
{
    return i2c_master_transmit_receive(chip->dev, &reg, 1, data, len, BUS_TIMEOUT);
}

static esp_err_t write_reg(board_chip_t *chip, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(chip->dev, data, sizeof(data), BUS_TIMEOUT);
}

static esp_err_t attach_chip(i2c_master_bus_handle_t bus, board_chip_t *chip, uint8_t addr)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_probe(bus, addr, BUS_TIMEOUT);
    return err == ESP_OK ? i2c_master_bus_add_device(bus, &cfg, &chip->dev) : err;
}

static esp_err_t init_imu(i2c_master_bus_handle_t bus)
{
    ESP_RETURN_ON_ERROR(attach_chip(bus, &imu, IMU_ADDR), TAG, "QMI8658 attach");
    uint8_t id;
    ESP_RETURN_ON_ERROR(read_reg(&imu, 0x00, &id, 1), TAG, "QMI8658 ID");
    if (id != IMU_ID) return ESP_ERR_INVALID_RESPONSE;
    // QMI8658C CTRL1..3: auto-increment, little endian, both axes at 125 Hz.
    ESP_RETURN_ON_ERROR(write_reg(&imu, 0x08, 0), TAG, "QMI8658 standby");
    const uint8_t config[] = {0x02, 0x40, 0x06, 0x46};  // ±2 g, ±256 deg/s
    ESP_RETURN_ON_ERROR(i2c_master_transmit(imu.dev, config, sizeof(config), BUS_TIMEOUT),
                        TAG, "QMI8658 configure");
    return write_reg(&imu, 0x08, 0x03);
}

esp_err_t vibe_pod_motion_read(vibe_pod_motion_t *motion)
{
    if (!motion) return ESP_ERR_INVALID_ARG;
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (imu.ready != ESP_OK) return imu.ready;
    uint8_t raw[12];
    esp_err_t err = read_reg(&imu, IMU_AXIS_START, raw, sizeof(raw));
    if (err != ESP_OK) return err;
    for (size_t i = 0; i < 3; ++i) {
        int16_t accel = (int16_t)(raw[i * 2] | raw[i * 2 + 1] << 8);
        int16_t gyro = (int16_t)(raw[6 + i * 2] | raw[7 + i * 2] << 8);
        motion->acceleration_g[i] = accel / 16384.0f;
        motion->angular_velocity_dps[i] = gyro / 128.0f;
    }
    return ESP_OK;
}

// Stored in the shared app NVS partition. Raw IMU consumers keep sensor coordinates.
static vibe_pod_tilt_profile_t tilt;
static bool tilt_loaded;

static bool tilt_valid(vibe_pod_tilt_profile_t p)
{
    return fabsf(p.center_x) <= 0.5f && fabsf(p.center_y) <= 0.5f &&
           p.reverse_x <= 1 && p.reverse_y <= 1;
}

vibe_pod_tilt_profile_t vibe_pod_tilt_profile(void)
{
    if (!tilt_loaded && nvs_flash_init() == ESP_OK) {
        nvs_handle_t handle;
        esp_err_t err = nvs_open("vp_tilt", NVS_READONLY, &handle);
        if (err == ESP_OK) {
            vibe_pod_tilt_profile_t saved = {0};
            size_t size = sizeof(saved);
            err = nvs_get_blob(handle, "profile_v1", &saved, &size);
            if (err == ESP_OK && size == sizeof(saved) && tilt_valid(saved)) tilt = saved;
            nvs_close(handle);
        }
        tilt_loaded = err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
    }
    return tilt;
}

esp_err_t vibe_pod_tilt_save(vibe_pod_tilt_profile_t profile)
{
    if (!tilt_valid(profile)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("vp_tilt", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, "profile_v1", &profile, sizeof(profile));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) { tilt = profile; tilt_loaded = true; }
    return err;
}

esp_err_t vibe_pod_tilt_read(vibe_pod_motion_t *motion)
{
    esp_err_t err = vibe_pod_motion_read(motion);
    if (err != ESP_OK) return err;
    vibe_pod_tilt_profile_t p = vibe_pod_tilt_profile();
    motion->acceleration_g[0] = (motion->acceleration_g[0] - p.center_x) * (p.reverse_x ? -1 : 1);
    motion->acceleration_g[1] = (motion->acceleration_g[1] - p.center_y) * (p.reverse_y ? -1 : 1);
    return ESP_OK;
}

static int from_bcd(uint8_t x)
{
    unsigned low = x & 0xf;
    unsigned high = x >> 4;
    return low < 10 && high < 10 ? (int)(high * 10 + low) : -1;
}

static uint8_t to_bcd(unsigned x)
{
    return (uint8_t)((x / 10 << 4) | (x % 10));
}

static int days_in_month(const struct tm *t, int month)
{
    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month_days[month] + (month == 1 && t->tm_year % 4 == 0);
}

static bool calendar_valid(const struct tm *t)
{
    if (t->tm_year < 100 || t->tm_year > 199 || t->tm_mon < 0 || t->tm_mon > 11 ||
        t->tm_wday < 0 || t->tm_wday > 6 || t->tm_hour < 0 || t->tm_hour > 23 ||
        t->tm_min < 0 || t->tm_min > 59 || t->tm_sec < 0 || t->tm_sec > 59) {
        return false;
    }
    return t->tm_mday > 0 && t->tm_mday <= days_in_month(t, t->tm_mon);
}

esp_err_t vibe_pod_rtc_read(struct tm *calendar)
{
    if (!calendar) return ESP_ERR_INVALID_ARG;
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (rtc.ready != ESP_OK) return rtc.ready;
    uint8_t data[7];
    esp_err_t err = read_reg(&rtc, RTC_SECONDS, data, sizeof(data));
    if (err != ESP_OK) return err;
    if (data[0] & RTC_OS) return ESP_ERR_INVALID_STATE;

    uint8_t ctrl;
    err = read_reg(&rtc, RTC_CONTROL, &ctrl, 1);
    if (err != ESP_OK) return err;
    if (ctrl & RTC_STOP) return ESP_ERR_INVALID_STATE;
    bool mode_12 = (ctrl & RTC_HOUR_12) != 0;
    int hour = from_bcd(data[2] & (mode_12 ? 0x1f : 0x3f));
    if (mode_12) {
        if (hour <= 0 || hour > 12) return ESP_ERR_INVALID_RESPONSE;
        hour = hour % 12 + ((data[2] & 0x20) ? 12 : 0);
    }
    struct tm value = {
        .tm_sec = from_bcd(data[0] & 0x7f), .tm_min = from_bcd(data[1] & 0x7f),
        .tm_hour = hour, .tm_mday = from_bcd(data[3] & 0x3f),
        .tm_wday = data[4] & 0x07, .tm_mon = from_bcd(data[5] & 0x1f) - 1,
        .tm_year = from_bcd(data[6]) + 100, .tm_isdst = -1,
    };
    if (!calendar_valid(&value)) return ESP_ERR_INVALID_RESPONSE;
    for (int month = 0; month < value.tm_mon; ++month) {
        value.tm_yday += days_in_month(&value, month);
    }
    value.tm_yday += value.tm_mday - 1;
    *calendar = value;
    return ESP_OK;
}

esp_err_t vibe_pod_rtc_set(const struct tm *calendar)
{
    if (!calendar || !calendar_valid(calendar)) return ESP_ERR_INVALID_ARG;
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (rtc.ready != ESP_OK) return rtc.ready;
    uint8_t ctrl;
    esp_err_t err = read_reg(&rtc, RTC_CONTROL, &ctrl, 1);
    if (err != ESP_OK) return err;
    unsigned hour = calendar->tm_hour;
    if (ctrl & RTC_HOUR_12) {
        hour = to_bcd(hour % 12 ? hour % 12 : 12) | (hour >= 12 ? 0x20 : 0);
    } else {
        hour = to_bcd(hour);
    }
    const uint8_t data[] = {
        RTC_SECONDS, to_bcd(calendar->tm_sec), to_bcd(calendar->tm_min),
        hour, to_bcd(calendar->tm_mday), calendar->tm_wday,
        to_bcd(calendar->tm_mon + 1), to_bcd(calendar->tm_year - 100),
    };
    err = i2c_master_transmit(rtc.dev, data, sizeof(data), BUS_TIMEOUT);
    if (err == ESP_OK && (ctrl & RTC_STOP)) {
        err = write_reg(&rtc, RTC_CONTROL, ctrl & ~RTC_STOP);
    }
    return err;
}

esp_err_t vibe_pod_power_read(vibe_pod_power_t *power)
{
    if (!power) return ESP_ERR_INVALID_ARG;
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (pmu.ready != ESP_OK) return pmu.ready;
    uint8_t status[2];
    esp_err_t err = read_reg(&pmu, PMU_STATUS, status, sizeof(status));
    if (err != ESP_OK) return err;
    vibe_pod_power_t value = {
        .battery_present = (status[0] & 0x08) != 0,
        .usb_present = (status[0] & 0x20) != 0,
        .charging = (status[1] >> 5) == 1,
        .battery_percent = -1,
    };
    if (value.battery_present) {
        uint8_t adc[2], percent;
        err = read_reg(&pmu, PMU_BATT_ADC, adc, sizeof(adc));
        if (err != ESP_OK) return err;
        err = read_reg(&pmu, PMU_BATT_PERCENT, &percent, 1);
        if (err != ESP_OK) return err;
        value.battery_mv = ((adc[0] & 0x1f) << 8) | adc[1];
        if (percent <= 100) value.battery_percent = percent;
    }
    *power = value;
    return ESP_OK;
}

static esp_err_t init_pmu(i2c_master_bus_handle_t bus)
{
    ESP_RETURN_ON_ERROR(attach_chip(bus, &pmu, PMU_ADDR), TAG, "AXP2101 attach");
    uint8_t id;
    ESP_RETURN_ON_ERROR(read_reg(&pmu, 0x03, &id, 1), TAG, "AXP2101 ID");
    if (id != PMU_ID && id != 0x4B) return ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}

static esp_err_t init_power_key(void)
{
    uint8_t timing, off, enabled;
    ESP_RETURN_ON_ERROR(read_reg(&pmu, PMU_KEY_TIMING, &timing, 1), TAG, "read key timing");
    ESP_RETURN_ON_ERROR(read_reg(&pmu, PMU_POWEROFF_ENABLE, &off, 1), TAG, "read key off policy");
    ESP_RETURN_ON_ERROR(read_reg(&pmu, PMU_IRQ_ENABLE_2, &enabled, 1), TAG, "read key IRQs");

    // Normal shutdown is requested at 3 s. A separate 10 s emergency hold is
    // inhibited while software is closing files; it must not race that work.
    timing = (timing & ~(PMU_OFFLEVEL_MASK | PMU_ONLEVEL_MASK)) |
             PMU_OFFLEVEL_10S | PMU_ONLEVEL_512MS;
    off = (off | PMU_HARD_OFF) & ~PMU_KEY_RESTART;
    ESP_RETURN_ON_ERROR(write_reg(&pmu, PMU_KEY_TIMING, timing), TAG, "set key timing");
    ESP_RETURN_ON_ERROR(write_reg(&pmu, PMU_POWEROFF_ENABLE, off), TAG, "enable key power off");
    // Ignore stale events, including the edge that originally powered the board.
    ESP_RETURN_ON_ERROR(write_reg(&pmu, PMU_IRQ_STATUS_2, PMU_KEY_IRQS), TAG, "clear key IRQs");
    return write_reg(&pmu, PMU_IRQ_ENABLE_2, enabled | PMU_KEY_IRQS);
}

static esp_err_t take_power_key_irqs(uint8_t *pending)
{
    esp_err_t err = read_reg(&pmu, PMU_IRQ_STATUS_2, pending, 1);
    if (err != ESP_OK) return err;
    *pending &= PMU_KEY_IRQS;
    return *pending ? write_reg(&pmu, PMU_IRQ_STATUS_2, *pending) : ESP_OK;
}

static esp_err_t power_off(bool standby)
{
    const int64_t started_us = esp_timer_get_time();
    uint8_t config, pending;
    esp_err_t err = read_reg(&pmu, PMU_COMMON_CONFIG, &config, 1);
    if (err != ESP_OK) return err;
    // Catch a key edge that arrived after the last poll.
    err = read_reg(&pmu, PMU_IRQ_STATUS_2, &pending, 1);
    if (err != ESP_OK) return err;
    if (pending & (standby ? PMU_KEY_DOWN | PMU_KEY_UP : PMU_KEY_UP))
        return ESP_ERR_INVALID_STATE;
    uint8_t off;
    ESP_RETURN_ON_ERROR(read_reg(&pmu, PMU_POWEROFF_ENABLE, &off, 1), TAG, "read hard off");
    ESP_RETURN_ON_ERROR(write_reg(&pmu, PMU_POWEROFF_ENABLE, off & ~PMU_HARD_OFF),
                        TAG, "inhibit hard off during cleanup");
    err = standby ? vibe_pod_power_prepare_standby() : vibe_pod_power_prepare_shutdown();
    if (err == ESP_OK) {
        printf("VIBE POWER OFF source=%s hold_ms=%u trigger_to_pmu_request_us=%lld\n",
               standby ? "standby" : "key", standby ? 0U : POWER_SOFT_OFF_MS,
               (long long)(esp_timer_get_time() - started_us));
        err = write_reg(&pmu, PMU_COMMON_CONFIG, config | PMU_SOFT_OFF);
        if (err != ESP_OK) vibe_pod_power_shutdown_failed(err);
    }
    if (err != ESP_OK && standby) {
        // No held key needs to be released after an automatic attempt.
        ESP_ERROR_CHECK_WITHOUT_ABORT(write_reg(&pmu, PMU_POWEROFF_ENABLE, off));
    }
    return err;
}

esp_err_t vibe_pod_power_key_timing_read(vibe_pod_power_key_timing_t *timing)
{
    if (!timing) return ESP_ERR_INVALID_ARG;
    if (power_key_ready != ESP_OK) return power_key_ready;
    uint8_t levels, off;
    esp_err_t err = read_reg(&pmu, PMU_KEY_TIMING, &levels, 1);
    if (err != ESP_OK) return err;
    err = read_reg(&pmu, PMU_POWEROFF_ENABLE, &off, 1);
    if (err != ESP_OK) return err;
    static const unsigned startup_ms[] = {128, 512, 1000, 2000};
    *timing = (vibe_pod_power_key_timing_t) {
        .startup_ms = startup_ms[levels & PMU_ONLEVEL_MASK],
        .hardware_shutdown_ms = off & PMU_HARD_OFF ? 4000 + 2000 * ((levels & PMU_OFFLEVEL_MASK) >> 2) : 0,
        .software_shutdown_ms = keys_ready == ESP_OK ? POWER_SOFT_OFF_MS : 0,
    };
    return ESP_OK;
}

static void poll_keys(void *ctx)
{
    const bool poll_power = ctx != NULL;
    bool previous = gpio_get_level(LOWER_KEY) == 0;
    int64_t since = esp_timer_get_time();
    int64_t power_since = 0;
    int64_t standby_retry_at = 0;
    bool shutdown_attempted = false;
    bool restore_hard_off_on_release = false;
    for (;;) {
        bool raw = gpio_get_level(LOWER_KEY) == 0;
        int64_t now = esp_timer_get_time();
        if (raw != previous) {
            previous = raw;
            since = now;
        }
        uint8_t pending = 0;
        bool tap = false;
        bool due = power_since > 0 && !shutdown_attempted &&
                   now - power_since >= POWER_SOFT_OFF_MS * 1000;
        if (poll_power && (gpio_get_level(PMU_IRQ) == 0 || due)) {
            if (take_power_key_irqs(&pending) != ESP_OK) {
                pending = 0;
                due = false;
            }
            if (pending & PMU_KEY_UP) {
                tap = power_since > 0 && !shutdown_attempted && !(pending & PMU_LONG) &&
                      now - power_since < POWER_TAP_MAX_MS * 1000;
                if (restore_hard_off_on_release) {
                    uint8_t off;
                    if (read_reg(&pmu, PMU_POWEROFF_ENABLE, &off, 1) == ESP_OK &&
                        write_reg(&pmu, PMU_POWEROFF_ENABLE, off | PMU_HARD_OFF) == ESP_OK)
                        restore_hard_off_on_release = false;
                }
                power_since = 0;
                shutdown_attempted = false;
            } else if ((pending & PMU_KEY_DOWN) && power_since == 0) {
                power_since = now;
            }
        }
        portENTER_CRITICAL(&keys_lock);
        if (now - since >= 25000 && raw != key_state.lower_pressed) {
            key_state.lower_pressed = raw;
            key_state.lower_presses += raw;
        }
        key_state.power_short_presses += (pending & PMU_SHORT) != 0;
        key_state.power_long_presses += (pending & PMU_LONG) != 0;
        key_state.power_pressed = power_since != 0;
        portEXIT_CRITICAL(&keys_lock);
        if (tap) vibe_pod_power_screen_toggle();

        if (due && power_since != 0) {
            shutdown_attempted = true;
            // After a failed cleanup, another sustained hold remains the
            // explicit hardware emergency path; don't restart unsafe cleanup.
            if (vibe_pod_power_state(NULL) == VIBE_POD_POWER_FAILED) continue;
            esp_err_t err = power_off(false);
            if (err != ESP_OK) restore_hard_off_on_release = true;
            if (err != ESP_OK) ESP_LOGW(TAG, "Power off: %s", esp_err_to_name(err));
        } else if (poll_power && !power_since && !tap && now >= standby_retry_at &&
                   vibe_pod_power_standby_due()) {
            esp_err_t err = power_off(true);
            standby_retry_at = esp_timer_get_time() + STANDBY_RETRY_MS * 1000;
            if (err != ESP_OK && err != ESP_ERR_NOT_FINISHED)
                ESP_LOGW(TAG, "Standby power off: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
}

esp_err_t vibe_pod_keys_read(vibe_pod_keys_t *keys)
{
    if (!keys) return ESP_ERR_INVALID_ARG;
    if (keys_ready != ESP_OK) return keys_ready;
    portENTER_CRITICAL(&keys_lock);
    *keys = key_state;
    portEXIT_CRITICAL(&keys_lock);
    return ESP_OK;
}

esp_err_t vibe_pod_board_init(i2c_master_bus_handle_t i2c0)
{
    if (!i2c0) return ESP_ERR_INVALID_ARG;
    if (initialized) return ESP_ERR_INVALID_STATE;
    pmu.ready = init_pmu(i2c0);
    imu.ready = init_imu(i2c0);
    rtc.ready = attach_chip(i2c0, &rtc, RTC_ADDR);
    const gpio_config_t keys = {
        .pin_bit_mask = (1ULL << LOWER_KEY) | (1ULL << PMU_IRQ),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    keys_ready = gpio_config(&keys);
    power_key_ready = pmu.ready == ESP_OK ? init_power_key() : pmu.ready;
    if (keys_ready == ESP_OK &&
        xTaskCreate(poll_keys, "vibe_keys", 8192, power_key_ready == ESP_OK ? &pmu : NULL,
                    3, NULL) != pdPASS) {
        keys_ready = ESP_ERR_NO_MEM;
    }
    initialized = true;
    ESP_LOGI(TAG, "VIBE BOARD PMU=%s IMU=%s RTC=%s LOWER=%s POWER_KEY=%s",
             esp_err_to_name(pmu.ready), esp_err_to_name(imu.ready), esp_err_to_name(rtc.ready),
             esp_err_to_name(keys_ready), esp_err_to_name(power_key_ready));
    return keys_ready;
}

esp_err_t vibe_pod_tf_mount(const char *path, sdmmc_card_t **card)
{
    if (!path || !card) return ESP_ERR_INVALID_ARG;
    const size_t path_length = strnlen(path, sizeof(tf_mount_path));
    if (path_length >= sizeof(tf_mount_path)) return ESP_ERR_INVALID_ARG;
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (tf_mounted_card || vibe_pod_power_shutdown_pending()) {
        xSemaphoreGiveRecursive(mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (tf_cleanup_pending) {
        /* The card teardown can succeed before VFS unregister reports an error.
         * Retry only VFS cleanup, never the possibly freed card object. */
        esp_err_t cleanup = esp_vfs_fat_unregister_path(tf_mount_path);
        if (cleanup != ESP_OK) cleanup = esp_vfs_unregister(tf_mount_path);
        if (cleanup != ESP_OK && cleanup != ESP_ERR_INVALID_STATE) {
            xSemaphoreGiveRecursive(mutex);
            return cleanup;
        }
        tf_cleanup_pending = false;
    }
    tf_io_error = ESP_OK;
    tf_shutdown_sealed = false;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.do_transaction = tf_do_transaction;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = GPIO_NUM_24;
    slot.cmd = GPIO_NUM_25;
    slot.d0 = GPIO_NUM_20;
    slot.d1 = GPIO_NUM_21;
    slot.d2 = GPIO_NUM_22;
    slot.d3 = GPIO_NUM_23;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_sdmmc_mount_config_t mount = {.max_files = 5};
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(path, &host, &slot, &mount, card);
    if (err == ESP_OK) {
        tf_mounted_card = *card;
        memcpy(tf_mount_path, path, path_length + 1);
    }
    xSemaphoreGiveRecursive(mutex);
    return err;
}

#ifdef VIBEPOD_APP_ID
void vibe_pod_app_storage_end(void)
{
    SemaphoreHandle_t mutex = tf_take_lock();
    if (mutex) {
        tf_app_storage_active = false;
        xSemaphoreGiveRecursive(mutex);
    }
    vibe_pod_power_activity_end();
}

esp_err_t vibe_pod_app_storage_begin(char *path, size_t capacity, bool writable)
{
    if (!path || !capacity) return ESP_ERR_INVALID_ARG;
    path[0] = 0;
    esp_err_t err = vibe_pod_power_activity_begin();
    if (err != ESP_OK) return err;
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) {
        vibe_pod_power_activity_end();
        return ESP_ERR_NO_MEM;
    }
    if (writable && tf_io_error != ESP_OK) {
        err = tf_io_error;
    } else if (!tf_mounted_card || tf_shutdown_sealed || tf_app_storage_active) {
        err = ESP_ERR_INVALID_STATE;
    }
    const size_t root = strlen(tf_mount_path);
    const int length = err == ESP_OK ?
        snprintf(path, capacity, "%s/apps/%s/data", tf_mount_path, VIBEPOD_APP_ID) : -1;
    if (err == ESP_OK && (length < 0 || (size_t)length >= capacity)) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) tf_app_storage_active = true;
    // VFS acquires its filesystem lock before calling the block driver.
    xSemaphoreGiveRecursive(mutex);
    if (err != ESP_OK) {
        path[0] = 0;
        vibe_pod_power_activity_end();
        return err;
    }
    if (!writable) return ESP_OK;

    for (size_t i = root + 1; err == ESP_OK && i <= (size_t)length; ++i) {
        if (path[i] && path[i] != '/') continue;
        const char delimiter = path[i];
        path[i] = 0;
        struct stat info;
        if (mkdir(path, 0775) && (errno != EEXIST || stat(path, &info) || !S_ISDIR(info.st_mode))) {
            err = ESP_FAIL;
        }
        const esp_err_t io_error = vibe_pod_tf_io_error();
        if (io_error != ESP_OK) err = io_error;
        path[i] = delimiter;
    }
    if (err != ESP_OK) {
        path[0] = 0;
        vibe_pod_app_storage_end();
    }
    return err;
}

esp_err_t vibe_pod_app_data_dir(char *out, size_t capacity)
{
    const esp_err_t err = vibe_pod_app_storage_begin(out, capacity, true);
    if (err == ESP_OK) vibe_pod_app_storage_end();
    return err;
}
#endif

esp_err_t vibe_pod_tf_unmount(const char *path, sdmmc_card_t *card)
{
    if (!path || !card) return ESP_ERR_INVALID_ARG;
    if (vibe_pod_power_shutdown_pending()) return ESP_ERR_INVALID_STATE;
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (vibe_pod_power_shutdown_pending() || tf_mounted_card != card || tf_app_storage_active) {
        xSemaphoreGiveRecursive(mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (strcmp(path, tf_mount_path) != 0) {
        xSemaphoreGiveRecursive(mutex);
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = esp_vfs_fat_sdcard_unmount(tf_mount_path, card);
    /* ESP-IDF releases its card/context before returning the VFS cleanup result. */
    tf_mounted_card = NULL;
    tf_cleanup_pending = err != ESP_OK;
    xSemaphoreGiveRecursive(mutex);
    return err;
}

static esp_err_t tf_wait_ready(sdmmc_card_t *card, TickType_t start, uint32_t timeout_ms)
{
    for (;;) {
        uint32_t status = 0;
        const esp_err_t err = sdmmc_send_cmd_send_status(card, &status);
        if (err != ESP_OK) return err;
        // Accept only a quiet memory-card status. Error/unknown status flags
        // must not be mistaken for a completed programming cycle.
        const uint32_t allowed = MMC_R1_READY_FOR_DATA | MMC_R1_CURRENT_STATE_MASK | MMC_R1_APP_CMD;
        if (status & ~allowed) return ESP_ERR_INVALID_RESPONSE;
        if (sdmmc_ready_for_data(status)) return ESP_OK;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
}

esp_err_t vibe_pod_tf_prepare_shutdown(uint32_t timeout_ms)
{
    if (!vibe_pod_power_shutdown_pending()) return ESP_ERR_INVALID_STATE;
    SemaphoreHandle_t mutex = tf_take_lock();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (!tf_mounted_card) {
        const esp_err_t err = tf_io_error != ESP_OK ? tf_io_error :
                              tf_cleanup_pending ? ESP_ERR_INVALID_STATE : ESP_OK;
        xSemaphoreGiveRecursive(mutex);
        return err;
    }
    esp_err_t err = tf_io_error;
    sdmmc_card_t *card = tf_mounted_card;
    xSemaphoreGiveRecursive(mutex);
    if (err != ESP_OK) return err;
    err = vibe_pod_tf_vfs_freeze(tf_mount_path);
    const TickType_t start = xTaskGetTickCount();
    vibe_pod_tf_shutdown_status_t status = {0};
    while (err == ESP_OK || err == ESP_ERR_NOT_FINISHED) {
        err = vibe_pod_tf_vfs_seal(tf_mount_path, &status);
        if (err != ESP_ERR_NOT_FINISHED) break;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    if (err != ESP_OK) return err;
    mutex = tf_take_lock();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (tf_mounted_card != card || tf_io_error != ESP_OK) {
        err = tf_io_error != ESP_OK ? tf_io_error : ESP_ERR_INVALID_STATE;
    } else {
        tf_shutdown_sealed = true;
        err = tf_wait_ready(card, start, timeout_ms);
        if (err == ESP_OK) err = vibe_pod_tf_vfs_detach(tf_mount_path);
        if (err == ESP_OK) err = tf_io_error;
        if (err == ESP_OK) err = tf_wait_ready(card, start, timeout_ms);
    }
    // Retain the generic VFS entry, context and host until power is removed.
    // A late generic path lookup must reach a live sealed gate, not freed memory.
    xSemaphoreGiveRecursive(mutex);
    return err;
}
