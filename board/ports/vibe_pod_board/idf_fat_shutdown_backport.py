#!/usr/bin/env python3
"""Generate a SHA-pinned build-local FatFs VFS shutdown gate; never edit IDF."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


BASE_REVISION = "7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe"
RELATIVE = "components/fatfs/vfs/vfs_fat.c"
ORIGINAL_SHA256 = "1eb63b1b0024abc2f114d2889005c7a6132b328685bf66cc3e721848837e6dbe"
PATCHED_SHA256 = "1396825e8427a1d674862d9eaabc7e970e5735a84d9b22016c47c1c4566464f9"
PATCH_LEVEL = "vibepod-fat-vfs-shutdown-v1"

# Name, result type, parameters, arguments, scope, failure result, handle effect.
CALLBACKS = [
    ("write", "ssize_t", "void *ctx, int fd, const void *data, size_t size", "ctx, fd, data, size", "fd", "-1", ""),
    ("read", "ssize_t", "void *ctx, int fd, void *dst, size_t size", "ctx, fd, dst, size", "fd", "-1", ""),
    ("lseek", "off_t", "void *ctx, int fd, off_t offset, int mode", "ctx, fd, offset, mode", "fd", "-1", ""),
    ("pread", "ssize_t", "void *ctx, int fd, void *dst, size_t size, off_t offset", "ctx, fd, dst, size, offset", "fd", "-1", ""),
    ("pwrite", "ssize_t", "void *ctx, int fd, const void *src, size_t size, off_t offset", "ctx, fd, src, size, offset", "fd", "-1", ""),
    ("open", "int", "void *ctx, const char *path, int flags, int mode", "ctx, path, flags, mode", "path", "-1", "open"),
    ("close", "int", "void *ctx, int fd", "ctx, fd", "fd", "-1", "close"),
    ("fstat", "int", "void *ctx, int fd, struct stat *st", "ctx, fd, st", "fd", "-1", ""),
    ("fsync", "int", "void *ctx, int fd", "ctx, fd", "fd", "-1", ""),
    ("fcntl", "int", "void *ctx, int fd, int cmd, int arg", "ctx, fd, cmd, arg", "fd", "-1", ""),
    ("stat", "int", "void *ctx, const char *path, struct stat *st", "ctx, path, st", "path", "-1", ""),
    ("link", "int", "void *ctx, const char *n1, const char *n2", "ctx, n1, n2", "path", "-1", ""),
    ("unlink", "int", "void *ctx, const char *path", "ctx, path", "path", "-1", ""),
    ("rename", "int", "void *ctx, const char *src, const char *dst", "ctx, src, dst", "path", "-1", ""),
    ("opendir", "DIR *", "void *ctx, const char *name", "ctx, name", "path", "NULL", "opendir"),
    ("closedir", "int", "void *ctx, DIR *pdir", "ctx, pdir", "dir", "-1", "closedir"),
    ("readdir", "struct dirent *", "void *ctx, DIR *pdir", "ctx, pdir", "dir", "NULL", ""),
    ("readdir_r", "int", "void *ctx, DIR *pdir, struct dirent *entry, struct dirent **out_dirent", "ctx, pdir, entry, out_dirent", "dir", "errno", ""),
    ("telldir", "long", "void *ctx, DIR *pdir", "ctx, pdir", "dir", "-1", ""),
    ("seekdir", "void", "void *ctx, DIR *pdir, long offset", "ctx, pdir, offset", "dir", "", ""),
    ("mkdir", "int", "void *ctx, const char *name, mode_t mode", "ctx, name, mode", "path", "-1", ""),
    ("rmdir", "int", "void *ctx, const char *name", "ctx, name", "path", "-1", ""),
    ("access", "int", "void *ctx, const char *path, int amode", "ctx, path, amode", "path", "-1", ""),
    ("truncate", "int", "void *ctx, const char *path, off_t length", "ctx, path, length", "path", "-1", ""),
    ("ftruncate", "int", "void *ctx, int fd, off_t length", "ctx, fd, length", "fd", "-1", ""),
    ("utime", "int", "void *ctx, const char *path, const struct utimbuf *times", "ctx, path, times", "path", "-1", ""),
]

PUBLIC_PATHS = [
    ("info", "const char *base_path, uint64_t *out_total_bytes, uint64_t *out_free_bytes", "base_path, out_total_bytes, out_free_bytes"),
    ("create_contiguous_file", "const char *base_path, const char *full_path, uint64_t size, bool alloc_now", "base_path, full_path, size, alloc_now"),
    ("test_contiguous_file", "const char *base_path, const char *full_path, bool *is_contiguous", "base_path, full_path, is_contiguous"),
]

STATE_FIELDS = """    _lock_t vp_call_lock; /* recursive: VFS readdir calls readdir_r */
    size_t vp_active_ops;
    size_t vp_open_files;
    size_t vp_open_dirs;
    bool vp_frozen;
    bool vp_sealed;
    bool vp_detached;
    bool vp_detach_started;
    int vp_sync_errno;
