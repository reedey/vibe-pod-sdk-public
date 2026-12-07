#include "vibe_pod_board.h"
#include "vibe_pod_app_storage.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_rom_crc.h"

enum {
    SAVE_NAME_MAX = 32,
    SAVE_PATH_CAPACITY = VIBE_POD_APP_DATA_PATH_CAPACITY + sizeof("/.save-.tmp") + SAVE_NAME_MAX,
    GENERATION_OFFSET = 4,
    LENGTH_OFFSET = 12,
    CRC_OFFSET = 16,
    HEADER_SIZE = 20,
};

static const uint8_t save_magic[] = {'V', 'P', 'S', '1'};

typedef struct {
    uint64_t generation;
    uint32_t length;
    uint32_t crc;
} save_record_t;

typedef struct {
    char path[SAVE_PATH_CAPACITY];
    save_record_t record;
    esp_err_t status;
} save_slot_t;

static bool valid_name(const char *name)
{
    if (!name || !*name) return false;
    const size_t length = strnlen(name, SAVE_NAME_MAX + 1);
    if (length > SAVE_NAME_MAX) return false;
    for (size_t i = 0; i < length; ++i) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static uint64_t read_le(const uint8_t *bytes, size_t length)
{
    uint64_t value = 0;
    for (size_t i = 0; i < length; ++i) value |= (uint64_t)bytes[i] << (i * 8);
    return value;
}

static void write_le(uint8_t *bytes, size_t length, uint64_t value)
{
    for (size_t i = 0; i < length; ++i) bytes[i] = (uint8_t)(value >> (i * 8));
}

static bool same_record(const save_record_t *a, const save_record_t *b)
{
    return a->generation == b->generation && a->length == b->length && a->crc == b->crc;
}

static esp_err_t read_bytes(FILE *file, void *out, size_t length)
{
    if (fread(out, 1, length, file) == length) return ESP_OK;
    return ferror(file) ? ESP_FAIL : ESP_ERR_INVALID_CRC;
}

static esp_err_t read_payload(FILE *file, uint8_t *out, size_t capacity, save_record_t *record)
{
    uint8_t header[HEADER_SIZE];
    esp_err_t err = read_bytes(file, header, sizeof(header));
    if (err != ESP_OK) return err;
    if (memcmp(header, save_magic, sizeof(save_magic))) return ESP_ERR_INVALID_CRC;
    const save_record_t parsed = {
        .generation = read_le(header + GENERATION_OFFSET, LENGTH_OFFSET - GENERATION_OFFSET),
        .length = (uint32_t)read_le(header + LENGTH_OFFSET, CRC_OFFSET - LENGTH_OFFSET),
        .crc = (uint32_t)read_le(header + CRC_OFFSET, HEADER_SIZE - CRC_OFFSET),
    };
    if (!parsed.generation || parsed.length > UINT32_MAX - HEADER_SIZE) return ESP_ERR_INVALID_CRC;
    if (out && parsed.length > capacity) return ESP_ERR_INVALID_SIZE;

    uint32_t crc = esp_rom_crc32_le(0, header, CRC_OFFSET);
    uint8_t chunk[512];
    for (uint32_t offset = 0; offset < parsed.length;) {
        const uint32_t left = parsed.length - offset;
        const uint32_t count = left < sizeof(chunk) ? left : sizeof(chunk);
        err = read_bytes(file, chunk, count);
        if (err != ESP_OK) return err;
        crc = esp_rom_crc32_le(crc, chunk, count);
        if (out) memcpy(out + offset, chunk, count);
        offset += count;
    }
    const int extra = fgetc(file);
    if (ferror(file)) return ESP_FAIL;
    if (extra != EOF || crc != parsed.crc) return ESP_ERR_INVALID_CRC;
    *record = parsed;
    return ESP_OK;
}

static esp_err_t read_slot(const char *path, void *out, size_t capacity, save_record_t *record)
{
    FILE *file = fopen(path, "rb");
    if (!file) return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    const esp_err_t err = read_payload(file, out, capacity, record);
    if (fclose(file) && err == ESP_OK) return ESP_FAIL;
    return err;
}

static int inspect_slots(const char *directory, const char *name, save_slot_t slots[2])
{
    int latest = -1;
    for (int i = 0; i < 2; ++i) {
        snprintf(slots[i].path, sizeof(slots[i].path), "%s/.save-%s.%d", directory, name, i);
        slots[i].status = read_slot(slots[i].path, NULL, 0, &slots[i].record);
        if (slots[i].status == ESP_OK &&
            (latest < 0 || slots[i].record.generation > slots[latest].record.generation)) {
            latest = i;
        }
    }
    return latest;
}

static esp_err_t write_pending(const char *path, const void *data, save_record_t *record)
{
    uint8_t header[HEADER_SIZE];
    memcpy(header, save_magic, sizeof(save_magic));
    write_le(header + GENERATION_OFFSET, LENGTH_OFFSET - GENERATION_OFFSET, record->generation);
    write_le(header + LENGTH_OFFSET, CRC_OFFSET - LENGTH_OFFSET, record->length);
    record->crc = esp_rom_crc32_le(0, header, CRC_OFFSET);
    if (record->length) record->crc = esp_rom_crc32_le(record->crc, data, record->length);
    write_le(header + CRC_OFFSET, HEADER_SIZE - CRC_OFFSET, record->crc);

    FILE *file = fopen(path, "wb");
    if (!file) return ESP_FAIL;
    esp_err_t err = ESP_OK;
    if (fwrite(header, 1, sizeof(header), file) != sizeof(header) ||
        (record->length && fwrite(data, 1, record->length, file) != record->length) ||
        fflush(file) || fsync(fileno(file))) {
        err = ESP_FAIL;
    }
    if (fclose(file) && err == ESP_OK) err = ESP_FAIL;
    return err;
}

static esp_err_t store_save(const char *directory, const char *name, const void *data, uint32_t length)
{
    save_slot_t slots[2] = {0};
    const int latest = inspect_slots(directory, name, slots);
    esp_err_t err = vibe_pod_tf_io_error();
    if (err != ESP_OK) return err;
    for (int i = 0; i < 2; ++i) {
        err = slots[i].status;
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND && err != ESP_ERR_INVALID_CRC) return err;
    }

    const uint64_t generation = latest < 0 ? 0 : slots[latest].record.generation;
    if (generation == UINT64_MAX) return ESP_ERR_INVALID_STATE;
    save_record_t expected = {.generation = generation + 1, .length = length};
    char pending[SAVE_PATH_CAPACITY];
    snprintf(pending, sizeof(pending), "%s/.save-%s.tmp", directory, name);
    err = write_pending(pending, data, &expected);
    if (err != ESP_OK) return err;

    save_record_t readback;
    err = read_slot(pending, NULL, 0, &readback);
    if (err != ESP_OK) return err;
    if (!same_record(&expected, &readback)) return ESP_ERR_INVALID_CRC;
    err = vibe_pod_tf_io_error();
    if (err != ESP_OK) return err;

    // Commit to the other file. The last validated generation stays in place.
    const char *target = slots[latest == 0 ? 1 : 0].path;
    if (unlink(target) && errno != ENOENT) return ESP_FAIL;
    err = vibe_pod_tf_io_error();
    if (err != ESP_OK) return err;
    if (rename(pending, target)) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t load_save(const char *directory, const char *name, void *out, size_t capacity, size_t *size)
{
    save_slot_t slots[2] = {0};
    const int latest = inspect_slots(directory, name, slots);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (latest < 0) {
        for (int i = 0; i < 2; ++i) {
            if (slots[i].status == ESP_FAIL) return ESP_FAIL;
            if (slots[i].status == ESP_ERR_INVALID_CRC) err = ESP_ERR_INVALID_CRC;
        }
        return err;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        const save_slot_t *slot = &slots[latest ^ attempt];
        if (slot->status != ESP_OK) continue;
        if (slot->record.length > capacity) {
            *size = slot->record.length;
            return ESP_ERR_INVALID_SIZE;
        }
        save_record_t actual;
        err = read_slot(slot->path, out, capacity, &actual);
        if (err == ESP_OK) {
            if (same_record(&actual, &slot->record)) {
                *size = actual.length;
                return ESP_OK;
            }
            err = ESP_ERR_INVALID_CRC;
        }
    }
    return err;
}

esp_err_t vibe_pod_app_save(const char *name, const void *data, size_t size)
{
    if (!valid_name(name) || (!data && size)) return ESP_ERR_INVALID_ARG;
    if (size > UINT32_MAX - HEADER_SIZE) return ESP_ERR_INVALID_SIZE;
    char directory[VIBE_POD_APP_DATA_PATH_CAPACITY];
    esp_err_t err = vibe_pod_app_storage_begin(directory, sizeof(directory), true);
    if (err != ESP_OK) return err;
    err = store_save(directory, name, data, (uint32_t)size);
    const esp_err_t io_error = vibe_pod_tf_io_error();
    vibe_pod_app_storage_end();
    return io_error != ESP_OK ? io_error : err;
}

esp_err_t vibe_pod_app_load(const char *name, void *data, size_t capacity, size_t *size)
{
    if (!size) return ESP_ERR_INVALID_ARG;
    *size = 0;
    if (!valid_name(name) || (!data && capacity)) return ESP_ERR_INVALID_ARG;
    char directory[VIBE_POD_APP_DATA_PATH_CAPACITY];
    esp_err_t err = vibe_pod_app_storage_begin(directory, sizeof(directory), false);
    if (err != ESP_OK) return err;
    err = load_save(directory, name, data, capacity, size);
    vibe_pod_app_storage_end();
    return err;
}
