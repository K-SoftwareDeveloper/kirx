cmake_minimum_required(VERSION 3.25)
set(ENV{KIRX_LANG} "en")
set(ENV{KIRX_TRACE_OWNERSHIP} "1")
execute_process(
    COMMAND "${KIRX}" run "${CMAKE_CURRENT_LIST_DIR}/large_copy.kirx"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err
)
string(REGEX MATCHALL "warning\\[W0004\\]" warnings "${err}")
list(LENGTH warnings count)
if(NOT status STREQUAL "0" OR NOT count EQUAL 2 OR
   NOT err MATCHES "implicit copy of `buf`" OR NOT err MATCHES "implicit copy of `a`")
    message(FATAL_ERROR "Expected only the array and unsuppressed struct copies: ${err}")
endif()
foreach(use "borrow a" "copy a" "share xs" "move alias")
    if(NOT err MATCHES "kirx-ownership ${use} ")
        message(FATAL_ERROR "Missing ${use}: ${err}")
    endif()
endforeach()
