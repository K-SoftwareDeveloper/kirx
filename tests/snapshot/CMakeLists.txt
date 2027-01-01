# スナップショットテスト（docs/tech-stack.md §2.5）
# tests/cases/*.kirx を1ファイル1テストとして CTest に登録する。
# 各テストは kirx_snapshot_runner が `kirx run <file>` を実行し、
# ファイル中の `// expect:` / `// expect-error:` と比べる。書き方は tests/cases/README.md。

find_package(reproc++ CONFIG REQUIRED)

# 期待値の読み取りと比較（単体テストからも使う）
add_library(kirx_snapshot STATIC
    expectation.cpp
)
add_library(kirx::snapshot ALIAS kirx_snapshot)
target_include_directories(kirx_snapshot PUBLIC
    ${PROJECT_SOURCE_DIR}/tests
)
target_link_libraries(kirx_snapshot PRIVATE
    kirx::warnings
)

add_executable(kirx_snapshot_runner
    runner_main.cpp
)
target_link_libraries(kirx_snapshot_runner PRIVATE
    kirx::snapshot
    reproc++
    kirx::warnings
)

# kirx_add_snapshot_tests(<名前の接頭辞> <.kirx のあるディレクトリ> <kirx のターゲット>
#                           [WILL_FAIL] [ENVIRONMENT <変数=値>...])
#
# ディレクトリ内の *.kirx を「<接頭辞>/<ファイル名>」という名前のテストとして登録する。
# WILL_FAIL を付けると、不合格（[FAIL]）になることを確かめるテストになる。
# ENVIRONMENT に書いた環境変数を設定してテストを実行する。
function(kirx_add_snapshot_tests prefix dir compiler)
    cmake_parse_arguments(PARSE_ARGV 3 arg "WILL_FAIL" "" "ENVIRONMENT")

    # CONFIGURE_DEPENDS: .kirx を追加・削除したら次のビルドで自動的に登録し直す
    file(GLOB cases CONFIGURE_DEPENDS ${dir}/*.kirx)
    foreach(case IN LISTS cases)
        get_filename_component(name ${case} NAME_WE)
        set(test_name ${prefix}/${name})
        add_test(NAME ${test_name}
            COMMAND kirx_snapshot_runner $<TARGET_FILE:${compiler}> ${case}
        )
        set_tests_properties(${test_name} PROPERTIES
            LABELS snapshot
            TIMEOUT 60
        )
        if(arg_ENVIRONMENT)
            set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "${arg_ENVIRONMENT}")
        endif()
        if(arg_WILL_FAIL)
            # 終了コードではなく出力で判定する。起動失敗（[ERROR]）やクラッシュ、
            # 別の理由での不合格を「期待どおりの不合格」と取り違えないため、
            # ファイル中の `// selftest-fail-reason: <理由>` が [FAIL] の行に出ることを確かめる。
            file(STRINGS ${case} reason_line
                REGEX "^// selftest-fail-reason: " LIMIT_COUNT 1 ENCODING UTF-8)
            if(reason_line STREQUAL "" OR reason_line MATCHES "^// selftest-fail-reason: *$")
                message(FATAL_ERROR "${case}: `// selftest-fail-reason: <理由>` がない")
            endif()
            string(REGEX REPLACE "^// selftest-fail-reason: " "" reason "${reason_line}")
            # 理由を書き換えたら configure し直す
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${case})
            set_tests_properties(${test_name} PROPERTIES
                PASS_REGULAR_EXPRESSION "\\[FAIL\\][^\n]*${reason}"
            )
        endif()
    endforeach()
endfunction()

# 本物のテストケース。生成した C++ は警告をエラーにしてコンパイルする（生成コードの警告は
# kirx のバグ。docs/tech-stack.md §2.5）。KIRX_CXXFLAGS は compiler/driver/toolchain.hpp。
kirx_add_snapshot_tests(snapshot ${PROJECT_SOURCE_DIR}/tests/cases kirx
    ENVIRONMENT
        "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
)

# 同じ入力と期待値をスカラー経路でも確かめる。
add_test(NAME snapshot/std_simd_scalar
    COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${PROJECT_SOURCE_DIR}/tests/cases/std_simd.kirx
)
set_tests_properties(snapshot/std_simd_scalar PROPERTIES
    LABELS snapshot
    ENVIRONMENT "KIRX_CXXFLAGS=-DKIRX_SIMD_SCALAR"
)

# スレッドを使うテストケース（threads*.kirx / parallel*.kirx）を、生成コードを ThreadSanitizer 付きで
# コンパイルしてもう一度走らせる（KIRX_ENABLE_TSAN のときだけ。データ競合があれば
# ThreadSanitizer が報告し、終了コードが 0 でなくなる）
if(KIRX_ENABLE_TSAN)
    file(GLOB tsan_cases CONFIGURE_DEPENDS
        ${PROJECT_SOURCE_DIR}/tests/cases/threads*.kirx
        ${PROJECT_SOURCE_DIR}/tests/cases/parallel*.kirx)
    foreach(case IN LISTS tsan_cases)
        get_filename_component(name ${case} NAME_WE)
        add_test(NAME tsan/${name}
            COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${case}
        )
        set_tests_properties(tsan/${name} PROPERTIES
            LABELS "snapshot;tsan"
            TIMEOUT 300
            ENVIRONMENT
                "KIRX_CXXFLAGS=-fsanitize=thread -fno-omit-frame-pointer -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror;TSAN_OPTIONS=halt_on_error=1"
        )
    endforeach()
endif()

# 複数のモジュールに分かれたプロジェクト（tests/projects/<名前>/kirx.toml）。
# src/main.kirx（とほかの .kirx）の期待値と、そのディレクトリで `kirx run` した結果を比べる。
file(GLOB project_manifests CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/projects/*/kirx.toml)
foreach(manifest IN LISTS project_manifests)
    get_filename_component(project_dir ${manifest} DIRECTORY)
    get_filename_component(name ${project_dir} NAME)
    add_test(NAME project/${name}
        COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${project_dir}
    )
    set_tests_properties(project/${name} PROPERTIES
        LABELS snapshot
        TIMEOUT 120
        ENVIRONMENT "KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
    )
