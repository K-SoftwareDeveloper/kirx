#pragma once

// プロジェクトのビルド（docs/tech-stack.md §4.1）。
//
// 生成した C++（モジュールごとの .hpp / .cpp）を target/ に置き、CMakeLists.txt を生成して
// CMake + Ninja でコンパイル・リンクする。CMake はユーザーからは見えない。
//
//   target/
//     CMakeLists.txt      生成する（ビルドの種類に共通）
//     kirx-state.txt      前回のビルドの記録（入力と生成したファイルのハッシュ）
//     gen/                生成した C++（main.cpp, geometry/vec.hpp, ...）
//     debug/
//       cmake/            CMake のビルドディレクトリ（-DCMAKE_BUILD_TYPE=Debug）
//       <name>            実行ファイル
//     release/            --release のとき（debug/ と同じ形）
//
// .kirx ファイルを直接ビルドするとき（`kirx build file.kirx`）は CMake を使わず、C++
// コンパイラを 直接呼ぶ（toolchain.hpp の compile_cpp）。
//
// ## CMake に渡すもの
//
//   C++ コンパイラ   Toolchain::cxx。先頭が ccache / sccache なら CMAKE_CXX_COMPILER_LAUNCHER
//   オプション       toolchain.hpp と同じ（-std=c++23 -fno-exceptions、デバッグは -g -O0、
//                    リリースは -O2 -DNDEBUG、環境変数 KIRX_CXXFLAGS）
//
//   ランチャー       CXX で指定していなければ、ccache があれば使う（KIRX_NO_CCACHE で止める）
//   リンカ           mold → lld の順に探し、あれば -fuse-ld= で使う（なければシステムのもの）
//
// これらが前回と変わったら、CMake のビルドディレクトリを作り直す（CMake はキャッシュした
// コンパイラを変えられないため）。
//
// ## 差分ビルド（docs/tech-stack.md §4.3）
//
//   1. 入力（kirx のバージョン、kirx.toml、ソースディレクトリの .kirx ファイルすべて）の
//      ハッシュ（xxHash の XXH3）が前回と同じなら、C++ への変換を省く。モジュールの間で型を
//      共有するので、変換するときはすべてのモジュールを変換する。
//   2. 変換したら、生成したファイルのハッシュを前回と比べ、変わったファイルだけ書き込む。
//      書き込まなかったファイルは更新時刻が変わらないので、Ninja がコンパイルし直さない
//      （モジュールを 1 つ変えると、そのモジュールと、それを import するモジュールだけ）。
//   3. C++ のコンパイルとリンクの差分は Ninja に任せる。
//
// 変換を省いたときは、前回の警告をもう一度表示しない（仮決め）。

#include "codegen/cpp.hpp"
#include "diag/diagnostic.hpp"
#include "driver/manifest.hpp"
#include "driver/toolchain.hpp"
#include "driver/vcpkg.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace kirx::driver {

struct CMakeProject {
    // パッケージの名前（実行ファイルの名前）。
    std::string name;
    // コンパイルする .cpp（target/gen/ からの相対パス）。
    std::vector<std::string> sources;
    // kirx/runtime.hpp のあるディレクトリ。
    std::filesystem::path runtime_include;
    // 以下は書かなくてもよい（`= {}` は、指示付き初期化で省いたときの GCC の
    // -Wmissing-field-initializers を避けるため）
    // NOLINTBEGIN(readability-redundant-member-init)
    // sources のうち、例外を有効にしてコンパイルするもの（codegen::CppFile::exceptions）。
    std::vector<std::string> exception_sources = {};
    // 一緒にコンパイルする、プロジェクトの C++ のソース（src/ の .cpp。例外を有効にする）。
    std::vector<std::filesystem::path> cpp_sources = {};
    // 足すインクルードパス（src/。`import cpp "mylib.hpp"` のヘッダを探す所）。
    std::vector<std::filesystem::path> include_dirs = {};
    // vcpkg でビルドしてリンクするライブラリ（[cpp.dependencies] の名前。vcpkg.hpp）。
    std::vector<std::string> vcpkg_ports = {};
    // pkg-config で探してリンクする OS のライブラリ（`glfw3>=3.3` の形）。
    std::vector<std::string> system_packages = {};
    // Generated IR, compiled with clang; the resulting object is linked by CXX.
    std::string llvm_source = {};
    // NOLINTEND(readability-redundant-member-init)
};

