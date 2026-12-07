# Include after project(), when the pinned esp_iris target exists.
include_guard(GLOBAL)
idf_build_get_property(vp_iris_python PYTHON)
idf_component_get_property(vp_iris_dir esp_iris COMPONENT_DIR)
idf_component_get_property(vp_iris_lib esp_iris COMPONENT_LIB)
set(vp_iris_output "${CMAKE_BINARY_DIR}/vibepod-iris-backport")
execute_process(COMMAND "${vp_iris_python}" "${CMAKE_CURRENT_LIST_DIR}/idf_iris_shutdown_backport.py"
    --iris "${vp_iris_dir}" --output "${vp_iris_output}"
    RESULT_VARIABLE vp_iris_result OUTPUT_VARIABLE vp_iris_level ERROR_VARIABLE vp_iris_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT vp_iris_result EQUAL 0)
    message(FATAL_ERROR "${vp_iris_error}")
endif()
set(vp_iris_original "${vp_iris_dir}/src/esp_iris_files.c")
get_target_property(vp_iris_sources "${vp_iris_lib}" SOURCES)
set(vp_iris_matches 0)
foreach(vp_iris_source IN LISTS vp_iris_sources)
    if(vp_iris_source STREQUAL vp_iris_original)
        math(EXPR vp_iris_matches "${vp_iris_matches} + 1")
    endif()
endforeach()
if(NOT vp_iris_matches EQUAL 1)
    message(FATAL_ERROR "Expected exactly one original esp_iris_files.c in ${vp_iris_lib}")
endif()
set_source_files_properties("${vp_iris_original}" TARGET_DIRECTORY "${vp_iris_lib}"
    PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources("${vp_iris_lib}" PRIVATE "${vp_iris_output}/esp_iris_files.c")
target_include_directories("${vp_iris_lib}" PRIVATE "${vp_iris_dir}/src")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${vp_iris_original}" "${CMAKE_CURRENT_LIST_DIR}/idf_iris_shutdown_backport.py")
message(STATUS "Vibe Pod Iris shutdown backport: ${vp_iris_level} (build-local copy)")