endforeach()

# ツールが揃っている場合は外部コンパイラの include と行番号付き診断も確認する。
find_program(KIRX_TEST_DXC dxc)
find_program(KIRX_TEST_GLSLC glslc)
if(KIRX_TEST_DXC AND KIRX_TEST_GLSLC)
    add_test(NAME example/shader-build
        COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${PROJECT_SOURCE_DIR}/examples/shader_build)
    set_tests_properties(example/shader-build PROPERTIES LABELS snapshot TIMEOUT 120)
    cmake_path(GET KIRX_TEST_DXC PARENT_PATH kirx_dxc_dir)
    cmake_path(GET KIRX_TEST_GLSLC PARENT_PATH kirx_glslc_dir)
    set_property(TEST example/shader-build APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${kirx_glslc_dir}"
        "PATH=path_list_prepend:${kirx_dxc_dir}")
endif()

# vcpkg から取得した C/C++ ライブラリを使うプロジェクト（tests/projects-vcpkg/<名前>/）。
# kirx のビルドに vcpkg を使ったときだけ登録し、その vcpkg を使う（VCPKG_ROOT）。
# ライブラリのソースを取得するので、ネットワークが要る（vcpkg のバイナリキャッシュにあれば要らない）。
if(CMAKE_TOOLCHAIN_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$")
    cmake_path(GET CMAKE_TOOLCHAIN_FILE PARENT_PATH vcpkg_scripts)
    cmake_path(GET vcpkg_scripts PARENT_PATH vcpkg_scripts)
    cmake_path(GET vcpkg_scripts PARENT_PATH vcpkg_root)
    file(GLOB vcpkg_manifests CONFIGURE_DEPENDS
        ${PROJECT_SOURCE_DIR}/tests/projects-vcpkg/*/kirx.toml)
    foreach(manifest IN LISTS vcpkg_manifests)
        get_filename_component(project_dir ${manifest} DIRECTORY)
        get_filename_component(name ${project_dir} NAME)
        add_test(NAME project-vcpkg/${name}
            COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${project_dir}
        )
        set_tests_properties(project-vcpkg/${name} PROPERTIES
            LABELS "snapshot;vcpkg"
            TIMEOUT 900
            ENVIRONMENT
                "VCPKG_ROOT=${vcpkg_root};KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
        )
    endforeach()
endif()

option(KIRX_TEST_LLVM_VULKAN
       "Run the offscreen Vulkan samples on both LLVM and C++ (requires a working Vulkan ICD)"
       OFF)

# 同梱の gfx ライブラリ（GLFW・Vulkan。lib/gfx）を使うプロジェクト（tests/projects-gfx/<名前>/）と、
# そのサンプル（examples/gfx/<名前>/。窓を開くので、ビルドだけ確かめる）。
# vcpkg（volk）と、システムの GLFW（pkg-config の glfw3）があるときだけ登録する。実行には Vulkan の
# ドライバが要る（画面のない環境ではソフトウェアの lavapipe でよい）。
if(CMAKE_TOOLCHAIN_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(KIRX_TEST_GLFW3 QUIET glfw3)
    endif()
    if(KIRX_TEST_GLFW3_FOUND)
        file(GLOB gfx_manifests CONFIGURE_DEPENDS
            ${PROJECT_SOURCE_DIR}/tests/projects-gfx/*/kirx.toml)
        foreach(manifest IN LISTS gfx_manifests)
            get_filename_component(project_dir ${manifest} DIRECTORY)
            get_filename_component(name ${project_dir} NAME)
            add_test(NAME project-gfx/${name}
                COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${project_dir}
            )
            set_tests_properties(project-gfx/${name} PROPERTIES
                LABELS "snapshot;vcpkg;gfx"
                TIMEOUT 900
                ENVIRONMENT
                    "VCPKG_ROOT=${vcpkg_root};KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
            )
        endforeach()
        file(GLOB example_manifests CONFIGURE_DEPENDS
            ${PROJECT_SOURCE_DIR}/examples/gfx/*/kirx.toml)
        foreach(manifest IN LISTS example_manifests)
            get_filename_component(project_dir ${manifest} DIRECTORY)
            get_filename_component(name ${project_dir} NAME)
            if(name STREQUAL "triangle_raw")
                # The offscreen sample checks its own pixels and needs no window system.
                add_test(NAME example-gfx/${name}
                    COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${project_dir}
                )
            else()
                add_test(NAME example-gfx/${name}
                    COMMAND ${CMAKE_COMMAND}
                        -DKIRX=$<TARGET_FILE:kirx>
                        -DPROJECT=${project_dir}
                        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/example-gfx-${name}
                        -P ${CMAKE_CURRENT_SOURCE_DIR}/build_example.cmake
                )
            endif()
            set_tests_properties(example-gfx/${name} PROPERTIES
                LABELS "vcpkg;gfx"
                TIMEOUT 900
                ENVIRONMENT
                    "VCPKG_ROOT=${vcpkg_root};KIRX_CXXFLAGS=-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror"
            )
        endforeach()
    endif()
endif()

if(KIRX_TEST_LLVM_VULKAN)
    find_program(KIRX_TEST_IR_CLANG NAMES clang)
    if(NOT KIRX_TEST_GLFW3_FOUND OR NOT KIRX_TEST_IR_CLANG OR NOT vcpkg_root)
        message(FATAL_ERROR
            "KIRX_TEST_LLVM_VULKAN requires the vcpkg toolchain, pkg-config glfw3, and clang.")
    endif()
    foreach(sample triangle_raw offscreen)
        if(sample STREQUAL "triangle_raw")
            set(project_dir "${PROJECT_SOURCE_DIR}/examples/gfx/triangle_raw")
        else()
            set(project_dir "${PROJECT_SOURCE_DIR}/tests/projects-gfx/offscreen")
        endif()
        add_test(NAME llvm-vulkan/${sample}
            COMMAND ${CMAKE_COMMAND}
                -DKIRX=$<TARGET_FILE:kirx>
                -DPROJECT=${project_dir}
                -DSAMPLE=${sample}
                -DWORK=${CMAKE_CURRENT_BINARY_DIR}/llvm-vulkan-${sample}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/llvm_vulkan.cmake
        )
        set_tests_properties(llvm-vulkan/${sample} PROPERTIES
            LABELS "vcpkg;gfx;llvm"
            TIMEOUT 900
            ENVIRONMENT "VCPKG_ROOT=${vcpkg_root};KIRX_LLVM_CLANG=${KIRX_TEST_IR_CLANG}"
        )
    endforeach()
endif()

# 仕組み自体のテスト（偽のコンパイラを使う）
add_executable(kirx_fake_compiler
    selftest/fake_kirx.cpp
)
target_link_libraries(kirx_fake_compiler PRIVATE
    kirx::warnings
)
kirx_add_snapshot_tests(snapshot-selftest/pass
    ${CMAKE_CURRENT_SOURCE_DIR}/selftest/pass kirx_fake_compiler)
kirx_add_snapshot_tests(snapshot-selftest/fail
    ${CMAKE_CURRENT_SOURCE_DIR}/selftest/fail kirx_fake_compiler WILL_FAIL)

# 既存のテストは日本語のメッセージを確かめているので、日本語で走らせる（英語は cli/lang で確かめる）
get_property(kirx_tests DIRECTORY PROPERTY TESTS)
if(kirx_tests)
    set_property(TEST ${kirx_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION "KIRX_LANG=set:ja")
endif()

if(WIN32)
    add_test(NAME project-dx/mesh
        COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${PROJECT_SOURCE_DIR}/tests/projects-dx/mesh)
    add_test(NAME project-dx/com
        COMMAND kirx_snapshot_runner $<TARGET_FILE:kirx> ${PROJECT_SOURCE_DIR}/tests/projects-dx/com)
    add_test(NAME example-dx/triangle
        COMMAND ${CMAKE_COMMAND}
            -DKIRX=$<TARGET_FILE:kirx>
            -DRUN_DX_WARP=ON
            -DPROJECT=${PROJECT_SOURCE_DIR}/examples/dx12_triangle
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/example-dx-triangle
            -P ${CMAKE_CURRENT_SOURCE_DIR}/build_example.cmake)
    set_tests_properties(project-dx/com example-dx/triangle PROPERTIES LABELS dx TIMEOUT 300)
    set_tests_properties(project-dx/mesh PROPERTIES LABELS "dx;vcpkg" TIMEOUT 900)
    if(vcpkg_root)
        set_tests_properties(project-dx/mesh PROPERTIES ENVIRONMENT "VCPKG_ROOT=${vcpkg_root}")
    endif()
endif()
