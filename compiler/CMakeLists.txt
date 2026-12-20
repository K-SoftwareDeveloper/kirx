# kirx コマンド本体（docs/tech-stack.md §1, §6）

find_package(CLI11 CONFIG REQUIRED)

# プロジェクトのバージョンをコードに渡す
configure_file(
    driver/version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/kirx/version.hpp
    @ONLY
)

# 生成した kirx/version.hpp を使うためのターゲット。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_version INTERFACE)
add_library(kirx::version ALIAS kirx_version)
target_include_directories(kirx_version INTERFACE
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

# メッセージの言語（英語・日本語）と対訳の表（i18n/i18n.hpp）。
add_library(kirx_i18n STATIC
    i18n/i18n.cpp
)
add_library(kirx::i18n ALIAS kirx_i18n)
target_include_directories(kirx_i18n PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_i18n PRIVATE
    kirx::warnings
)

# OS ごとに違う処理（platform/platform.hpp。docs/tech-stack.md §6）。
add_library(kirx_platform STATIC
    platform/platform.cpp
)
add_library(kirx::platform ALIAS kirx_platform)
target_include_directories(kirx_platform PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_platform PRIVATE
    kirx::warnings
    ${CMAKE_DL_LIBS}
)

# ソース管理: ファイルの読み込みと位置情報（行・列）。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_source STATIC
    source/source_manager.cpp
)
add_library(kirx::source ALIAS kirx_source)
target_include_directories(kirx_source PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_source
    PUBLIC
        kirx::i18n
    PRIVATE
        kirx::warnings
)

# エラーメッセージ（診断）: エラーコード、診断の組み立て、rustc 風の表示。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_diag STATIC
    diag/code.cpp
    diag/diagnostic.cpp
    diag/render.cpp
)
add_library(kirx::diag ALIAS kirx_diag)
target_include_directories(kirx_diag PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_diag
    PUBLIC
        kirx::source
    PRIVATE
        kirx::platform
        kirx::warnings
)

# 字句解析: ソースをトークンの列に切り分ける。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_lexer STATIC
    lexer/lexer.cpp
    lexer/literal.cpp
    lexer/token.cpp
)
add_library(kirx::lexer ALIAS kirx_lexer)
target_include_directories(kirx_lexer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_lexer
    PUBLIC
        kirx::diag
        kirx::source
    PRIVATE
        # 浮動小数リテラルの読み取り（kirx/parse_float.hpp）
        kirx::rt
        kirx::warnings
)

# AST: 構文木のノードの定義、アリーナアロケータ、デバッグ用の出力。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_ast STATIC
    ast/arena.cpp
    ast/ast.cpp
    ast/dump.cpp
)
add_library(kirx::ast ALIAS kirx_ast)
target_include_directories(kirx_ast PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_ast
    PUBLIC
        kirx::lexer
        kirx::source
    PRIVATE
        kirx::warnings
)

# 構文解析: トークンの列から AST を作る（再帰下降 + 式は Pratt パーサ）。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_parser STATIC
    parser/parser.cpp
)
add_library(kirx::parser ALIAS kirx_parser)
target_include_directories(kirx_parser PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_parser
    PUBLIC
        kirx::ast
        kirx::diag
        kirx::lexer
        kirx::source
    PRIVATE
        kirx::warnings
)

# フォーマッタ（`kirx fmt`）: トークンとコメントの並びを変えずに空白を整える。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_format STATIC
    format/format.cpp
)
add_library(kirx::format ALIAS kirx_format)
target_include_directories(kirx_format PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_format
    PUBLIC
        kirx::diag
        kirx::source
    PRIVATE
        kirx::ast
        kirx::lexer
        kirx::parser
        kirx::warnings
)

# 意味解析: 名前解決、型検査、未初期化変数の検査。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_sema STATIC
    sema/sema.cpp
    sema/stdlib.cpp
    sema/type.cpp
)
add_library(kirx::sema ALIAS kirx_sema)
target_include_directories(kirx_sema PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_sema
    PUBLIC
        kirx::ast
        kirx::diag
        kirx::lexer
        kirx::source
    PRIVATE
        kirx::warnings
)

# KIR: 型付き中間表現の定義、AST → KIR の変換、デバッグ用の出力。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_kir STATIC
    kir/dump.cpp
    kir/flatten.cpp
    kir/kir.cpp
    kir/last_use.cpp
    kir/lower.cpp
)
add_library(kirx::kir ALIAS kirx_kir)
target_include_directories(kirx_kir PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_kir
    PUBLIC
        kirx::ast
        kirx::sema
        kirx::source
    PRIVATE
        kirx::warnings
)

# C++ 生成: KIR から C++23 のソースを作る。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
add_library(kirx_codegen STATIC
    codegen/cpp.cpp
    codegen/llvm.cpp
)
add_library(kirx::codegen ALIAS kirx_codegen)
target_include_directories(kirx_codegen PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_codegen
    PUBLIC
        kirx::kir
        kirx::source
    PRIVATE
        kirx::warnings
)

