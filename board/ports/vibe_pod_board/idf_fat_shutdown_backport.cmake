# Include after project(): replace only the exact, SHA-checked FatFs VFS source.
include_guard(GLOBAL)
idf_build_get_property(vp_fat_idf_path IDF_PATH)
idf_build_get_property(vp_fat_python PYTHON)
set(vp_fat_output "${CMAKE_BINARY_DIR}/vibepod-fat-shutdown")
execute_process(COMMAND "${vp_fat_python}" "${CMAKE_CURRENT_LIST_DIR}/idf_fat_shutdown_backport.py"
    --idf "${vp_fat_idf_path}" --output "${vp_fat_output}"
    RESULT_VARIABLE vp_fat_result OUTPUT_VARIABLE vp_fat_level ERROR_VARIABLE vp_fat_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT vp_fat_result EQUAL 0)
    message(FATAL_ERROR "${vp_fat_error}")
endif()
idf_component_get_property(vp_fat_lib fatfs COMPONENT_LIB)
set(vp_fat_relative "components/fatfs/vfs/vfs_fat.c")
set(vp_fat_original "${vp_fat_idf_path}/${vp_fat_relative}")
get_target_property(vp_fat_sources "${vp_fat_lib}" SOURCES)
set(vp_fat_matches 0)
foreach(vp_fat_source IN LISTS vp_fat_sources)
    if(vp_fat_source STREQUAL vp_fat_original)
        math(EXPR vp_fat_matches "${vp_fat_matches} + 1")
    endif()
endforeach()
if(NOT vp_fat_matches EQUAL 1)
    message(FATAL_ERROR "Expected one original ${vp_fat_relative} in ${vp_fat_lib}")
endif()
set_source_files_properties("${vp_fat_original}" TARGET_DIRECTORY "${vp_fat_lib}"
    PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources("${vp_fat_lib}" PRIVATE "${vp_fat_output}/${vp_fat_relative}")
target_include_directories("${vp_fat_lib}" PRIVATE
    "${vp_fat_idf_path}/components/fatfs/vfs" "${CMAKE_CURRENT_LIST_DIR}/include")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${vp_fat_original}" "${CMAKE_CURRENT_LIST_DIR}/idf_fat_shutdown_backport.py"
    "${CMAKE_CURRENT_LIST_DIR}/include/vibe_pod_tf_shutdown.h")
message(STATUS "Vibe Pod FatFs backport: ${vp_fat_level} (build-local VFS)")
