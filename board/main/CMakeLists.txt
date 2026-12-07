get_filename_component(engine_component "${VIBEPOD_RAYLIB_DIR}" NAME)
idf_component_register(SRCS "main.c" "vibe_pod_raylib_board.c" "../ports/vibe_pod_board/vibe_pod_shutdown_service.c"
                       PRIV_REQUIRES "${engine_component}" vibe_pod_board esp_mosaico_app_recovery
                                     esp_mosaico_raylib_iris esp_iris esp_driver_i2c esp_lcd
                                     heap log app_update nvs_flash esp_timer)
target_compile_definitions(${COMPONENT_LIB} PRIVATE VIBEPOD_IRIS=1 RAYLIB_LITE_GAME_NATIVE=1
    VIBEPOD_IRIS_SHUTDOWN=1
    VIBEPOD_APP_ID="${VIBEPOD_APP_ID}"
    VIBEPOD_PRESENT_FILTER=${VIBEPOD_PRESENT_FILTER}
    VIBEPOD_PRESENT_ROTATION=${VIBEPOD_PRESENT_ROTATION}
    VIBEPOD_PRESENT_ACCELERATOR=${VIBEPOD_PRESENT_ACCELERATOR})
if(VIBEPOD_GAME_USES_IMU)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE VIBEPOD_GAME_USES_IMU=1)
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)

set(RAYLIB_LITE_ENGINE_ROOT "${VIBEPOD_RAYLIB_DIR}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${VIBEPOD_GAME_DIR}/main"
    "${RAYLIB_LITE_ENGINE_ROOT}/examples/common_components/examples_common/include")
set(game_manifest_path "${VIBEPOD_GAME_DIR}/game.sim.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${game_manifest_path}")
file(READ "${game_manifest_path}" game_manifest)
string(JSON source_count LENGTH "${game_manifest}" sources)
if(source_count EQUAL 0)
    message(FATAL_ERROR "game.sim.json requires at least one source")
endif()
math(EXPR last_source "${source_count} - 1")
foreach(index RANGE "${last_source}")
    string(JSON game_source GET "${game_manifest}" sources ${index})
    target_sources(${COMPONENT_LIB} PRIVATE "${VIBEPOD_GAME_DIR}/${game_source}")
endforeach()
include("${RAYLIB_LITE_ENGINE_ROOT}/tools/cmake/raylib_lite_native_assets.cmake")
set(original_python "${PYTHON}")
set(PYTHON "${VIBEPOD_ASSET_PYTHON}")
raylib_lite_native_embed_assets("${VIBEPOD_GAME_DIR}")
set(PYTHON "${original_python}")
