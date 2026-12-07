#include "vibe_pod_board.h"

#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "vibe_pod_levels.h"

static const char *TAG = "vibe_audio";
static const char *const VOLUME_KEY = "volume";
enum {
    DAC_RESET = GPIO_NUM_53, DAC_ADDR = 0x30, DAC_ID = 0x43131,
    DAC_SYSTEM_CLOCK = 0x010006, DAC_POWER = 0x020000,
    DAC_STATUS = 0x0F0000, DAC_IRQ_MASK = 0x0F0010,
    DAC_PCM_VOL_B = 0x090001, DAC_PCM_SIGNAL = 0x090003,
    DAC_XTAL_READY = 0x10, DAC_XTAL_ERROR = 0x08, DAC_PDN_DONE = 0x01,
    DAC_PCM_ENABLED = 0xEC, DAC_MUTE = 0x03, DAC_ALL_DOWN = 0xFE, DAC_XTAL_ON = 0xF6,
    DAC_ASP_ON = 0xB6, DAC_HEADPHONE_ON = 0xA6,
    I2C_TIMEOUT = 40,
};

typedef struct {
    uint32_t reg;
    uint8_t value;
} dac_setting_t;

static i2c_master_bus_handle_t dac_bus;
static i2c_master_dev_handle_t dac;
static i2s_chan_handle_t playback;
static i2s_chan_handle_t mic;
static int master_volume = -1;
static unsigned playback_attenuation;

static esp_err_t dac_read(uint32_t reg, uint8_t *data, size_t len)
{
    const uint8_t addr[] = {reg >> 16, reg >> 8, reg, len > 1};
    return i2c_master_transmit_receive(dac, addr, sizeof(addr), data, len, I2C_TIMEOUT);
}

static esp_err_t dac_write(uint32_t reg, uint8_t value)
{
    const uint8_t data[] = {reg >> 16, reg >> 8, reg, 0, value};
    esp_err_t err = i2c_master_transmit(dac, data, sizeof(data), I2C_TIMEOUT);
    if (err != ESP_OK) ESP_LOGW(TAG, "CS43131 register %#lx: %s", (unsigned long)reg,
                               esp_err_to_name(err));
    return err;
}

static esp_err_t dac_connect(void)
{
    if (dac) return ESP_OK;
    const gpio_config_t reset = {.pin_bit_mask = 1ULL << DAC_RESET, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&reset), TAG, "DAC reset GPIO");
    gpio_set_level(DAC_RESET, 0);
    if (!dac_bus) {
        const i2c_master_bus_config_t bus = {
            .i2c_port = I2C_NUM_1, .sda_io_num = GPIO_NUM_55, .scl_io_num = GPIO_NUM_54,
            .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus, &dac_bus), TAG, "DAC I2C");
    }
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = DAC_ADDR, .scl_speed_hz = 400000,
    };
    return i2c_master_bus_add_device(dac_bus, &cfg, &dac);
}

