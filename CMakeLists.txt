cmake_minimum_required(VERSION 3.25)

# Windows では MSYS2 の MinGW-w64（GCC / Clang）でビルドする（docs/tech-stack.md §6）。vcpkg の
# ライブラリもそれに合わせて MinGW の triplet でビルドする（vcpkg の既定は MSVC 用）。
# project() の前に決める（vcpkg のツールチェーンが project() で triplet を読むため）
# Clang でビルドするとき（Windows の既定。CXX=clang++）は、ライブラリも Clang でビルドする
# triplet（triplets/x64-mingw-clang-static.cmake）にする。GCC なら vcpkg の x64-mingw-static
if(CMAKE_HOST_WIN32 AND NOT DEFINED VCPKG_TARGET_TRIPLET)
    set(kirx_cxx "${CMAKE_CXX_COMPILER}")
    if(NOT kirx_cxx)
        set(kirx_cxx "$ENV{CXX}")
    endif()
    if(kirx_cxx MATCHES "clang")
        set(kirx_triplet x64-mingw-clang-static)
        set(VCPKG_OVERLAY_TRIPLETS "${CMAKE_CURRENT_SOURCE_DIR}/triplets" CACHE STRING
            "vcpkg overlay triplets")
    else()
        set(kirx_triplet x64-mingw-static)
    endif()
    set(VCPKG_TARGET_TRIPLET ${kirx_triplet} CACHE STRING "vcpkg triplet")
    set(VCPKG_HOST_TRIPLET ${kirx_triplet} CACHE STRING "vcpkg host triplet")
endif()

project(kirx
    VERSION 0.3.6
    DESCRIPTION "A programming language that compiles to C++23"
    LANGUAGES CXX
)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(KIRX_ENABLE_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(KIRX_ENABLE_TSAN "Build with ThreadSanitizer and run the thread tests under it" OFF)
option(KIRX_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(KIRX_BUILD_TESTS "Build the kirx tests" ${PROJECT_IS_TOP_LEVEL})

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # for clangd / clang-tidy

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Minimum supported compilers (docs/tech-stack.md §2.1, §6).
# Apple Clang 17 (Xcode 16.3) is based on LLVM 19.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    message(FATAL_ERROR "kirx requires Clang 19 or newer (found ${CMAKE_CXX_COMPILER_VERSION})")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17)
    message(FATAL_ERROR "kirx requires Apple Clang 17 (Xcode 16.3) or newer (found ${CMAKE_CXX_COMPILER_VERSION})")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "kirx requires GCC 14 or newer (found ${CMAKE_CXX_COMPILER_VERSION})")
elseif(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang|GNU)$")
    message(WARNING "Unsupported compiler: ${CMAKE_CXX_COMPILER_ID}. Clang 19+ or GCC 14+ is expected.")
endif()
if(MSVC)
    message(FATAL_ERROR "MSVC is not supported yet. On Windows, build with GCC or Clang from MSYS2 (UCRT64 / CLANG64).")
endif()

# ---------------------------------------------------------------------------
# Shared compile settings
# ---------------------------------------------------------------------------
# Warnings for kirx's own targets. Link against kirx::warnings instead of
# applying globally so third-party code is not affected.
add_library(kirx_warnings INTERFACE)
add_library(kirx::warnings ALIAS kirx_warnings)
target_compile_options(kirx_warnings INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Woverloaded-virtual
    -Wnull-dereference
    -Wimplicit-fallthrough
    $<$<BOOL:${KIRX_WARNINGS_AS_ERRORS}>:-Werror>
)

# MinGW の COFF は 1 つのオブジェクトファイルのセクションの数に上限がある（大きなファイルで
# "too many sections" になる）ので、上限の大きい形式にする
# （Clang の組み込みのアセンブラは、要るときに自分でそうする）
if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wa,-mbig-obj)
endif()
# MinGW の libstdc++ では、std::print の端末への書き出しが別のライブラリ（stdc++exp）にある
# （GCC と、MSYS2 の UCRT64 の Clang。CLANG64 の Clang は libc++ なので要らない）
if(MINGW)
    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(__GLIBCXX__ version KIRX_LIBSTDCXX)
    if(KIRX_LIBSTDCXX)
        link_libraries(stdc++exp)
    endif()
endif()
# Windows の kirx.exe は、MinGW の libstdc++ などの DLL がなくても動くように静的にリンクする
if(MINGW)
    add_link_options(-static)
    # lld があればそれでリンクする。vcpkg は MinGW のライブラリを GCC でビルドするので、Clang で
    # ビルドした kirx と混ざる。GNU ld は、GCC と Clang とで形の違う COMDAT のセクション（inline
    # 変数など）を同じものと見なさず、多重定義にする（lld はシンボルで見るので扱える）
    find_program(KIRX_LD_LLD ld.lld)
    if(KIRX_LD_LLD)
        add_link_options(-fuse-ld=lld)
    endif()
endif()
# Windows の kirx の実行ファイルには、ANSI の API の文字列を UTF-8 にするマニフェストを埋め込む
# （ASCII でない文字を含むパスのため。compiler/platform/windows/utf8.manifest）
if(WIN32)
    enable_language(RC)
    set(KIRX_UTF8_MANIFEST "${PROJECT_SOURCE_DIR}/compiler/platform/windows/utf8.manifest")
    configure_file(compiler/platform/windows/utf8.rc.in
        "${PROJECT_BINARY_DIR}/kirx_utf8.rc" @ONLY)
endif()
function(kirx_add_utf8_manifest target)
    if(WIN32)
        target_sources(${target} PRIVATE "${PROJECT_BINARY_DIR}/kirx_utf8.rc")
    endif()
endfunction()

# Sanitizers apply to everything built in this tree (compiler, runtime, tests).
if(KIRX_ENABLE_SANITIZERS)
    set(KIRX_SANITIZER_FLAGS
        -fsanitize=address,undefined
        -fno-sanitize-recover=undefined
        -fno-omit-frame-pointer
    )
    add_compile_options(${KIRX_SANITIZER_FLAGS})
    add_link_options(${KIRX_SANITIZER_FLAGS})
endif()
# ThreadSanitizer（AddressSanitizer とは一緒に使えない）。並行・並列処理のランタイムの単体テストと、
# スレッドを使う .kirx のスナップショットテスト（生成コードも ThreadSanitizer 付きでコンパイルする。
# tests/snapshot/CMakeLists.txt）でデータ競合を探す
if(KIRX_ENABLE_TSAN)
    if(KIRX_ENABLE_SANITIZERS)
        message(FATAL_ERROR "KIRX_ENABLE_TSAN と KIRX_ENABLE_SANITIZERS は一緒に使えない")
    endif()
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

# ---------------------------------------------------------------------------
# Third-party dependencies (vcpkg manifest: vcpkg.json)
# ---------------------------------------------------------------------------
# Each dependency is looked up with find_package() by the subproject that uses
# it, e.g. find_package(CLI11 CONFIG REQUIRED) in compiler/.

# ---------------------------------------------------------------------------
# Subprojects
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

add_subdirectory(runtime)
add_subdirectory(compiler)

if(KIRX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

message(STATUS "kirx ${PROJECT_VERSION}: ${CMAKE_BUILD_TYPE}, "
               "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}, "
               "sanitizers=${KIRX_ENABLE_SANITIZERS}")
