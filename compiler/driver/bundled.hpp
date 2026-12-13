#pragma once

// kirx に同梱するライブラリ（docs/spec.md §11.4）。
//
// 同梱のライブラリは、kirx と一緒に置く kirx のパッケージ（`<同梱の置き場所>/<名前>/` に
// kirx.toml と src/）。プロジェクトのモジュールが `import gfx.glfw;` のようにパッケージの名前で
// import すると、kirx.toml に書かなくても依存に加える。そのパッケージの [cpp.dependencies]
// （vcpkg のライブラリ）と src/ の C++ のソースも、自動で使う。
//
// ## 置き場所
//
//   1. 環境変数 KIRX_LIB_DIR
//   2. kirx の実行ファイルから見た ../share/kirx/lib（インストールした場合）
//   3. kirx をビルドしたソースツリーの lib（開発中）

#include "diag/diagnostic.hpp"
#include "driver/compile.hpp"
#include "driver/manifest.hpp"
#include "source/source_manager.hpp"

#include <filesystem>
#include <optional>
#include <vector>

namespace kirx::driver {

[[nodiscard]] std::filesystem::path cpp_import_tool();

// 同梱のライブラリの置き場所。見つからなければ nullopt。
[[nodiscard]] std::optional<std::filesystem::path> bundled_dir();

// name が同梱のライブラリの名前なら、そのパッケージのディレクトリ。
[[nodiscard]] std::optional<std::filesystem::path> bundled_package(std::string_view name);

// packages（resolve_packages の結果。先頭が入口のパッケージ）のモジュールが import する同梱の
// ライブラリを packages に加え、その [cpp.dependencies] / [system.dependencies] を
// cpp_dependencies / system_dependencies に加える（同じ名前のものは加えない）。kirx.toml の誤りは
// diagnostics に報告して false。
[[nodiscard]] bool add_bundled_packages(std::vector<Package>& packages,
                                        std::vector<CppDependency>& cpp_dependencies,
                                        std::vector<SystemDependency>& system_dependencies,
                                        source::SourceManager& sources,
                                        diag::DiagnosticEngine& diagnostics);

} // namespace kirx::driver
