"""Exercise the BSP TF directory and save APIs on the host with injected I/O faults."""

from pathlib import Path
import subprocess
import tempfile

COMPONENT = Path(__file__).resolve().parents[1] / "board/ports/vibe_pod_board"

ERRORS = r'''
#pragma once
typedef int esp_err_t;
enum {
    ESP_OK, ESP_FAIL, ESP_ERR_INVALID_ARG, ESP_ERR_NO_MEM, ESP_ERR_INVALID_SIZE,
    ESP_ERR_INVALID_STATE, ESP_ERR_NOT_FOUND, ESP_ERR_INVALID_CRC,
};
'''
BOARD = r'''
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
esp_err_t vibe_pod_tf_io_error(void);
esp_err_t vibe_pod_app_save(const char *, const void *, size_t);
esp_err_t vibe_pod_app_load(const char *, void *, size_t, size_t *);
'''
CRC = r'''
#pragma once
#include <zlib.h>
static inline uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *data, uint32_t size)
{
    return (uint32_t)crc32(crc, data, size);
}
'''
SETUP = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vibe_pod_board.h"
#include "vibe_pod_app_storage.h"

typedef int SemaphoreHandle_t;
static char tf_mount_path[16] = "card";
static bool tf_mounted_card, tf_shutdown_sealed, tf_app_storage_active;
static esp_err_t tf_io_error;
static int owners, locks;
static esp_err_t vibe_pod_power_activity_begin(void) { owners++; return ESP_OK; }
static void vibe_pod_power_activity_end(void) { assert(owners > 0); owners--; }
static int tf_take_lock(void) { assert(!locks++); return 1; }
static void xSemaphoreGiveRecursive(int lock) { assert(lock && locks == 1); locks--; }

esp_err_t vibe_pod_tf_io_error(void)
{
    return tf_io_error != ESP_OK ? tf_io_error : tf_mounted_card ? ESP_OK : ESP_ERR_INVALID_STATE;
}

enum { NORMAL, FAIL_SYNC, CORRUPT_AFTER_SYNC, FAIL_RENAME };
static int fault;

int test_sync(int fd)
{
    int result = fsync(fd);
    if (result) return result;
    if (fault == FAIL_SYNC) {
        tf_io_error = ESP_FAIL;
        errno = EIO;
        return -1;
    }
    if (fault == CORRUPT_AFTER_SYNC) {
        assert(pwrite(fd, "!", 1, 20) == 1);
        return fsync(fd);
    }
    return 0;
}

int test_rename(const char *from, const char *to)
{
    if (fault == FAIL_RENAME) {
        errno = EIO;
        return -1;
    }
    return rename(from, to);
}
'''
CHECK = r'''
static void check_save(const void *expected, size_t expected_size)
{
    char bytes[768];
    size_t size;
    assert(vibe_pod_app_load("progress", bytes, sizeof(bytes), &size) == ESP_OK);
    assert(size == expected_size && !memcmp(bytes, expected, size));
    assert(!owners && !locks && !tf_app_storage_active);
}

int main(void)
{
    assert(!mkdir("card", 0700));
    char directory[64] = "invalid";
    size_t size = 77;
    assert(vibe_pod_app_data_dir(directory, sizeof(directory)) == ESP_ERR_INVALID_STATE && !directory[0]);
    tf_mounted_card = true;
    assert(vibe_pod_app_load("progress", NULL, 0, &size) == ESP_ERR_NOT_FOUND && size == 0);
    assert(vibe_pod_app_save("../progress", "1", 1) == ESP_ERR_INVALID_ARG);
    assert(vibe_pod_app_data_dir(directory, 5) == ESP_ERR_INVALID_SIZE && access("card/apps", F_OK) != 0);
    assert(vibe_pod_app_data_dir(directory, sizeof(directory)) == ESP_OK);
    assert(!strcmp(directory, "card/apps/terra-observatory/data"));
    FILE *legacy = fopen("card/apps/terra-observatory/data/progress", "wb");
    assert(legacy && fputs("42", legacy) >= 0 && !fclose(legacy));

    const char first[] = {'4', '\0', '2'};
    char second[700];
    memset(second, 'x', sizeof(second));
    assert(vibe_pod_app_save("progress", first, sizeof(first)) == ESP_OK);
    assert(vibe_pod_app_save("progress", second, sizeof(second)) == ESP_OK);
    assert(vibe_pod_app_load("progress", NULL, 0, &size) == ESP_ERR_INVALID_SIZE && size == sizeof(second));
    check_save(second, sizeof(second));

    tf_app_storage_active = true;
    assert(vibe_pod_app_save("progress", first, sizeof(first)) == ESP_ERR_INVALID_STATE);
    tf_app_storage_active = false;

    fault = FAIL_SYNC;
    assert(vibe_pod_app_save("progress", first, sizeof(first)) == ESP_FAIL);
    check_save(second, sizeof(second));
    assert(vibe_pod_app_data_dir(directory, sizeof(directory)) == ESP_FAIL && !directory[0]);
    tf_io_error = ESP_OK;

    fault = CORRUPT_AFTER_SYNC;
    assert(vibe_pod_app_save("progress", first, sizeof(first)) == ESP_ERR_INVALID_CRC);
    check_save(second, sizeof(second));

    FILE *newest = fopen("card/apps/terra-observatory/data/.save-progress.1", "ab");
    assert(newest && fputc('!', newest) >= 0 && !fclose(newest));
    check_save(first, sizeof(first));

    fault = FAIL_RENAME;
    assert(vibe_pod_app_save("progress", second, sizeof(second)) == ESP_FAIL);
    check_save(first, sizeof(first));
    fault = NORMAL;
    assert(vibe_pod_app_save("progress", second, sizeof(second)) == ESP_OK);
    check_save(second, sizeof(second));

    assert(vibe_pod_app_save("empty", NULL, 0) == ESP_OK);
    assert(vibe_pod_app_load("empty", NULL, 0, &size) == ESP_OK && size == 0);
    legacy = fopen("card/apps/terra-observatory/data/progress", "rb");
    assert(legacy && fgetc(legacy) == '4' && !fclose(legacy));
    assert(!owners && !locks && !tf_app_storage_active);
    return 0;
}
'''

if __name__ == "__main__":
    source = (COMPONENT / "vibe_pod_board.c").read_text()
    start = source.index("void vibe_pod_app_storage_end(")
    helpers = source[start:source.index("\n#endif", start)]
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder)
        (path / "esp_err.h").write_text(ERRORS)
        (path / "esp_vfs.h").write_text("#define ESP_VFS_PATH_MAX 15\n")
        (path / "vibe_pod_board.h").write_text(BOARD)
        (path / "esp_rom_crc.h").write_text(CRC)
        (path / "data.c").write_text(SETUP + helpers + CHECK)
        flags = [
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_POSIX_C_SOURCE=200809L",
            '-DVIBEPOD_APP_ID="terra-observatory"', "-I", str(path), "-I", str(COMPONENT),
        ]
        subprocess.run(
            flags + ["-Dfsync=test_sync", "-Drename=test_rename", "-c",
                     str(COMPONENT / "vibe_pod_app_save.c"), "-o", "save.o"],
            cwd=path, check=True,
        )
        subprocess.run(flags + ["data.c", "save.o", "-lz", "-o", "data"], cwd=path, check=True)
        subprocess.run(["./data"], cwd=path, check=True)
    print("SDK TF data and saves passed: read-only lookup, durable writes, rollback, and retry.")