// target/CMakeLists.txt の内容。
[[nodiscard]] std::string generate_cmake_lists(const CMakeProject& project);

struct ProjectBuild {
    // プロジェクトのルート（kirx.toml のあるディレクトリ）。
    std::filesystem::path root;
    std::string name;
    bool release = false;
    // .kirx ファイルを置くディレクトリ（変更の検出に使う）。
    std::vector<std::filesystem::path> source_dirs;
    // ビルドに使うディレクトリ。空なら target/。`kirx test` は target/test/ を使い、普段の
    // ビルドの生成物と記録を上書きしない。
    std::filesystem::path target_dir;
    // C/C++ ライブラリ（[cpp.dependencies]）を用意する vcpkg（prepare_vcpkg）。なければ nullopt。
    std::optional<VcpkgSetup> vcpkg;
    // 一緒にコンパイルする C++ のソース（.cpp）を探し、インクルードパスにも足すディレクトリ。
    // 空なら root/src。（`= {}` は、指示付き初期化で書かないときの GCC の警告を避けるため）
    // NOLINTBEGIN(readability-redundant-member-init)
    std::vector<std::filesystem::path> cpp_dirs = {};
    // pkg-config で探してリンクする OS のライブラリ（[system.dependencies]）。
    std::vector<SystemDependency> system_dependencies = {};
    std::optional<std::filesystem::path> llvm_clang = std::nullopt;
    // NOLINTEND(readability-redundant-member-init)

    [[nodiscard]] std::filesystem::path target() const {
        return target_dir.empty() ? root / "target" : target_dir;
    }
};

// 前回のビルドの記録（target/kirx-state.txt）。
struct BuildState {
    // 入力のハッシュ。
    std::optional<std::uint64_t> inputs;
    // 生成したファイル（target/gen/ からのパス）と、その中身のハッシュ。
    std::map<std::string, std::uint64_t> files;
    // files のうち、例外を有効にしてコンパイルする .cpp。
    std::set<std::string> exceptions;
};

[[nodiscard]] std::uint64_t hash_text(std::string_view text);

// 入力（kirx のバージョン、kirx.toml、source_dirs の .kirx ファイル）のハッシュ。読めない
// ファイルがあれば nullopt。
[[nodiscard]] std::optional<std::uint64_t> hash_inputs(const ProjectBuild& build);

// kirx-state.txt の読み書き。読めない行は無視する。
[[nodiscard]] BuildState parse_state(std::string_view text);
[[nodiscard]] std::string format_state(const BuildState& state);

// C++ への変換。エラーがあれば（診断を表示して）nullopt を返す。
using GenerateFiles = std::function<std::optional<std::vector<codegen::CppFile>>()>;

// 実行ファイルのパス（target/debug/<name> か target/release/<name>。Windows では <name>.exe）。
[[nodiscard]] std::filesystem::path project_output(const ProjectBuild& build);

// 必要なら generate で C++ に変換して target/gen/ に書き、CMake + Ninja でビルドする。
// 成功したら true、generate が失敗したら false。CMake や Ninja が見つからなければ E0015、
// ビルドに失敗したら E0016 の診断を返す。
[[nodiscard]] std::expected<bool, diag::Diagnostic>
build_project(const ProjectBuild& build, const Toolchain& toolchain, const GenerateFiles& generate);

} // namespace kirx::driver