static esp_err_t dac_id(uint32_t *chip_id)
{
    uint8_t id[3];
    esp_err_t err = dac_read(0x010000, id, sizeof(id));
    if (err != ESP_OK) return err;
    *chip_id = ((uint32_t)id[0] << 12) | ((uint32_t)id[1] << 4) | (id[2] >> 4);
    return *chip_id == DAC_ID ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static void dac_reset_release(void)
{
    gpio_set_level(DAC_RESET, 0);
    esp_rom_delay_us(100);
    gpio_set_level(DAC_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(20) + 1);
}

esp_err_t vibe_pod_audio_probe(uint32_t *chip_id)
{
    if (!chip_id) return ESP_ERR_INVALID_ARG;
    ESP_RETURN_ON_ERROR(dac_connect(), TAG, "connect DAC");
    if (playback) return dac_id(chip_id);
    dac_reset_release();
    esp_err_t err = dac_id(chip_id);
    gpio_set_level(DAC_RESET, 0);
    return err;
}

static esp_err_t dac_wait(uint8_t ready, uint8_t fault)
{
    for (int attempt = 0; attempt < 25; ++attempt) {
        uint8_t status;
        esp_err_t err = dac_read(DAC_STATUS, &status, 1);
        if (err != ESP_OK) return err;
        if (status & fault) return ESP_ERR_INVALID_RESPONSE;
        if (status & ready) return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(5) + 1);
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t dac_set_volume(unsigned attenuation_db)
{
    const uint8_t half_db = attenuation_db * 2;
    // INC=1 writes both PCM volume registers in one I2C transaction.
    const uint8_t data[] = {DAC_PCM_VOL_B >> 16, (DAC_PCM_VOL_B >> 8) & 0xff,
                            DAC_PCM_VOL_B & 0xff, 1, half_db, half_db};
    return i2c_master_transmit(dac, data, sizeof(data), I2C_TIMEOUT);
}

static unsigned effective_attenuation(unsigned app_db, unsigned master)
{
    // Apply up to 48 dB of additional attenuation across the master range.
    const unsigned total = app_db + ((VIBE_POD_VOLUME_MAX - master) * 48 + 50) / 100;
    return total > 100 ? 100 : total;
}

unsigned vibe_pod_audio_master_volume(void)
{
    if (master_volume < 0)
        master_volume = vibe_pod_level_load(VOLUME_KEY, 0, VIBE_POD_VOLUME_MAX);
    return master_volume;
}

static esp_err_t apply_master_volume(unsigned percent)
{
    if (!percent) return dac_write(DAC_PCM_SIGNAL, DAC_PCM_ENABLED | DAC_MUTE);
    ESP_RETURN_ON_ERROR(dac_set_volume(effective_attenuation(playback_attenuation, percent)),
                        TAG, "DAC master volume");
    return dac_write(DAC_PCM_SIGNAL, DAC_PCM_ENABLED);
}

esp_err_t vibe_pod_audio_set_master_volume(unsigned percent)
{
    if (percent > VIBE_POD_VOLUME_MAX) return ESP_ERR_INVALID_ARG;
    const unsigned before = vibe_pod_audio_master_volume();
    if (before == percent) return ESP_OK;
    esp_err_t err = playback ? apply_master_volume(percent) : ESP_OK;
    if (err == ESP_OK) err = vibe_pod_level_save(VOLUME_KEY, percent);
    if (err == ESP_OK) master_volume = percent;
    else if (playback) ESP_ERROR_CHECK_WITHOUT_ABORT(apply_master_volume(before));
    return err;
}

// Cirrus DS1155F2, sections 5.7.1 and 7: ASP slave, stereo Philips,
// 24 useful bits in each 32-bit slot, MCLK/BCLK = 8 at 48 kHz.
static esp_err_t dac_start(unsigned attenuation_db, unsigned master)
{
    static const dac_setting_t config[] = {
        {0x01000B, 0x02}, {0x01000C, 0x05}, {0x01000D, 0x03},
        {0x040010, 0x01}, {0x040012, 0x08}, {0x040014, 0x1F}, {0x040016, 0x3F},
        {0x040018, 0x0C}, {0x040019, 0x0A},
        {0x050000, 0x00}, {0x050001, 0x00}, {0x05000A, 0x06}, {0x05000B, 0x0E},
        {DAC_PCM_SIGNAL, DAC_PCM_ENABLED | DAC_MUTE},
        {0x010010, 0x99}, {0x080032, 0x20},
    };

    uint8_t status;
    ESP_RETURN_ON_ERROR(dac_read(DAC_STATUS, &status, 1), TAG, "clear DAC IRQ");
    ESP_RETURN_ON_ERROR(dac_write(DAC_IRQ_MASK, 0xE6), TAG, "unmask clock and power IRQ");
    ESP_RETURN_ON_ERROR(dac_write(DAC_POWER, DAC_XTAL_ON), TAG, "start DAC crystal");
    ESP_RETURN_ON_ERROR(dac_wait(DAC_XTAL_READY, DAC_XTAL_ERROR), TAG, "DAC crystal lock");
    for (size_t i = 0; i < sizeof(config) / sizeof(config[0]); ++i) {
        esp_err_t err = dac_write(config[i].reg, config[i].value);
        if (err != ESP_OK) return err;
    }
    ESP_RETURN_ON_ERROR(dac_set_volume(effective_attenuation(attenuation_db, master)), TAG, "DAC volume");
    ESP_RETURN_ON_ERROR(dac_write(DAC_SYSTEM_CLOCK, 0), TAG, "select direct 24.576 MHz");
    esp_rom_delay_us(200);
    ESP_RETURN_ON_ERROR(dac_write(DAC_POWER, DAC_ASP_ON), TAG, "enable ASP");
    ESP_RETURN_ON_ERROR(dac_write(DAC_POWER, DAC_HEADPHONE_ON), TAG, "enable headphone amp");
    vTaskDelay(pdMS_TO_TICKS(12) + 1);
    ESP_RETURN_ON_ERROR(dac_write(0x080032, 0), TAG, "finish headphone startup");
    ESP_RETURN_ON_ERROR(dac_write(0x010010, 0), TAG, "finish headphone startup");
    return dac_write(DAC_PCM_SIGNAL, master ? DAC_PCM_ENABLED : DAC_PCM_ENABLED | DAC_MUTE);
}

esp_err_t vibe_pod_audio_open(unsigned attenuation_db)
{
    if (attenuation_db > 100) return ESP_ERR_INVALID_ARG;
    if (playback) return ESP_ERR_INVALID_STATE;
    uint32_t chip;
    ESP_RETURN_ON_ERROR(vibe_pod_audio_probe(&chip), TAG, "CS43131 probe");
    const i2s_chan_config_t chan = {
        .id = I2S_NUM_1, .role = I2S_ROLE_MASTER, .dma_desc_num = 4, .dma_frame_num = 240,
        .auto_clear = true, .intr_priority = 0,
    };
    i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(VIBE_POD_PLAYBACK_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_24BIT,
                                                       I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = GPIO_NUM_NC, .bclk = GPIO_NUM_52, .ws = GPIO_NUM_51,
                     .dout = GPIO_NUM_50, .din = GPIO_NUM_NC},
    };
    format.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    esp_err_t err = i2s_new_channel(&chan, &playback, NULL);
    if (err != ESP_OK) return err;
    err = i2s_channel_init_std_mode(playback, &format);
    if (err == ESP_OK) err = i2s_channel_enable(playback);
    if (err == ESP_OK) {
        dac_reset_release();
        err = dac_start(attenuation_db, vibe_pod_audio_master_volume());
        if (err != ESP_OK) {
            gpio_set_level(DAC_RESET, 0);
            i2s_channel_disable(playback);
        }
    }
    if (err != ESP_OK) {
        i2s_del_channel(playback);
        playback = NULL;
    } else {
        playback_attenuation = attenuation_db;
    }
    return err;
}

esp_err_t vibe_pod_audio_set_volume(unsigned attenuation_db)
{
    if (attenuation_db > 100) return ESP_ERR_INVALID_ARG;
    if (!playback) return ESP_ERR_INVALID_STATE;
    const esp_err_t err = dac_set_volume(effective_attenuation(attenuation_db, vibe_pod_audio_master_volume()));
    if (err == ESP_OK) playback_attenuation = attenuation_db;
    return err;
}

esp_err_t vibe_pod_audio_write(const int32_t *stereo, size_t frames,
                              size_t *written_frames, uint32_t timeout_ms)
{
    if (!stereo || !written_frames || !frames || frames > SIZE_MAX / (2 * sizeof(*stereo))) {
        return ESP_ERR_INVALID_ARG;
    }
    *written_frames = 0;
    if (!playback) return ESP_ERR_INVALID_STATE;
    size_t bytes = 0;
    esp_err_t err = i2s_channel_write(playback, stereo, frames * 2 * sizeof(*stereo),
                                      &bytes, timeout_ms);
    *written_frames = bytes / (2 * sizeof(*stereo));
    if (*written_frames && vibe_pod_audio_master_volume()) {
        // PCM24 is left aligned. Ignore silence and very low-level dither so
        // an idle game streaming zeros does not keep the device awake.
        const int32_t quiet = 1 << 16;
        for (size_t i = 0; i < *written_frames * 2; ++i) {
            if (stereo[i] > quiet || stereo[i] < -quiet) {
                vibe_pod_power_note_playback();
                break;
            }
        }
    }
    return err;
}

esp_err_t vibe_pod_audio_close(void)
{
    if (!playback) return ESP_ERR_INVALID_STATE;
    // Keep ASP clocked until Class H power-down completes (DS1155F2 5.6.1).
    esp_err_t err = dac_write(DAC_PCM_SIGNAL, DAC_PCM_ENABLED | DAC_MUTE);
    if (err == ESP_OK) err = dac_write(DAC_POWER, DAC_ASP_ON);
    if (err == ESP_OK) err = dac_wait(DAC_PDN_DONE, 0);
    if (err == ESP_OK) err = dac_write(DAC_POWER, DAC_ALL_DOWN);
    gpio_set_level(DAC_RESET, 0);
    esp_err_t stop = i2s_channel_disable(playback);
    esp_err_t remove = i2s_del_channel(playback);
    if (remove == ESP_OK) playback = NULL;
    return err != ESP_OK ? err : (stop != ESP_OK ? stop : remove);
}

esp_err_t vibe_pod_mic_open(void)
{
    if (mic) return ESP_ERR_INVALID_STATE;
    const i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_pdm_rx_config_t pdm = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(VIBE_POD_MIC_HZ),
        .slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                          I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.clk = GPIO_NUM_6, .din = GPIO_NUM_2},
    };
    pdm.clk_cfg.dn_sample_mode = I2S_PDM_DSR_16S;
    esp_err_t err = i2s_new_channel(&chan, NULL, &mic);
    if (err != ESP_OK) return err;
    err = i2s_channel_init_pdm_rx_mode(mic, &pdm);
    if (err == ESP_OK) err = i2s_channel_enable(mic);
    if (err != ESP_OK) {
        i2s_del_channel(mic);
        mic = NULL;
    }
    return err;
}

esp_err_t vibe_pod_mic_read(int16_t *stereo, size_t frames,
                           size_t *read_frames, uint32_t timeout_ms)
{
    if (!stereo || !read_frames || !frames || frames > SIZE_MAX / (2 * sizeof(*stereo))) {
        return ESP_ERR_INVALID_ARG;
    }
    *read_frames = 0;
    if (!mic) return ESP_ERR_INVALID_STATE;
    size_t bytes = 0;
    esp_err_t err = i2s_channel_read(mic, stereo, frames * 2 * sizeof(*stereo), &bytes, timeout_ms);
    *read_frames = bytes / (2 * sizeof(*stereo));
    return err;
}

esp_err_t vibe_pod_mic_close(void)
{
    if (!mic) return ESP_ERR_INVALID_STATE;
    esp_err_t stop = i2s_channel_disable(mic);
    esp_err_t remove = i2s_del_channel(mic);
    if (remove == ESP_OK) mic = NULL;
    return stop == ESP_OK ? remove : stop;
}