# ドライバ: .kirx → C++ の一連の処理と、C++ コンパイラの呼び出し。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
find_package(reproc++ CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(xxHash CONFIG REQUIRED)
add_library(kirx_driver STATIC
    driver/add.cpp
    driver/bundled.cpp
    driver/compile.cpp
    driver/noalloc.cpp
    driver/deps.cpp
    driver/llvm_build.cpp
    driver/manifest.cpp
    driver/cmake_build.cpp
    driver/project.cpp
    driver/toolchain.cpp
    driver/update.cpp
    driver/vcpkg.cpp
)
add_library(kirx::driver ALIAS kirx_driver)
target_include_directories(kirx_driver PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_driver
    PUBLIC
        # compile.hpp が ast（ProgramAnalysis）と codegen/cpp.hpp（CppFile）を含む
        kirx::ast
        kirx::codegen
        kirx::diag
        kirx::kir
        kirx::sema
        kirx::source
    PUBLIC
        kirx::platform
    PRIVATE
        kirx::lexer
        kirx::parser
        kirx::warnings
        kirx::version
        reproc++
        tomlplusplus::tomlplusplus
        xxHash::xxhash
)
# 開発中（インストールしていないとき）にランタイムのヘッダを見つけるため
target_compile_definitions(kirx_driver PRIVATE
    KIRX_SOURCE_RUNTIME_INCLUDE="${PROJECT_SOURCE_DIR}/runtime/include"
    KIRX_SOURCE_LIB_DIR="${PROJECT_SOURCE_DIR}/lib"
    KIRX_SOURCE_TRIPLETS_DIR="${PROJECT_SOURCE_DIR}/triplets"
    KIRX_SOURCE_INSTALL_SCRIPT="${PROJECT_SOURCE_DIR}/install.sh"
)

# LSP サーバー（`kirx lsp`。docs/tech-stack.md §5.1）。
# kirx 本体と単体テスト (tests/unit/) の両方から使う。
find_package(nlohmann_json CONFIG REQUIRED)
add_library(kirx_lsp STATIC
    lsp/analysis.cpp
    lsp/completion.cpp
    lsp/hover.cpp
    lsp/index.cpp
    lsp/json_rpc.cpp
    lsp/position.cpp
    lsp/server.cpp
    lsp/symbols.cpp
    lsp/uri.cpp
)
add_library(kirx::lsp ALIAS kirx_lsp)
target_include_directories(kirx_lsp PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_lsp
    PUBLIC
        # analysis.hpp が driver/compile.hpp（ProgramAnalysis）を含む
        kirx::driver
        kirx::source
        nlohmann_json::nlohmann_json
    PRIVATE
        kirx::ast
        kirx::diag
        kirx::format
        kirx::sema
        kirx::version
        kirx::warnings
)
# 例外を使わない方針（docs/tech-stack.md §2.1）。型を確かめずに値を取り出すと abort する。
# 使う側（単体テスト）とそろえるため PUBLIC にする
target_compile_definitions(kirx_lsp PUBLIC JSON_NOEXCEPTION)

# C のヘッダから extern cpp の宣言を生成する（`kirx bindgen`）。libclang は実行時に読み込む
# ので、ビルドに要るのはヘッダ（clang-c/Index.h）だけ。なければ bindgen なしでビルドする
# （macOS は Homebrew の llvm、Windows は MSYS2 の clang か LLVM の公式のインストーラ）
find_path(KIRX_CLANG_C_INCLUDE clang-c/Index.h
    PATHS /usr/lib/llvm-21/include /usr/lib/llvm-20/include /usr/lib/llvm-19/include
          /usr/lib/llvm-18/include
          /opt/homebrew/opt/llvm/include /usr/local/opt/llvm/include
          "C:/Program Files/LLVM/include"
)
add_library(kirx_bindgen STATIC
    bindgen/bindgen.cpp
    bindgen/vk_registry.cpp
    bindgen/xml.cpp
)
add_library(kirx::bindgen ALIAS kirx_bindgen)
target_include_directories(kirx_bindgen PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kirx_bindgen
    PUBLIC
        kirx::diag
    PRIVATE
        kirx::platform
        kirx::warnings
)
if(KIRX_CLANG_C_INCLUDE)
    target_include_directories(kirx_bindgen SYSTEM PRIVATE ${KIRX_CLANG_C_INCLUDE})
    target_compile_definitions(kirx_bindgen PRIVATE KIRX_HAVE_LIBCLANG=1)
else()
    message(STATUS "clang-c/Index.h が見つからないので、kirx bindgen なしでビルドする")
    target_compile_definitions(kirx_bindgen PRIVATE KIRX_HAVE_LIBCLANG=0)
endif()

add_executable(kirx
    driver/main.cpp
)
kirx_add_utf8_manifest(kirx)

target_include_directories(kirx PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(kirx PRIVATE
    CLI11::CLI11
    kirx::bindgen
    kirx::diag
    kirx::driver
    kirx::format
    kirx::lsp
    kirx::platform
    kirx::source
    kirx::version
    kirx::warnings
    reproc++
)

# インストール（`cmake --install`）: bin/kirx。ランタイムは runtime/CMakeLists.txt で入れる。
install(TARGETS kirx RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# 同梱のライブラリ（driver/bundled.hpp）: share/kirx/lib
install(DIRECTORY ${PROJECT_SOURCE_DIR}/lib/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx/lib
)
# vcpkg の triplet（Windows で、ライブラリを Clang でビルドする）: share/kirx/triplets
install(DIRECTORY ${PROJECT_SOURCE_DIR}/triplets/
    DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx/triplets
)
# セットアップ・更新のスクリプト（driver/update.hpp。`kirx update` が呼ぶ）: share/kirx/install.sh
install(PROGRAMS ${PROJECT_SOURCE_DIR}/install.sh
    DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx
)
install(FILES ${PROJECT_SOURCE_DIR}/tools/import_cpp.py
    DESTINATION ${CMAKE_INSTALL_DATADIR}/kirx/tools
)
