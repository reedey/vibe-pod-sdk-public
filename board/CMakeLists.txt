cmake_minimum_required(VERSION 3.22)
set(PROJECT_VER "${VIBEPOD_VERSION}")

list(APPEND EXTRA_COMPONENT_DIRS
    "${VIBEPOD_RAYLIB_DIR}"
    "${VIBEPOD_IRIS_UTILS_DIR}/ESP-Iris/components/esp_iris"
    "${VIBEPOD_IRIS_UTILS_DIR}/esp-mosaico-vibe-mode/components/esp_mosaico_boot"
    "${VIBEPOD_IRIS_UTILS_DIR}/esp-mosaico-vibe-mode/components/esp_mosaico_app_recovery"
    "${VIBEPOD_IRIS_UTILS_DIR}/mosaico-tools/components/esp_mosaico_raylib_iris"
    "${CMAKE_CURRENT_LIST_DIR}/ports/vibe_pod_board")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(vibepod_application)

idf_component_get_property(vibepod_bsp_dir vibe_pod_board COMPONENT_DIR)
include("${vibepod_bsp_dir}/idf_sdmmc_backport.cmake")
include("${vibepod_bsp_dir}/idf_fat_shutdown_backport.cmake")
include("${vibepod_bsp_dir}/idf_iris_shutdown_backport.cmake")
