# kirx コマンド自体のテスト（プロジェクトの作成・ビルド・実行）。
add_test(NAME cli/project
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/project-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/project.cmake
)
set_tests_properties(cli/project PROPERTIES
    LABELS cli
    TIMEOUT 300
    # 生成した C++ の警告は kirx のバグ（tests/snapshot/CMakeLists.txt と同じ）
    ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# kirx test（std.test）
add_test(NAME cli/test
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/test-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/test.cmake
)
set_tests_properties(cli/test PROPERTIES
    LABELS cli
    TIMEOUT 300
    ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# C++ との連携（extern cpp・import cpp・C++ の例外）
add_test(NAME cli/cpp
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cpp-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cpp.cmake
)
set_tests_properties(cli/cpp PROPERTIES
    LABELS cli
    TIMEOUT 300
    ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# std.process の子プロセス。Windows でも argv を Unicode のまま検査する。
add_executable(kirx_process_probe process_probe.cpp)
target_link_libraries(kirx_process_probe PRIVATE kirx::warnings)
if(WIN32)
    target_link_options(kirx_process_probe PRIVATE -municode)
endif()
add_test(NAME cli/process
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DPROBE=$<TARGET_FILE:kirx_process_probe>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/process-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/process.cmake
)
set_tests_properties(cli/process PROPERTIES
    LABELS cli
    TIMEOUT 90
    ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# vcpkg から取得した C/C++ ライブラリ（kirx のビルドに vcpkg を使ったときだけ登録する。その
# vcpkg を使う）
if(CMAKE_TOOLCHAIN_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$")
    cmake_path(GET CMAKE_TOOLCHAIN_FILE PARENT_PATH kirx_vcpkg_scripts)
    cmake_path(GET kirx_vcpkg_scripts PARENT_PATH kirx_vcpkg_scripts)
    cmake_path(GET kirx_vcpkg_scripts PARENT_PATH kirx_test_vcpkg_root)
    add_test(NAME cli/vcpkg
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/vcpkg-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.cmake
    )
    set_tests_properties(cli/vcpkg PROPERTIES
        LABELS "cli;vcpkg"
        TIMEOUT 900
        ENVIRONMENT
            "VCPKG_ROOT=${kirx_test_vcpkg_root};KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
    )
endif()

# kirx bindgen（libclang のヘッダがあって、bindgen 付きでビルドしたときだけ）
if(KIRX_CLANG_C_INCLUDE)
    add_test(NAME cli/bindgen
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/bindgen-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/bindgen.cmake
    )
    set_tests_properties(cli/bindgen PROPERTIES
        LABELS cli
        TIMEOUT 300
        ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
    )
endif()

# 同梱のライブラリと、システムのライブラリ（pkg-config）
add_test(NAME cli/bundled
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/bundled-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/bundled.cmake
)
set_tests_properties(cli/bundled PROPERTIES
    LABELS cli
    TIMEOUT 300
    ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# kirx update（--check だけ。git が要る）
find_program(KIRX_TEST_GIT git)
if(KIRX_TEST_GIT)
    add_test(NAME cli/update
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/update-work
            -DGIT=${KIRX_TEST_GIT}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/update.cmake
    )
    set_tests_properties(cli/update PROPERTIES
        LABELS cli
        TIMEOUT 120
    )
endif()

# kirx fmt
add_test(NAME cli/fmt
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/fmt-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/fmt.cmake
)
set_tests_properties(cli/fmt PROPERTIES
    LABELS cli
    TIMEOUT 60
)

# メッセージの言語（kirx.toml の lang と KIRX_LANG）
add_test(NAME cli/lang
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/lang-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/lang.cmake
)
set_tests_properties(cli/lang PROPERTIES
    LABELS cli
    TIMEOUT 60
)

# 英語の対訳がそろっているか（tools/i18n.py check）
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME cli/i18n-catalog
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/i18n.py check
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    )
    set_tests_properties(cli/i18n-catalog PROPERTIES LABELS cli)
endif()

# kirx lsp
add_test(NAME cli/lsp
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/lsp-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/lsp.cmake
)
set_tests_properties(cli/lsp PROPERTIES
    LABELS cli
    TIMEOUT 60
)

# デバッガで .kirx の行が見えること（gdb / lldb があるときだけ）
find_program(KIRX_TEST_GDB gdb)
find_program(KIRX_TEST_LLDB lldb)
foreach(debugger IN ITEMS gdb lldb)
    string(TOUPPER "${debugger}" upper)
    if(KIRX_TEST_${upper})
        add_test(NAME cli/debugger-${debugger}
            COMMAND ${CMAKE_COMMAND}
                -DKIRX=$<TARGET_FILE:kirx>
                -DDEBUGGER=${KIRX_TEST_${upper}}
                -DWORK=${CMAKE_CURRENT_BINARY_DIR}/debugger-${debugger}-work
                -P ${CMAKE_CURRENT_SOURCE_DIR}/debugger.cmake
        )
        set_tests_properties(cli/debugger-${debugger} PROPERTIES
            LABELS "cli;debugger"
            TIMEOUT 120
        )
    endif()
endforeach()

# cmake --install で入れた kirx
add_test(NAME cli/install
    COMMAND ${CMAKE_COMMAND}
        -DBUILD_DIR=${PROJECT_BINARY_DIR}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/install-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/install.cmake
)
set_tests_properties(cli/install PROPERTIES
    LABELS cli
    TIMEOUT 120
)

# git から取得する依存（git がなければ登録しない）
find_program(KIRX_TEST_GIT git)
if(KIRX_TEST_GIT)
    add_test(NAME cli/deps
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DGIT=${KIRX_TEST_GIT}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/deps-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/deps.cmake
    )
    set_tests_properties(cli/deps PROPERTIES
        LABELS cli
        TIMEOUT 300
        ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
    )
endif()

# 既存のテストは日本語のメッセージを確かめているので、日本語で走らせる（英語は cli/lang で確かめる）
get_property(kirx_tests DIRECTORY PROPERTY TESTS)
if(kirx_tests)
    set_property(TEST ${kirx_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION "KIRX_LANG=set:ja")
endif()

# ASCII でない文字を含むパス（Windows の ANSI のコードページで壊れないこと）
add_test(NAME cli/unicode-path
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/unicode-path-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/unicode_path.cmake
)
set(kirx_unicode_env
    "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror")
set(kirx_unicode_labels cli)
# vcpkg があれば、vcpkg のライブラリを使うプロジェクトも確かめる
if(CMAKE_TOOLCHAIN_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$")
    list(APPEND kirx_unicode_env "VCPKG_ROOT=${kirx_test_vcpkg_root}")
    list(APPEND kirx_unicode_labels vcpkg)
endif()
set_tests_properties(cli/unicode-path PROPERTIES
    LABELS "${kirx_unicode_labels}"
    TIMEOUT 900
    ENVIRONMENT "${kirx_unicode_env}"
)

add_test(NAME cli/export-cpp
    COMMAND ${CMAKE_COMMAND}
        -DKIRX=$<TARGET_FILE:kirx>
        -DCXX=${CMAKE_CXX_COMPILER}
        -DRUNTIME=${PROJECT_SOURCE_DIR}/runtime/include
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/export-work
        -P ${CMAKE_CURRENT_SOURCE_DIR}/export.cmake
)
set_tests_properties(cli/export-cpp PROPERTIES LABELS cli TIMEOUT 120)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_test(NAME cli/llvm
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DCXX=${CMAKE_CXX_COMPILER}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm.cmake
    )
    set_tests_properties(cli/llvm PROPERTIES LABELS cli TIMEOUT 900)
    add_test(NAME cli/llvm-files
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-files-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm_files.cmake
    )
    set_tests_properties(cli/llvm-files PROPERTIES LABELS cli TIMEOUT 300)
    add_test(NAME cli/llvm-threads
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-threads-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm_threads.cmake
    )
    set_tests_properties(cli/llvm-threads PROPERTIES LABELS cli TIMEOUT 420)
    add_test(NAME cli/llvm-project
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DCXX=${CMAKE_CXX_COMPILER}
            -DRUNTIME=${PROJECT_SOURCE_DIR}/runtime
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-project-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm_project.cmake
    )
    set_tests_properties(cli/llvm-project PROPERTIES LABELS cli TIMEOUT 120)
    add_test(NAME cli/llvm-ffi
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-ffi-work
            -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm_ffi.cmake
    )
    set_tests_properties(cli/llvm-ffi PROPERTIES LABELS cli TIMEOUT 240)
endif()

add_test(NAME cli/arena-escape
    COMMAND ${CMAKE_COMMAND} -DKIRX=$<TARGET_FILE:kirx>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/arena_escape.cmake
)
set_tests_properties(cli/arena-escape PROPERTIES LABELS cli TIMEOUT 90)

add_test(NAME cli/views
    COMMAND ${CMAKE_COMMAND} -DKIRX=$<TARGET_FILE:kirx>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/views.cmake
)
set_tests_properties(cli/views PROPERTIES LABELS cli TIMEOUT 120)

add_test(NAME cli/ownership
    COMMAND ${CMAKE_COMMAND} -DKIRX=$<TARGET_FILE:kirx>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/ownership.cmake
)
set_tests_properties(cli/ownership PROPERTIES LABELS cli TIMEOUT 90)

add_test(NAME cli/noalloc
    COMMAND ${CMAKE_COMMAND} -DKIRX=$<TARGET_FILE:kirx>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/noalloc.cmake
)
set_tests_properties(cli/noalloc PROPERTIES LABELS cli TIMEOUT 60)
