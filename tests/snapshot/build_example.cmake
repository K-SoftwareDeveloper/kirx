# サンプルのプロジェクトをビルドできることを確かめる（実行はしない）。
#
#   cmake -DKIRX=<kirx> -DPROJECT=<プロジェクト> -DWORK=<作業ディレクトリ> -P build_example.cmake
#
# リポジトリを汚さないように、作業ディレクトリに写してからビルドする。

cmake_minimum_required(VERSION 3.25)

if(NOT KIRX OR NOT PROJECT OR NOT WORK)
    message(FATAL_ERROR "KIRX・PROJECT・WORK を指定する")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(COPY "${PROJECT}/" DESTINATION "${WORK}" PATTERN "target" EXCLUDE)
execute_process(
    COMMAND "${KIRX}" build
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "${PROJECT} をビルドできない（終了コード ${code}）:\n${out}${err}")
endif()

if(RUN_DX_WARP)
    set(ENV{KIRX_DX_WARP_TEST} "1")
    execute_process(COMMAND "${KIRX}" run WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 90)
    if(NOT code STREQUAL "0" OR NOT out MATCHES "D3D12 frame complete")
        message(FATAL_ERROR "D3D12 WARP failed (${code}) ${out}${err}")
    endif()
endif()
