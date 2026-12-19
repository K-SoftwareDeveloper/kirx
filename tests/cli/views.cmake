cmake_minimum_required(VERSION 3.25)
set(ENV{KIRX_LANG} "en")
function(check_view_error sample message)
    execute_process(
        COMMAND "${KIRX}" run "${CMAKE_CURRENT_LIST_DIR}/${sample}.kirx"
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err
    )
    if(NOT status STREQUAL "101" OR NOT out STREQUAL "" OR NOT err MATCHES "${message}")
        message(FATAL_ERROR "${sample}: ${status} ${out} ${err}")
    endif()
endfunction()
check_view_error(view_escape "view is outside its scope")
check_view_error(view_bounds "view index out of range")
