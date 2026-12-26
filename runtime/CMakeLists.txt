# ランタイムライブラリ kirx-rt（docs/tech-stack.md §1, §3）
#
# ヘッダだけのライブラリなので INTERFACE ライブラリとして登録する。
# 使う側は kirx::rt をリンクすれば、インクルードパスと C++23 の指定が付く。

# ヘッダを追加したらここに書き足す
set(KIRX_RT_HEADERS
    kirx/allocator.hpp
    kirx/arena.hpp
    kirx/box.hpp
    kirx/convert.hpp
    kirx/defer.hpp
    kirx/format.hpp
    kirx/fs.hpp
    kirx/generic.hpp
    kirx/int.hpp
    kirx/io.hpp
    kirx/job_system.hpp
    kirx/json.hpp
    kirx/json_value.hpp
    kirx/lang.hpp
    kirx/cow.hpp
    kirx/list.hpp
    kirx/map.hpp
    kirx/panic.hpp
    kirx/parse_float.hpp
    kirx/pointer.hpp
    kirx/process.hpp
    kirx/profile.hpp
    kirx/rc.hpp
    kirx/result.hpp
    kirx/runtime.hpp
    kirx/simd.hpp
    kirx/stdlib.hpp
    kirx/string.hpp
    kirx/text_math.hpp
    kirx/thread.hpp
    kirx/unique.hpp
    kirx/view.hpp
)

add_library(kirx_rt INTERFACE)
add_library(kirx::rt ALIAS kirx_rt)

list(TRANSFORM KIRX_RT_HEADERS PREPEND include/ OUTPUT_VARIABLE _kirx_rt_header_paths)
target_sources(kirx_rt INTERFACE
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES ${_kirx_rt_header_paths}
)

target_compile_features(kirx_rt INTERFACE cxx_std_23)

# ---------------------------------------------------------------------------
# ヘッダ単体のコンパイル確認
# ---------------------------------------------------------------------------
# 各ヘッダを1つずつインクルードするだけの .cpp を生成してコンパイルし、
# 必要なインクルードが揃っているか・kirx の警告設定で警告が出ないかを
# 通常のビルドのたびに確かめる。
# (CMake の VERIFY_INTERFACE_HEADER_SETS は既定のビルドに含まれず、
#  警告オプションも付けられないので使わない)
set(_kirx_rt_check_sources)
foreach(header IN LISTS KIRX_RT_HEADERS)
    set(source ${CMAKE_CURRENT_BINARY_DIR}/header_check/${header}.cpp)
    file(CONFIGURE OUTPUT ${source} CONTENT "#include <${header}>\n" @ONLY)
    list(APPEND _kirx_rt_check_sources ${source})
endforeach()

add_library(kirx_rt_header_check OBJECT ${_kirx_rt_check_sources})
target_link_libraries(kirx_rt_header_check PRIVATE
    kirx::rt
    kirx::warnings
)
# 生成コードは例外なしでコンパイルする（docs/spec.md §2）ので、ランタイムも例外なしで
# コンパイルできることを確かめる
target_compile_options(kirx_rt_header_check PRIVATE -fno-exceptions)

# ---------------------------------------------------------------------------
# インストール
# ---------------------------------------------------------------------------
# kirx は、実行ファイルのあるディレクトリの ../share/kirx/runtime/include からランタイムを
# 探す（compiler/driver/toolchain.cpp の find_runtime_include）。
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx/runtime/include
    FILES_MATCHING PATTERN "*.hpp"
)
install(FILES llvm_support.cpp DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx/runtime)