"""

GATE = r'''
/* Vibe Pod build-local extension. The global registry lock never covers I/O.
 * Admission increments active before waiting for the recursive per-volume call
 * lock. Completion releases that call lock before decrementing active, while
 * holding the registry lock. A successful seal can therefore destroy neither
 * a held lock nor a context still referenced by an admitted callback. */
static vfs_fat_ctx_t *vp_live_context(void *candidate)
{
    for (size_t i = 0; i < FF_VOLUMES; ++i)
        if (s_fat_ctxs[i] && s_fat_ctxs[i] == candidate) return s_fat_ctxs[i];
    return NULL;
}

static vfs_fat_ctx_t *vp_enter(void *candidate, bool path_operation)
{
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_live_context(candidate);
    if (!ctx || ctx->vp_sealed || (path_operation && ctx->vp_frozen)) {
        errno = ctx ? EBUSY : ENODEV;
        _lock_release(&vp_registry_lock);
        return NULL;
    }
    ++ctx->vp_active_ops;
    _lock_release(&vp_registry_lock);
    _lock_acquire_recursive(&ctx->vp_call_lock);
    return ctx;
}

static void vp_leave(vfs_fat_ctx_t *ctx, int file_change, int dir_change, int sync_error)
{
    _lock_acquire(&vp_registry_lock);
    if (sync_error && !ctx->vp_sync_errno) ctx->vp_sync_errno = sync_error;
    if (file_change > 0) ++ctx->vp_open_files;
    else if (file_change < 0) { assert(ctx->vp_open_files); --ctx->vp_open_files; }
    if (dir_change > 0) ++ctx->vp_open_dirs;
    else if (dir_change < 0) { assert(ctx->vp_open_dirs); --ctx->vp_open_dirs; }
    _lock_release_recursive(&ctx->vp_call_lock);
    assert(ctx->vp_active_ops);
    --ctx->vp_active_ops;
    _lock_release(&vp_registry_lock);
}

static bool vp_valid_fd(vfs_fat_ctx_t *ctx, int fd)
{
    if (fd >= 0 && (size_t)fd < ctx->max_files && ctx->files[fd].obj.fs) return true;
    errno = EBADF;
    return false;
}

#ifdef CONFIG_VFS_SUPPORT_DIR
static bool vp_valid_dir(vfs_fat_ctx_t *ctx, DIR *directory)
{
    vfs_fat_dir_t *entry;
    SLIST_FOREACH(entry, &ctx->open_dirs, open_dirs_entry)
        if ((DIR *)entry == directory) return true;
    errno = EBADF;
    return false;
}
#endif

static void vp_snapshot(vfs_fat_ctx_t *ctx, vibe_pod_tf_shutdown_status_t *status)
{
    *status = (vibe_pod_tf_shutdown_status_t){
        .open_files = ctx->vp_open_files, .open_dirs = ctx->vp_open_dirs,
        .active_ops = ctx->vp_active_ops, .frozen = ctx->vp_frozen, .sealed = ctx->vp_sealed,
        .detached = ctx->vp_detached,
        .sync_errno = ctx->vp_sync_errno,
    };
}

static vfs_fat_ctx_t *vp_path_context(const char *base_path)
{
    if (!base_path) return NULL;
    size_t index = find_context_index_by_path(base_path);
    return index < FF_VOLUMES ? s_fat_ctxs[index] : NULL;
}

esp_err_t vibe_pod_tf_vfs_freeze(const char *base_path)
{
    if (!base_path) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    if (ctx) ctx->vp_frozen = true;
    _lock_release(&vp_registry_lock);
    return ctx ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t vibe_pod_tf_vfs_status(const char *base_path, vibe_pod_tf_shutdown_status_t *status)
{
    if (!base_path || !status) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    if (ctx) vp_snapshot(ctx, status);
    _lock_release(&vp_registry_lock);
    return ctx ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t vibe_pod_tf_vfs_seal(const char *base_path, vibe_pod_tf_shutdown_status_t *status)
{
    if (!base_path || !status) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (ctx) {
        if (ctx->vp_frozen) {
            result = ESP_ERR_NOT_FINISHED;
            if (ctx->vp_sync_errno) result = ESP_FAIL;
            else if (!ctx->vp_active_ops && !ctx->vp_open_files && !ctx->vp_open_dirs) {
                ctx->vp_sealed = true;
                result = ESP_OK;
            }
        }
        vp_snapshot(ctx, status);
    }
    _lock_release(&vp_registry_lock);
    return result;
}

esp_err_t vibe_pod_tf_vfs_thaw(const char *base_path)
{
    if (!base_path) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    bool allowed = ctx && !ctx->vp_detach_started;
    if (allowed) ctx->vp_frozen = ctx->vp_sealed = false;
    _lock_release(&vp_registry_lock);
    return allowed ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t vibe_pod_tf_vfs_detach(const char *base_path)
{
    if (!base_path) return ESP_ERR_INVALID_ARG;
    /* The BSP owner holds its TF transaction mutex and checks its I/O latch
     * and READY status before entering. Keep FatFs independent of that BSP. */
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (ctx && ctx->vp_sealed && !ctx->vp_active_ops &&
        !ctx->vp_open_files && !ctx->vp_open_dirs) {
        if (ctx->vp_sync_errno) result = ESP_FAIL;
        else if (ctx->vp_detached) result = ESP_OK;
        else if (!ctx->vp_detach_started) {
            /* f_mount(NULL,...,0) performs no disk transaction in pinned
             * FatFs. It discards only the logical FATFS registration, its
             * window and mutex; generic VFS/context/card remain alive. */
            ctx->vp_detach_started = true;
            FRESULT error = f_mount(NULL, ctx->fat_drive, 0);
            if (error == FR_OK) {
                ctx->vp_detached = true;
                result = ESP_OK;
            } else {
                ctx->vp_sync_errno = fresult_to_errno(error);
                if (!ctx->vp_sync_errno) ctx->vp_sync_errno = EIO;
                result = ESP_FAIL;
            }
        }
    }
    _lock_release(&vp_registry_lock);
    return result;
}
'''


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"expected one source anchor: {old[:70]!r}")
    return source.replace(old, new, 1)


def rename_definition(source, name):
    pattern = re.compile(r"\b" + re.escape(name) + r"\([^;{}]*\)\n\{")
    matches = list(pattern.finditer(source))
    if len(matches) != 1:
        raise ValueError(f"expected one definition for {name}")
    match = matches[0]
    return source[:match.start()] + match.group().replace(name, "vp_original_" + name, 1) + source[match.end():]


def callback_wrapper(spec):
    name, result, parameters, arguments, scope, failure, effect = spec
    prefix = "#ifdef CONFIG_VFS_SUPPORT_DIR\n" if name not in {row[0] for row in CALLBACKS[:10]} else ""
    suffix = "#endif\n" if prefix else ""
    returning = "return" + (" " + failure if failure else "") + ";"
    validation = ""
    if scope in ("fd", "dir"):
        call = "vp_valid_fd(guard, fd)" if scope == "fd" else "vp_valid_dir(guard, pdir)"
        validation = f"    if (!{call}) {{ vp_leave(guard, 0, 0, 0); {returning} }}\n"
    invoke = f"vp_original_vfs_fat_{name}({arguments});"
    if result == "void":
        operation = "    " + invoke + "\n    vp_leave(guard, 0, 0, 0);\n"
    else:
        file_change = "value >= 0 ? 1 : 0" if effect == "open" else "-1" if effect == "close" else "0"
        dir_change = "value ? 1 : 0" if effect == "opendir" else "-1" if effect == "closedir" else "0"
        sync_error = "value < 0 ? (errno ? errno : EIO) : 0" if name in ("close", "fsync", "closedir") else "0"
        operation = f"    {result} value = {invoke}\n    vp_leave(guard, {file_change}, {dir_change}, {sync_error});\n    return value;\n"
    return prefix + f"static {result} vfs_fat_{name}({parameters})\n{{\n" + \
        f"    vfs_fat_ctx_t *guard = vp_enter(ctx, {'true' if scope == 'path' else 'false'});\n" + \
        f"    if (!guard) {{ {returning} }}\n" + validation + operation + "}\n" + suffix


def patched_source(data):
    if hashlib.sha256(data).hexdigest() != ORIGINAL_SHA256:
        raise ValueError("original vfs_fat.c SHA256 differs; require pinned unmodified IDF")
    source = data.decode("utf-8")
    source = replace_once(source, '#include "esp_vfs_fat.h"', '#include "esp_vfs_fat.h"\n#include "vibe_pod_tf_shutdown.h"')
    source = replace_once(source, "    FIL files[];", STATE_FIELDS + "    FIL files[];")
    source = replace_once(source, "static vfs_fat_ctx_t* s_fat_ctxs[FF_VOLUMES] = { NULL };",
                          "static _lock_t vp_registry_lock;\nstatic vfs_fat_ctx_t* s_fat_ctxs[FF_VOLUMES] = { NULL };")
    old_lookup = """static size_t find_context_index_by_path(const char* base_path)
{
    for(size_t i=0; i<FF_VOLUMES; i++) {
        if (s_fat_ctxs[i] && !strcmp(s_fat_ctxs[i]->base_path, base_path)) {
            return i;
        }
    }
    return FF_VOLUMES;
}"""
    new_lookup = old_lookup.replace("{\n    for", "{\n    _lock_acquire_recursive(&vp_registry_lock);\n    for", 1)
    new_lookup = new_lookup.replace("            return i;", "            _lock_release_recursive(&vp_registry_lock);\n            return i;", 1)
    new_lookup = new_lookup.replace("    return FF_VOLUMES;", "    _lock_release_recursive(&vp_registry_lock);\n    return FF_VOLUMES;", 1)
    source = replace_once(source, old_lookup, new_lookup)
    source = replace_once(source, "static size_t find_unused_context_index(void)", GATE + "\nstatic size_t find_unused_context_index(void)")
    source = replace_once(source, "    _lock_init(&fat_ctx->lock);", "    _lock_init(&fat_ctx->lock);\n    _lock_init_recursive(&fat_ctx->vp_call_lock);")
    source = replace_once(source, "    _lock_close(&fat_ctx->lock);", "    _lock_close(&fat_ctx->lock);\n    _lock_close_recursive(&fat_ctx->vp_call_lock);")
    names = ["vfs_fat_" + row[0] for row in CALLBACKS]
    names += ["esp_vfs_fat_" + row[0] for row in PUBLIC_PATHS]
    names += ["esp_vfs_fat_register", "esp_vfs_fat_unregister_path"]
    for name in names:
        source = rename_definition(source, name)
    source += "\n/* Vibe Pod guarded VFS callbacks: keep upstream operation bodies unchanged. */\n"
    source += "\n".join(callback_wrapper(spec) for spec in CALLBACKS)
    for name, parameters, arguments in PUBLIC_PATHS:
        invalid = "!base_path"
        if name == "create_contiguous_file":
            invalid += " || !full_path || size == 0"
        elif name == "test_contiguous_file":
            invalid += " || !full_path || !is_contiguous"
        source += f'''
esp_err_t esp_vfs_fat_{name}({parameters})
{{
    if ({invalid}) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    /* Reserve admission before registry unlock; do not race unregistration. */
    if (!ctx || ctx->vp_frozen || ctx->vp_sealed) {{
        _lock_release(&vp_registry_lock);
        return ESP_ERR_INVALID_STATE;
    }}
    ++ctx->vp_active_ops;
    _lock_release(&vp_registry_lock);
    _lock_acquire_recursive(&ctx->vp_call_lock);
    esp_err_t result = vp_original_esp_vfs_fat_{name}({arguments});
    vp_leave(ctx, 0, 0, 0);
    return result;
}}
'''
    source += r'''
esp_err_t esp_vfs_fat_register(const esp_vfs_fat_conf_t *conf, FATFS **out_fs)
{
    if (!conf || !conf->base_path) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    esp_err_t result = vp_original_esp_vfs_fat_register(conf, out_fs);
    _lock_release(&vp_registry_lock);
    return result;
}

esp_err_t esp_vfs_fat_unregister_path(const char *base_path)
{
    if (!base_path) return ESP_ERR_INVALID_ARG;
    _lock_acquire(&vp_registry_lock);
    vfs_fat_ctx_t *ctx = vp_path_context(base_path);
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (ctx && !ctx->vp_detach_started && !ctx->vp_active_ops && !ctx->vp_open_files && !ctx->vp_open_dirs)
        result = vp_original_esp_vfs_fat_unregister_path(base_path);
    _lock_release(&vp_registry_lock);
    return result;
}
'''
    # Public info/contiguous helpers reserve their context before executing the
    # original body. Their repeated path lookup must also serialize with other
    # volumes being unregistered, without holding the registry lock across I/O.
    source = source.replace("_lock_acquire(&vp_registry_lock)", "_lock_acquire_recursive(&vp_registry_lock)")
    source = source.replace("_lock_release(&vp_registry_lock)", "_lock_release_recursive(&vp_registry_lock)")
    result = source.encode("utf-8")
    if hashlib.sha256(result).hexdigest() != PATCHED_SHA256:
        raise ValueError("generated VFS source SHA256 differs from reviewed patch")
    return result


def generate(idf, output):
    idf, output = Path(idf).resolve(), Path(output).resolve()
    if output == idf or idf in output.parents:
        raise ValueError("output must be outside IDF_PATH")
    revision = subprocess.run(["git", "-C", str(idf), "rev-parse", "HEAD"],
                              check=True, capture_output=True, text=True).stdout.strip()
    if revision != BASE_REVISION:
        raise ValueError(f"require ESP-IDF {BASE_REVISION}, got {revision}")
    data = patched_source((idf / RELATIVE).read_bytes())
    destination = output / RELATIVE
    destination.parent.mkdir(parents=True, exist_ok=True)
    if not destination.is_file() or destination.read_bytes() != data:
        destination.write_bytes(data)
    evidence = {"patch_level": PATCH_LEVEL, "base_revision": revision,
                "original_sha256": ORIGINAL_SHA256, "patched_sha256": hashlib.sha256(data).hexdigest()}
    (output / "fat-shutdown-backport.json").write_text(json.dumps(evidence, indent=2) + "\n")
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.idf, args.output)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Vibe Pod FatFs shutdown backport rejected: {error}\n")
    print(PATCH_LEVEL)


if __name__ == "__main__":
    main()
