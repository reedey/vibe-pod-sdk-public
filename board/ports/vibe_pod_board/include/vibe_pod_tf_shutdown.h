#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t open_files;
    size_t open_dirs;
    size_t active_ops;
    bool frozen;
    bool sealed;
    bool detached;
    int sync_errno; /* sticky first fsync/close/closedir failure, zero if none */
} vibe_pod_tf_shutdown_status_t;

/* Freeze new VFS path operations on exactly this mounted base path. Existing
 * FILE/fd and DIR operations may finish, fsync and close. Idempotent. */
esp_err_t vibe_pod_tf_vfs_freeze(const char *base_path);

/* Snapshot only: do not infer unmount permission from zero counters here. */
esp_err_t vibe_pod_tf_vfs_status(const char *base_path, vibe_pod_tf_shutdown_status_t *status);

/* Atomically seal a frozen volume only after every handle and operation drains.
 * ESP_ERR_NOT_FINISHED means busy; ESP_FAIL means a sticky sync/close failure.
 * ESP_OK seals the gate against ALL callbacks.
 * Only after ESP_OK, and no BSP I/O fault, may the owner unmount the card.
 * No waiting, unmount or power transition occurs in these APIs. */
esp_err_t vibe_pod_tf_vfs_seal(const char *base_path, vibe_pod_tf_shutdown_status_t *status);

/* One-way shutdown detach: only after seal and successful I/O/READY checks by
 * the BSP owner holding its recursive TF transaction mutex. Calls only
 * f_mount(NULL, drive, 0), retaining generic VFS entry, ctx, diskio and card.
 * No destructive VFS unregister, host deinit or card free occurs here.
 * Success is idempotent. Once attempted, thaw/unregister are forbidden even if
 * f_mount failed; retain the context and do not report safe poweroff on error.
 */
esp_err_t vibe_pod_tf_vfs_detach(const char *base_path);

/* Abort a shutdown before destructive unmount starts; allow operations again.
 * Only before detach is attempted. Does not clear sync_errno. */
esp_err_t vibe_pod_tf_vfs_thaw(const char *base_path);

/* These APIs guard FatFs VFS entry points, including third-party stdio/DIR use.
 * Quiesce callers first: the stock generic VFS dispatcher does not
 * pin its entry before reaching this gate. Seal alone cannot protect a thread
 * paused between generic path lookup and FatFs callback admission. The detach
 * path deliberately retains that entry/context until PMU poweroff: late calls
 * can reach the sealed gate without touching freed state. Do not unregister,
 * deinit, thaw or remount after detach, or claim a generic VFS lifetime fix.
 * Raw FatFs f_* calls or direct block-device access bypass the VFS and must be
 * stopped by their owner. A failed timeout/fault must never imply safe poweroff. */

#ifdef __cplusplus
}
#endif
