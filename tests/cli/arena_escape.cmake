cmake_minimum_required(VERSION 3.25)
set(ENV{KIRX_LANG} "en")
execute_process(
    COMMAND "${KIRX}" run "${CMAKE_CURRENT_LIST_DIR}/arena_escape.kirx"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err
)
if(NOT status STREQUAL "101" OR NOT out STREQUAL "" OR
   NOT err MATCHES "arena list escaped its scope")
    message(FATAL_ERROR "Arena escape was not rejected at scope exit: ${status} ${out} ${err}")
endif()
