# Catch2 による単体テスト（docs/tech-stack.md §2.5）

find_package(Catch2 3 CONFIG REQUIRED)
find_package(reproc++ CONFIG REQUIRED)
include(Catch)

# ランタイムの panic / println を別のプロセスで確かめるためのプログラム
# （runtime_panic_test.cpp から起動する）。ビルドの種類にかかわらず、オーバーフローを
# 検出する設定でコンパイルする。
add_executable(kirx_rt_probe
    ${PROJECT_SOURCE_DIR}/tests/runtime/probe.cpp
)
target_link_libraries(kirx_rt_probe PRIVATE
    kirx::rt
    kirx::warnings
)
target_compile_definitions(kirx_rt_probe PRIVATE
    KIRX_OVERFLOW_CHECKS=1
    # panic のメッセージを日本語で確かめる（runtime/include/kirx/lang.hpp）
    KIRX_LANG_JA
)
target_compile_options(kirx_rt_probe PRIVATE -fno-exceptions)

# テストのソースを追加したらここに書き足す
add_executable(kirx_unit_tests
    arena_test.cpp
    ast_test.cpp
    bindgen_test.cpp
    codegen_test.cpp
    diag_test.cpp
    driver_test.cpp
    format_test.cpp
    i18n_test.cpp
    kir_test.cpp
    lexer_test.cpp
    lsp_test.cpp
    main.cpp
    deps_test.cpp
    manifest_test.cpp
    parser_test.cpp
    platform_test.cpp
    runtime_int_test.cpp
    runtime_int_wrapping_test.cpp
    runtime_box_test.cpp
    runtime_defer_test.cpp
    runtime_list_test.cpp
    runtime_json_test.cpp
    runtime_map_test.cpp
    runtime_panic_test.cpp
    runtime_rc_test.cpp
    runtime_thread_test.cpp
    runtime_stdlib_test.cpp
    runtime_string_test.cpp
    simd_test.cpp
    sema_test.cpp
    sema_type_test.cpp
    snapshot_expectation_test.cpp
    source_manager_test.cpp
    version_test.cpp
)
kirx_add_utf8_manifest(kirx_unit_tests)

target_link_libraries(kirx_unit_tests PRIVATE
    Catch2::Catch2
    # main.cpp の CommandLineToArgvW
    $<$<PLATFORM_ID:Windows>:shell32>
    kirx::ast
    kirx::bindgen
    kirx::codegen
    kirx::diag
    kirx::driver
    kirx::format
    kirx::kir
    kirx::lexer
    kirx::lsp
    kirx::parser
    kirx::platform
    kirx::rt
    kirx::sema
    kirx::snapshot
    kirx::source
    kirx::version
    kirx::warnings
    reproc++
)

# 生成された version.hpp の値と比べるため、CMake 側のバージョンを渡す
target_compile_definitions(kirx_unit_tests PRIVATE
    KIRX_EXPECTED_VERSION="${PROJECT_VERSION}"
    KIRX_RT_PROBE_PATH="$<TARGET_FILE:kirx_rt_probe>"
    # codegen_test.cpp が生成したコードをコンパイルするのに使う
    KIRX_TEST_CXX="${CMAKE_CXX_COMPILER}"
    KIRX_RT_INCLUDE_DIR="${PROJECT_SOURCE_DIR}/runtime/include"
    # driver_test.cpp が tests/projects/ のプロジェクトを使う
    KIRX_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
add_dependencies(kirx_unit_tests kirx_rt_probe)

# TEST_CASE ごとに CTest のテストとして登録する。メッセージを確かめるテストが日本語なので、
# 日本語で走らせる（英語のメッセージは i18n_test.cpp で言語を切り替えて確かめる）
catch_discover_tests(kirx_unit_tests
    PROPERTIES ENVIRONMENT_MODIFICATION "KIRX_LANG=set:ja"
)
