#pragma once

// .kirx ファイルを C++ のソースにするまで（docs/spec.md §2 の前半）。
//
//   読み込み → 字句解析・構文解析 → 意味解析 → 入口の検査 → KIR への変換 → C++ 生成
//
// 型エラーなどはすべてここで見つけて報告する。ここを通った C++ がコンパイルできなければ
// kirx のバグ（docs/spec.md §2）。

#include "ast/arena.hpp"
#include "ast/ast.hpp"
#include "codegen/cpp.hpp"
#include "diag/diagnostic.hpp"
#include "kir/kir.hpp"
#include "sema/sema.hpp"
#include "source/source_manager.hpp"

#include <cstddef>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kirx::driver {

// コンパイルの設定。
struct ProgramOptions {
    // `kirx test` 用にコンパイルする。入口の main は要らず、テストを走らせる main を作る
    // （codegen::CppOptions::test_entry_point）。テストは入口のパッケージのモジュールから探す。
    bool test = false;
    bool library = false;
    // import されていなくても読むモジュールのファイル（入口のパッケージの src/ の中）。
    // `kirx test` で、src/ の .kirx ファイルすべてのテストを走らせるのに使う。
    std::vector<std::filesystem::path> extra_modules;
    // ディスクの代わりに使うファイルの内容（絶対パス → 内容）。LSP で、エディタで開いていて
    // 保存していないファイルを読むのに使う。ここにあるファイルはディスクになくてもよい。
    std::map<std::filesystem::path, std::string> overlays;
};

// 1 つのファイルにまとめた C++ のソース。
struct CppProgram {
    // プログラム本体（-fno-exceptions でコンパイルする）。
    std::string main;
    // C++ の関数（`extern cpp`）を呼ぶラッパー（例外を有効にして別にコンパイルする。
    // codegen::generate_cpp_bridge）。C++ の関数がなければ空。
    std::string bridge;
    // main も例外を有効にしてコンパイルするなら true（C++ のヘッダをインクルードするとき。
    // codegen::includes_cpp_headers）。
    bool exceptions = false;
};

// path の .kirx ファイルを入口のモジュールとするプログラムを C++ のソースにする。import した
// モジュールは、path のあるディレクトリから探す（compile_program）。
[[nodiscard]] std::optional<CppProgram> compile_to_cpp(const std::string& path,
                                                       source::SourceManager& sources,
                                                       diag::DiagnosticEngine& diagnostics,
                                                       const ProgramOptions& options = {});

// root_file を入口のモジュールとするプログラムを C++ のソースにする。エラーがあれば
// diagnostics に報告して nullopt を返す（警告だけなら C++ を返す）。ファイルは sources に
// 登録する（診断の表示に使う）。
//
// `import a.b;` のモジュールは src_dir/a/b.kirx から読む。入口のモジュールから import を
// たどって届くモジュールだけを読む（ファイルがなければ意味解析が E0013 を報告する）。
[[nodiscard]] std::optional<CppProgram> compile_program(const std::filesystem::path& root_file,
                                                        const std::filesystem::path& src_dir,
                                                        source::SourceManager& sources,
                                                        diag::DiagnosticEngine& diagnostics,
                                                        const ProgramOptions& options = {});

// プログラムを作るパッケージ 1 つ（docs/spec.md §10, §11.1）。
struct Package {
    // パッケージの名前。依存するパッケージのモジュールのパスの先頭になる（入口のパッケージの
    // モジュールには付けない）。
    std::string name;
    // .kirx ファイルを置くディレクトリ（<パッケージ>/src）。
    std::filesystem::path src_dir;
    // 依存するパッケージ: 名前 → packages の添字。
    std::map<std::string, std::size_t> dependencies;
    // import から自動で加えた同梱パッケージは、同名のローカルモジュールより優先度が低い。
    bool bundled = false;
};

// packages（先頭が入口のパッケージ）からなるプログラムを、モジュールごとの .hpp / .cpp にする
// （codegen::generate_cpp_files）。プロジェクトのビルドで使う。入口のモジュールは root_file。
//
// `import a.b;` は、a が import するモジュールのパッケージの依存の名前なら、そのパッケージの
// src/b.kirx（`import a;` だけなら src/lib.kirx）。そうでなければ同じパッケージの
// src/a/b.kirx。
[[nodiscard]] std::optional<std::vector<codegen::CppFile>>
compile_program_files(std::span<const Package> packages, const std::filesystem::path& root_file,
                      source::SourceManager& sources, diag::DiagnosticEngine& diagnostics,
                      const ProgramOptions& options = {});

// 意味解析まで済ませたプログラム。意味解析の結果は AST を指すので、AST と一緒に持つ。
// 場所が変わらないように、unique_ptr に入れて受け渡す。
struct ProgramAnalysis {
    ast::Arena arena;
    std::deque<ast::File> files;
    // 先頭が入口のモジュール。
    std::vector<sema::ModuleInput> modules;
    // modules と同じ順の、モジュールのあるパッケージ（packages の添字）。
    std::vector<std::size_t> module_package;
    // 意味解析の結果。ファイルを読めなかった（E0001 など）ときは、意味解析をしないので空。
    // エラーがあっても、調べられたところまでの結果が入る。
    std::optional<sema::Analysis> analysis;
    // noalloc の検査で作った KIR をコード生成でも使う。
    std::optional<kir::Module> checked_module;
};

// packages（先頭が入口のパッケージ）からなるプログラムを、入口のモジュール root_file から
// import をたどって読み、意味解析する（compile_program_files の前半）。エラーは diagnostics に
// 報告する。入口の main の検査（check_entry_point）はしない。
[[nodiscard]] std::unique_ptr<ProgramAnalysis>
analyze_program(std::span<const Package> packages, const std::filesystem::path& root_file,
                source::SourceManager& sources, diag::DiagnosticEngine& diagnostics,
                const ProgramOptions& options = {});

// 実行ファイルの入口になる main 関数があり、形が正しいか検査する（E0003 / E0004）。
// 入口になれるのは `void main()` と `int main()`（i32。戻り値が終了コードになる）だけ。
// analysis はエラーなく終わった意味解析の結果、file は解析したファイル。
void check_entry_point(const sema::Analysis& analysis, const source::SourceFile& file,
                       diag::DiagnosticEngine& diagnostics);

} // namespace kirx::driver
