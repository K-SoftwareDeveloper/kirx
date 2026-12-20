# `cmake --install` で入れた kirx が動くことを確かめる（docs/guide/getting-started.md §1）。
#
#   cmake -DBUILD_DIR=<kirx のビルドディレクトリ> -DWORK=<作業ディレクトリ> -P install.cmake

cmake_minimum_required(VERSION 3.25)

if(NOT BUILD_DIR OR NOT WORK)
    message(FATAL_ERROR "BUILD_DIR と WORK を指定する")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(prefix "${WORK}/prefix")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${prefix}"
    RESULT_VARIABLE code
    OUTPUT_QUIET
    ERROR_VARIABLE err
)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "cmake --install に失敗した: ${err}")
endif()
set(exe "")
if(CMAKE_HOST_WIN32)
    set(exe ".exe")
endif()
foreach(file bin/kirx${exe} share/kirx/runtime/include/kirx/runtime.hpp
             share/kirx/lib/std/simd.kirx share/kirx/runtime/include/kirx/simd.hpp
             share/kirx/tools/import_cpp.py
             share/kirx/runtime/llvm_support.cpp
             share/kirx/lib/math/kirx.toml share/kirx/lib/math/src/vector.kirx
             share/kirx/lib/math/src/matrix.kirx
             share/kirx/lib/math/src/geometry.kirx
             share/kirx/lib/memory/kirx.toml share/kirx/lib/memory/src/pool.kirx
             share/kirx/lib/dx/kirx.toml share/kirx/lib/dx/src/d3d12.kirx
             share/kirx/lib/dx/src/kirx_dx.hpp
             share/kirx/lib/gfx/kirx.toml share/kirx/lib/gfx/src/glfw.kirx
             share/kirx/lib/gfx/src/vulkan.kirx share/kirx/lib/gfx/src/raw/vk.kirx
             share/kirx/lib/gfx/src/gfx_glfw.h share/kirx/lib/gfx/src/gfx_vulkan_loader.h
             share/kirx/triplets/x64-mingw-clang-static.cmake share/kirx/install.sh)
    if(NOT EXISTS "${prefix}/${file}")
        message(FATAL_ERROR "${file} が入っていない")
    endif()
endforeach()

file(WRITE "${WORK}/hello.kirx" [=[
import std.fs;
import std.json;
import std.simd { f32x4, splat, accelerated };

void main() {
    json.Value value = json.parse("\"lib/installed\"").unwrap();
    string path = json.as_string(value).unwrap();
    f32x4 v = splat(3.0) * splat(2.0);
    if (!accelerated() && v.lanes[0] == 6.0) {
        println(fs.filename(path).unwrap());
    }
}
]=])
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "KIRX_CXXFLAGS=-DKIRX_SIMD_SCALAR"
            "${prefix}/bin/kirx" run hello.kirx
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE code
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
)
if(NOT code EQUAL 0 OR NOT out STREQUAL "installed\n")
    message(FATAL_ERROR "入れた kirx で実行できない（${code}）: ${out}${err}")
endif()

# 入れた kirx の update は、入れたスクリプト（share/kirx/install.sh）を使う。最新のリリースは
# 手元のリポジトリ（KIRX_REPO）から調べる（ネットワークを使わない）
find_program(git git)
if(git)
    set(repo "${WORK}/repo")
    file(MAKE_DIRECTORY "${repo}")
    set(git_in_repo "${git}" -C "${repo}" -c user.name=kirx -c user.email=kirx@example.invalid)
    execute_process(COMMAND ${git_in_repo} init -q COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND ${git_in_repo} commit -q --allow-empty -m init
        COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND ${git_in_repo} tag v99.0.0 COMMAND_ERROR_IS_FATAL ANY)
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env "KIRX_REPO=${repo}" "${prefix}/bin/kirx" update --check
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE code
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
    )
    if(NOT code EQUAL 0 OR NOT out MATCHES "→ 99\\.0\\.0")
        message(FATAL_ERROR "入れた kirx の update --check が動かない（${code}）: ${out}${err}")
    endif()
endif()
