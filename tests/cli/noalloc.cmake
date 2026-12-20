cmake_minimum_required(VERSION 3.25)
set(ENV{KIRX_LANG} "en")
execute_process(
    COMMAND "${KIRX}" run "${CMAKE_CURRENT_LIST_DIR}/noalloc_errors.kirx"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err
)
if(NOT status STREQUAL "1" OR NOT out STREQUAL "")
    message(FATAL_ERROR "Unexpected noalloc result: ${status} ${out} ${err}")
endif()
foreach(path
    "tick -> helper -> grow -> list.push"
    "write -> COW on indexed write"
    "indirect -> indirect call"
    "externalCall -> external function `abs`"
    "later -> grow -> list.push"
    "create -> collection construction"
    "change -> map.set"
    "addId -> set.insert"
    "defaults -> initialization of field `values`"
    "nestedDefault -> initialization of field `payload`"
    "dispatch -> dynamic dispatch to `id`"
    "recurse -> grow -> list.push")
    string(FIND "${err}" "error[E0364]: possible heap allocation in `noalloc` function: ${path}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Missing path ${path}: ${err}")
    endif()
endforeach()
