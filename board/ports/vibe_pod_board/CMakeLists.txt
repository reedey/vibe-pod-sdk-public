idf_component_register(SRCS "vibe_pod_board.c" "vibe_pod_audio.c" "vibe_pod_display.c" "vibe_pod_power.c"
                           "vibe_pod_image_ops.c" "vibe_pod_levels.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c sdmmc esp_lcd
                       PRIV_REQUIRES esp_hid nvs_flash esp_driver_gpio esp_driver_i2s esp_driver_sdmmc
                                     esp_driver_spi esp_driver_ppa esp_lcd_co5300 esp_timer fatfs vfs log esp_rom)
if(CONFIG_FACTORY_RECOVERY_FIRMWARE)
    # Games initialize their own controllers after the first frame.
    return()
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE VIBEPOD_APP_ID="${VIBEPOD_APP_ID}")
target_sources(${COMPONENT_LIB} PRIVATE vibe_pod_gamepad.c vibe_pod_app_save.c)
if(CONFIG_BT_NIMBLE_ENABLED OR (CONFIG_BT_HID_HOST_ENABLED AND CONFIG_BT_BLE_ENABLED))
    set(decoder "${CMAKE_CURRENT_LIST_DIR}/third_party/HIDDataInterpreter")
    file(GLOB hid_sources "${decoder}/*.cpp")
    target_sources(${COMPONENT_LIB} PRIVATE vibe_pod_gamepad_decode.cpp ${hid_sources})
    target_include_directories(${COMPONENT_LIB} PRIVATE "${decoder}")
endif()
if(CONFIG_BT_NIMBLE_ENABLED OR CONFIG_BT_HID_HOST_ENABLED)
    set(hid_example "$ENV{IDF_PATH}/examples/bluetooth/esp_hid_host/main")
    set(gap_source "${hid_example}/esp_hid_gap.c")
    if(CONFIG_BT_NIMBLE_ENABLED)
        # The upstream sample accepts three literal Espressif example names.
        # Keep its scan machinery and admit the standard gamepad/joystick appearances.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gap_source}")
        file(READ "${gap_source}" gap)
        string(FIND "${gap}" "((adv_name_len > 0 && memcmp(\"ESP BLE HID2\"" begin)
        string(FIND "${gap}" "            add_ble_scan_result(disc->addr.val" end)
        if(begin LESS 0 OR end LESS begin)
            message(FATAL_ERROR "Review ESP-IDF NimBLE gamepad scan filter after upstream update")
        endif()
        string(SUBSTRING "${gap}" 0 ${begin} prefix)
        string(SUBSTRING "${gap}" ${end} -1 suffix)
        set(gap_source "${CMAKE_CURRENT_BINARY_DIR}/vibe_pod_nimble_gap.c")
        file(CONFIGURE OUTPUT "${gap_source}"
             CONTENT "${prefix}(appearance == 0x03c3 || appearance == 0x03c4)) {\n${suffix}" @ONLY)
    endif()
    if(CONFIG_BT_HID_HOST_ENABLED)
        set_source_files_properties("${gap_source}" PROPERTIES COMPILE_DEFINITIONS "CONFIG_EXAMPLE_SSP_ENABLED=1")
    endif()
    target_sources(${COMPONENT_LIB} PRIVATE "${gap_source}")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${hid_example}")
endif()
