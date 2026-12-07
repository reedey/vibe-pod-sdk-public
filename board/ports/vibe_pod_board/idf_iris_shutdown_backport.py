#!/usr/bin/env python3
"""Generate a checked build-local ESP-Iris file shutdown barrier.

The pinned upstream source remains untouched. Changes serialize admission with
shutdown, preserve the worker's natural STOP cleanup, and propagate failures.
This barrier does not stop downloads, Flash updates, or other TF file owners.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


BASE_REVISION = "be151ae047014e79a9c7ae0092dd203844499003"
ORIGINAL_SHA256 = "133e8f7648ba12e3a3a2298265d0a8d0ae48280dbd5c35b08c72451e15ed6570"
PATCHED_SHA256 = "4a8a56468bcaf5b5bd2d602adae2668580863a097a1e014df08a64fdd3ee305c"
PATCH_LEVEL = "vibepod-iris-shutdown-v1"

STATE = r'''
/* Vibe Pod: one-way, checked shutdown; no filesystem access from the caller. */
static atomic_bool s_shutdown_requested = ATOMIC_VAR_INIT(false);
static atomic_uint s_shutdown_api_users = ATOMIC_VAR_INIT(0);
static atomic_bool s_shutdown_worker_live = ATOMIC_VAR_INIT(false);
static atomic_uintptr_t s_shutdown_worker_id = ATOMIC_VAR_INIT(0);
static atomic_bool s_shutdown_coordinator = ATOMIC_VAR_INIT(false);
static atomic_bool s_shutdown_stop_queued = ATOMIC_VAR_INIT(false);
static atomic_bool s_shutdown_unclean = ATOMIC_VAR_INIT(false);
static atomic_int s_shutdown_close_errno = ATOMIC_VAR_INIT(0);

static bool shutdown_api_enter(void)
{
    atomic_fetch_add(&s_shutdown_api_users, 1);
    if (atomic_load(&s_shutdown_requested)) {
        atomic_fetch_sub(&s_shutdown_api_users, 1);
        return false;
    }
    return true;
}

static void shutdown_api_leave(void)
{
    atomic_fetch_sub(&s_shutdown_api_users, 1);
}

static void shutdown_record_close_error(int error)
{
    const int saved_errno = errno;
    int expected = 0;
    if (atomic_compare_exchange_strong(&s_shutdown_close_errno, &expected,
                                       error ? error : EIO)) {
        ESP_LOGE("vibe_iris_shutdown", "file cleanup failed errno=%d", error);
    }
    errno = saved_errno;
}
'''

QUIESCE = r'''

esp_err_t vibe_pod_iris_files_quiesce(uint32_t timeout_ms)
{
    const uintptr_t self = (uintptr_t)xTaskGetCurrentTaskHandle();
    if (self != 0 && atomic_load(&s_shutdown_worker_id) == self)
        return ESP_ERR_INVALID_STATE;
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_shutdown_coordinator, &expected, true))
        return ESP_ERR_INVALID_STATE;
    atomic_store(&s_shutdown_requested, true);
    const int64_t started = esp_timer_get_time();
    esp_err_t result;
    for (;;) {
        /* All callers that observed open admission must leave before STOP.
         * This includes a submit just before its queue send and session_end
         * just before its queue overwrite. No accepted operation is discarded. */
        if (atomic_load(&s_shutdown_api_users) == 0) {
            if (atomic_load(&s_shutdown_unclean)) {
                result = ESP_FAIL;
                break;
            }
            if (!atomic_load(&s_shutdown_worker_live)) {
                result = atomic_load(&s_shutdown_close_errno) ? ESP_FAIL : ESP_OK;
                break;
            }
            if (!atomic_load(&s_shutdown_stop_queued) && s_work_queue != NULL) {
                const iris_file_work_t stop = {.kind = IRIS_FILE_WORK_STOP};
                if (xQueueSend(s_work_queue, &stop, 0) == pdTRUE)
                    atomic_store(&s_shutdown_stop_queued, true);
            }
        }
        if (esp_timer_get_time() - started >= (int64_t)timeout_ms * 1000) {
            result = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(1);
    }
    atomic_store(&s_shutdown_coordinator, false);
    return result;
}
'''


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("shutdown backport context must occur exactly once: " + old[:70])
    return source.replace(old, new, 1)


def wrap(source, signature, call, rejected, name):
    source = replace_once(source, signature, signature.replace(name + "(", name + "_unfenced(", 1))
    return source + "\n" + signature + "\n{\n" + rejected + "\n    " + call + "\n}\n"


def transform(data):
    if hashlib.sha256(data).hexdigest() != ORIGINAL_SHA256:
        raise ValueError("original Iris source SHA256 differs; use pinned unmodified ESP-Iris")
    source = data.decode("utf-8")
    source = replace_once(source, '#include "esp_random.h"', '#include "esp_random.h"\n#include "esp_timer.h"\n#include "esp_log.h"')
    source = replace_once(source, 'static uint32_t s_allocated_bytes;', 'static uint32_t s_allocated_bytes;\n' + STATE)
    source = replace_once(source, '        closedir(handle->directory);',
                          '        if (closedir(handle->directory) != 0) shutdown_record_close_error(errno);')
    source = replace_once(source, '        close(handle->fd);',
                          '        if (close(handle->fd) != 0) shutdown_record_close_error(errno);')
    source = replace_once(source, '        (void)unlink(handle->temp_path);',
                          '        if (unlink(handle->temp_path) != 0 && errno != ENOENT)\n'
                          '            shutdown_record_close_error(errno);')
    source = replace_once(source, '    iris_file_task_context_t *context = argument;',
                          '    atomic_store(&s_shutdown_worker_id, (uintptr_t)xTaskGetCurrentTaskHandle());\n'
                          '    iris_file_task_context_t *context = argument;')
    source = replace_once(source, '    if (status == ESP_IRIS_FILE_STATUS_OK && fsync(handle->fd) != 0) {\n        status = status_from_errno(errno);',
                          '    if (status == ESP_IRIS_FILE_STATUS_OK && fsync(handle->fd) != 0) {\n'
                          '        shutdown_record_close_error(errno);\n        status = status_from_errno(errno);')
    source = replace_once(source, '        if (close(handle->fd) != 0 && status == ESP_IRIS_FILE_STATUS_OK) {\n            status = status_from_errno(errno);\n        }',
                          '        if (close(handle->fd) != 0) {\n'
                          '            shutdown_record_close_error(errno);\n'
                          '            if (status == ESP_IRIS_FILE_STATUS_OK) status = status_from_errno(errno);\n        }')
    source = replace_once(source, '    close_handle(&context->handle);\n    s_file_task = NULL;',
                          '    close_handle(&context->handle);\n    s_file_task = NULL;\n'
                          '    atomic_store(&s_shutdown_worker_id, 0);\n'
                          '    atomic_store(&s_shutdown_worker_live, false);')
    source = replace_once(source, '    if (xTaskCreate(file_task, "iris_files",',
                          '    atomic_store(&s_shutdown_worker_live, true);\n'
                          '    if (xTaskCreate(file_task, "iris_files",')
    source = replace_once(source, '        iris_files_deinit();\n        return ESP_ERR_NO_MEM;\n    }\n    const uint32_t heap_after',
                          '        atomic_store(&s_shutdown_worker_live, false);\n'
                          '        iris_files_deinit();\n        return ESP_ERR_NO_MEM;\n    }\n    const uint32_t heap_after')
    source = replace_once(source, '        if (s_file_task != NULL) {\n            vTaskDelete(s_file_task);',
                          '        if (s_file_task != NULL) {\n'
                          '            if (atomic_load(&s_shutdown_requested)) return;\n'
                          '            atomic_store(&s_shutdown_unclean, true);\n'
                          '            vTaskDelete(s_file_task);\n'
                          '            atomic_store(&s_shutdown_worker_live, false);')
    # Every API that can publish work, reset queues, create or destroy the worker
    # participates in the gate. The check occurs after increment: shutdown cannot
    # observe zero users while a caller has already passed an earlier check.
    source = wrap(source, 'esp_err_t iris_files_init(iris_runtime_t *runtime)',
                  'esp_err_t result = iris_files_init_unfenced(runtime);\n    shutdown_api_leave();\n    return result;',
                  '    if (!shutdown_api_enter()) return ESP_ERR_INVALID_STATE;', 'iris_files_init')
    source = wrap(source, 'void iris_files_deinit(void)',
                  'iris_files_deinit_unfenced();\n    shutdown_api_leave();',
                  '    if (!shutdown_api_enter()) return;', 'iris_files_deinit')
    source = wrap(source, 'void iris_files_session_end(uint32_t session_id)',
                  'iris_files_session_end_unfenced(session_id);\n    shutdown_api_leave();',
                  '    if (!shutdown_api_enter()) return;', 'iris_files_session_end')
    source = wrap(source, 'bool iris_files_handle_frame(iris_runtime_t *runtime,\n                             const iris_decoded_frame_t *frame)',
                  'bool result = iris_files_handle_frame_unfenced(runtime, frame);\n    shutdown_api_leave();\n    return result;',
                  '    if (frame->header.channel != ESP_IRIS_CHANNEL_FILE) return false;\n'
                  '    if (!shutdown_api_enter()) {\n'
                  '        immediate_status(runtime, frame, ESP_IRIS_FILE_STATUS_BUSY);\n'
                  '        return true;\n    }', 'iris_files_handle_frame')
    return (source + QUIESCE).encode("utf-8")


def patched_source(data):
    result = transform(data)
    if hashlib.sha256(result).hexdigest() != PATCHED_SHA256:
        raise ValueError("patched Iris source SHA256 differs")
    return result


def generate(iris, output):
    iris, output = iris.resolve(), output.resolve()
    checkout = Path(subprocess.run(["git", "-C", str(iris), "rev-parse", "--show-toplevel"],
                    check=True, text=True, capture_output=True).stdout.strip()).resolve()
    if output == checkout or checkout in output.parents:
        raise ValueError("shutdown backport output must be outside the Iris checkout")
    revision = subprocess.run(["git", "-C", str(iris), "rev-parse", "HEAD"],
                    check=True, text=True, capture_output=True).stdout.strip()
    if revision != BASE_REVISION:
        raise ValueError(f"shutdown backport requires ESP-Iris {BASE_REVISION}, got {revision}")
    result = patched_source((iris / "src/esp_iris_files.c").read_bytes())
    output.mkdir(parents=True, exist_ok=True)
    target = output / "esp_iris_files.c"
    if not target.is_file() or target.read_bytes() != result:
        target.write_bytes(result)
    evidence = {"base_revision": revision, "patch_level": PATCH_LEVEL,
                "original_sha256": ORIGINAL_SHA256, "patched_sha256": PATCHED_SHA256}
    (output / "iris-shutdown-backport.json").write_text(json.dumps(evidence, indent=2) + "\n")
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iris", required=True, type=Path, help="esp_iris component directory")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.iris, args.output)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Vibe Pod Iris shutdown backport rejected: {error}\n")
    print(PATCH_LEVEL)


if __name__ == "__main__":
    main()
