#!/usr/bin/env python3
"""Generate checked, build-local ESP-IDF SDMMC error-propagation backports.

Only error precedence changes; this does not fix electrical/DMA/CRC failures.
The source remains Espressif Apache-2.0 code. The two small changes follow:
https://github.com/espressif/esp-idf/blob/master/components/sdmmc/sdmmc_cmd.c
https://github.com/espressif/esp-idf/blob/master/components/esp_driver_sdmmc/src/sd_trans_sdmmc.c
Upstream behavior checked 2026-11-18. The original IDF checkout is never edited.
"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess


BASE_REVISION = "7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe"
PATCH_LEVEL = "vibepod-sdmmc-errors-v1"
PATCHES = {
    "components/sdmmc/sdmmc_cmd.c": {
        "original_sha256": "ed436e42c8236fe7560aebee832d7dac49b303d50f529af5cc63dd689cd245b8",
        "patched_sha256": "8242edba922c3a3f84177dfdeba7085fb1a5ff4d7f2bbd2c3d478275ee58a94e",
        "replacements": [(
            """            err = sdmmc_send_cmd_num_of_written_blocks(card, &successfully_written_blocks);
            if (err == ESP_OK) {""",
            """            esp_err_t err_acmd22 = sdmmc_send_cmd_num_of_written_blocks(card, &successfully_written_blocks);
            if (err_acmd22 == ESP_OK) {"""), (
            '"%s: sdmmc_send_cmd_num_of_written_blocks returned 0x%x", __func__, err);',
            '"%s: sdmmc_send_cmd_num_of_written_blocks returned 0x%x", __func__, err_acmd22);'),
        ],
    },
    "components/esp_driver_sdmmc/src/sd_trans_sdmmc.c": {
        "original_sha256": "7087f3f281886b13dacb90ee054a941efb831337cae2e8ebfb049a62c5a8841b",
        "patched_sha256": "fa5069379610ce210d9729d0d66fc72546625e8ee971c2008bba011f73bb5140",
        "replacements": [(
            """            ret = esp_cache_msync((void *)cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
            if (ret != ESP_OK) {""",
            """            esp_err_t sync_ret = esp_cache_msync((void *)cmdinfo->data, cache_sync_len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
            if (ret == ESP_OK) {
                ret = sync_ret;
            } else if (sync_ret != ESP_OK) {
                ESP_LOGE(TAG, "cache sync failed: 0x%x", sync_ret);
            }
            if (ret != ESP_OK) {"""), (
            """        ESP_RETURN_ON_ERROR(esp_pm_lock_release(slot_ctx->ctlr->pm_lock), TAG, "release pm_lock failed");""",
            """        esp_err_t pm_ret = esp_pm_lock_release(slot_ctx->ctlr->pm_lock);
        if (pm_ret != ESP_OK) {
            ESP_LOGE(TAG, "release pm_lock failed: 0x%x", pm_ret);
            if (ret == ESP_OK) {
                ret = pm_ret;
            }
        }"""),
        ],
    },
}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def patched_source(data, spec):
    if sha256(data) != spec["original_sha256"]:
        raise ValueError("original source SHA256 differs; use the pinned, unmodified ESP-IDF")
    source = data.decode("utf-8")
    for old, new in spec["replacements"]:
        if source.count(old) != 1:
            raise ValueError("backport context must occur exactly once")
        source = source.replace(old, new, 1)
    result = source.encode("utf-8")
    if sha256(result) != spec["patched_sha256"]:
        raise ValueError("patched source SHA256 differs")
    return result


def generate(idf, output):
    idf, output = idf.resolve(), output.resolve()
    # An output under IDF_PATH would silently alter the shared toolchain.
    if output == idf or idf in output.parents:
        raise ValueError("backport output must be outside IDF_PATH")
    revision = subprocess.run(["git", "-C", str(idf), "rev-parse", "HEAD"],
                              check=True, text=True, capture_output=True).stdout.strip()
    if revision != BASE_REVISION:
        raise ValueError(f"backport requires ESP-IDF {BASE_REVISION}, got {revision}")
    # Validate every input/result before publishing either generated source.
    sources = {name: patched_source((idf / name).read_bytes(), spec)
               for name, spec in PATCHES.items()}
    evidence = {"base_revision": revision, "patch_level": PATCH_LEVEL,
                "sources": {name: {key: value for key, value in spec.items()
                                   if key.endswith("sha256")} for name, spec in PATCHES.items()}}
    for name, data in sources.items():
        path = output / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.is_file() or path.read_bytes() != data:
            path.write_bytes(data)
    output.mkdir(parents=True, exist_ok=True)
    (output / "idf-backport.json").write_text(json.dumps(evidence, indent=2) + "\n")
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.idf, args.output)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Vibe Pod SDMMC backport rejected: {error}\n")
    print(PATCH_LEVEL)


if __name__ == "__main__":
    main()
