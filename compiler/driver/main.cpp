// kirx コマンド（docs/spec.md §11）。
//
//   kirx new     <name>
//   kirx build [<file.kirx>] [-o <出力>] [--release] [--emit-cpp <path>]
//   kirx run     [<file.kirx>] [--release] [-- <プログラムの引数>...]
//   kirx test    [<file.kirx>] [<filter>] [--release]
//   kirx fmt     [<file.kirx>...] [--check]
//
// .kirx ファイルを渡せば、そのファイルだけをビルドする。渡さなければ、今いるディレクトリから
// 親へ kirx.toml を探し、そのプロジェクトをビルドする（実行ファイルは target/debug/<name>、
// --release なら target/release/<name>）。
//
// 終了コード:
//   build  成功なら 0、コンパイルエラーなどで失敗したら 1
//   run    ビルドに失敗したら 1。成功したら、実行したプログラムの終了コード
//          （Linux・macOS でシグナルで止まったときは 128 + シグナル番号）
//   test   すべてのテストが通れば 0、失敗したテストがあるかビルドに失敗したら 1
//   fmt    成功なら 0。エラーのあるファイルがあるか、--check で整形されていないファイルが
//          あれば 1

#include "bindgen/bindgen.hpp"
#include "codegen/llvm.hpp"
#include "kir/lower.hpp"
#include "diag/diagnostic.hpp"
#include "diag/render.hpp"
#include "driver/add.hpp"
#include "driver/build_timing.hpp"
#include "driver/bundled.hpp"
#include "driver/cmake_build.hpp"
#include "driver/compile.hpp"
#include "driver/deps.hpp"
#include "driver/manifest.hpp"
#include "driver/project.hpp"
#include "driver/toolchain.hpp"
#include "driver/update.hpp"
#include "format/format.hpp"
#include "i18n/i18n.hpp"
#include "lsp/server.hpp"
#include "platform/platform.hpp"
#include "source/source_manager.hpp"

#include <kirx/version.hpp>

#include <CLI/CLI.hpp>
#include <reproc++/reproc.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using kirx::diag::Diagnostic;
using kirx::diag::DiagnosticEngine;
using kirx::source::SourceManager;
namespace i18n = kirx::i18n;

constexpr int kFailure = 1;

void print_diagnostic(const Diagnostic& diagnostic, const SourceManager& sources) {
    const kirx::diag::RenderOptions options{
        .color = kirx::diag::should_use_color(stderr),
    };
    const std::string text = kirx::diag::render(diagnostic, sources, options);
    std::fwrite(text.data(), 1, text.size(), stderr);
}

void print_diagnostics(const DiagnosticEngine& diagnostics, const SourceManager& sources) {
    for (const Diagnostic& d : diagnostics.diagnostics()) {
        print_diagnostic(d, sources);
    }
}

// 一時ディレクトリ。破棄するときに中身ごと消す。
class TempDir {
public:
    static std::expected<TempDir, std::string> create() {
        auto dir = kirx::platform::make_temp_dir("kirx-");
        if (!dir) {
            return std::unexpected{std::move(dir.error())};
        }
        return TempDir{std::move(*dir)};
    }

    TempDir(TempDir&& other) noexcept : path_(std::exchange(other.path_, {})) {}

    TempDir& operator=(TempDir&&) = delete;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    ~TempDir() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    explicit TempDir(std::filesystem::path path) : path_(std::move(path)) {}

    std::filesystem::path path_;
};

Diagnostic cannot_write(const std::filesystem::path& path, std::string_view reason) {
    return Diagnostic::error(kirx::diag::Code::CannotWriteFile,
                             i18n::format("{} を書き込めない", path.string()))
        .note(std::string{reason});
}

std::expected<void, Diagnostic> write_file(const std::filesystem::path& path,
                                           std::string_view contents) {
    std::ofstream out{path, std::ios::binary | std::ios::trunc};
    if (!out) {
        return std::unexpected{cannot_write(path, i18n::tr("ファイルを開けない"))};
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.close();
    if (!out) {
        return std::unexpected{cannot_write(path, i18n::tr("書き込みに失敗した"))};
    }
    return {};
}

struct BuildRequest {
    std::string source;
    std::filesystem::path output;
    bool release = false;
    // 空でなければ、生成した C++ をここにも書き出す。
    std::string emit_cpp;
};

// .kirx ファイルから実行ファイルを作る。診断はすべて表示する。成功したら true。
bool build(const BuildRequest& request, const std::filesystem::path& work_dir,
           const kirx::driver::ProgramOptions& options = {}) {
    SourceManager sources;
    DiagnosticEngine diagnostics;
    const auto cpp = kirx::driver::time_build_step("frontend", [&] {
        return kirx::driver::compile_to_cpp(request.source, sources, diagnostics, options);
    });
    print_diagnostics(diagnostics, sources);
    if (!cpp) {
        return false;
    }

    const auto fail = [&](const Diagnostic& d) {
        print_diagnostic(d, sources);
        return false;
    };

    if (!request.emit_cpp.empty()) {
        if (auto written = write_file(request.emit_cpp, cpp->main); !written) {
            return fail(written.error());
        }
        if (!cpp->bridge.empty()) {
            // C++ の関数を呼ぶラッパーは、隣の <名前>.bridge.cpp に書く
            std::filesystem::path bridge_path{request.emit_cpp};
            bridge_path.replace_extension(kirx::codegen::kBridgeSuffix);
            if (auto written = write_file(bridge_path, cpp->bridge); !written) {
                return fail(written.error());
            }
        }
    }

    const auto toolchain = kirx::driver::find_toolchain();
    if (!toolchain) {
        return fail(toolchain.error());
    }
    const std::filesystem::path cpp_path = work_dir / "main.cpp";
    if (auto written = write_file(cpp_path, cpp->main); !written) {
        return fail(written.error());
    }
    kirx::driver::CompileOptions compile_options{
        .release = request.release,
        // `import cpp "mylib.hpp"` のヘッダは、.kirx ファイルのあるディレクトリから探す
        .include_dirs = {std::filesystem::absolute(request.source).parent_path()},
        .bridge = {},
        .exceptions = cpp->exceptions,
    };
    if (!cpp->bridge.empty()) {
        compile_options.bridge = work_dir / "main.bridge.cpp";
        if (auto written = write_file(compile_options.bridge, cpp->bridge); !written) {
            return fail(written.error());
        }
    }
    const auto compiled = kirx::driver::time_build_step("native-build", [&] {
        return kirx::driver::compile_cpp(*toolchain, cpp_path, request.output, compile_options);
    });
    if (!compiled) {
        return fail(compiled.error());
    }
    return true;
}

// `kirx build` の出力先を決めていないときの既定値: ソースの拡張子を取ったもの
// （拡張子がなければ .out を付ける。ソースを上書きしないため）。Windows では .exe を付ける。
std::filesystem::path default_output(const std::string& source) {
    std::filesystem::path path{source};
    if constexpr (!kirx::platform::kExecutableSuffix.empty()) {
        return path.replace_extension(kirx::platform::kExecutableSuffix);
    }
    if (path.has_extension()) {
        return path.replace_extension();
    }
    return path += ".out";
}

std::expected<TempDir, int> make_work_dir() {
    auto dir = TempDir::create();
    if (!dir) {
        const SourceManager none;
        print_diagnostic(Diagnostic::error(kirx::diag::Code::CannotWriteFile,
                                           i18n::tr("一時ディレクトリを作れない"))
                             .note(dir.error()),
                         none);
        return std::unexpected{kFailure};
    }
    return std::move(*dir);
}

// ビルドするプロジェクト（kirx.toml のあるディレクトリ）。
struct Project {
    std::filesystem::path root;
    kirx::driver::Manifest manifest;

    [[nodiscard]] std::filesystem::path main_source() const {
        return root / "src" / kirx::source::kMainFile;
    }

    [[nodiscard]] kirx::driver::ProjectBuild build(bool release) const {
        return {
            .root = root,
            .name = manifest.name,
            .release = release,
            .source_dirs = {root / "src"},
            .target_dir = {},
            .vcpkg = std::nullopt,
        };
    }
};

// 今いるディレクトリから kirx.toml を探して読む。なければ報告して nullopt。
std::optional<Project> find_project() {
    std::error_code ec;
    const auto root = kirx::driver::find_project_root(std::filesystem::current_path(ec));
    if (!root) {
        const SourceManager none;
        print_diagnostic(
            Diagnostic::error(kirx::diag::Code::ManifestNotFound,
                              i18n::tr("kirx.toml が見つからない（今いるディレクトリとその親）"))
                .help(i18n::tr("`kirx new <name>` でプロジェクトを作るか、`kirx build "
                               "file.kirx` のように "
                               ".kirx ファイルを渡す")),
            none);
        return std::nullopt;
    }
    SourceManager sources;
    DiagnosticEngine diagnostics;
    auto manifest = kirx::driver::load_manifest(*root / "kirx.toml", sources, diagnostics);
    print_diagnostics(diagnostics, sources);
    if (!manifest) {
        return std::nullopt;
    }
    return Project{.root = *root, .manifest = std::move(*manifest)};
}

// dir の下の .kirx ファイルすべて（名前の順）。
std::vector<std::filesystem::path> source_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == kirx::source::kExtension) {
            files.push_back(it->path());
        }
    }
    std::ranges::sort(files);
    return files;
}

// プロジェクトをビルドする（src/ の .kirx を C++ にして、CMake + Ninja でビルドする）。成功したら
// 実行ファイルのパス。診断はすべて表示する。
//
// test なら `kirx test` 用にビルドする（src/ の .kirx
// ファイルすべてのテストを走らせる実行ファイル を target/test/ に作る）。
std::optional<std::filesystem::path> build_project(const Project& project, bool release,
                                                   bool test = false) {
    const SourceManager none;
    const auto toolchain = kirx::driver::find_toolchain();
    if (!toolchain) {
        print_diagnostic(toolchain.error(), none);
        return std::nullopt;
    }

    // 依存するパッケージを用意する（診断が kirx.toml を指せるよう、同じ SourceManager で
    // 読み直す）
    std::optional<std::vector<kirx::driver::Package>> packages;
    std::optional<kirx::driver::Manifest> manifest;
    {
        SourceManager sources;
        DiagnosticEngine diagnostics;
        manifest = kirx::driver::load_manifest(project.root / "kirx.toml", sources, diagnostics);
        if (manifest) {
            packages = kirx::driver::time_build_step("package-resolution", [&] {
                return kirx::driver::resolve_packages(project.root, *manifest, sources, diagnostics);
            });
        }
        // import した同梱のライブラリ（gfx など）を加え、その C/C++ ライブラリも使う
        if (manifest && packages &&
            !kirx::driver::add_bundled_packages(*packages, manifest->cpp_dependencies,
                                                manifest->system_dependencies, sources,
                                                diagnostics)) {
            packages.reset();
        }
        print_diagnostics(diagnostics, sources);
        if (!manifest || !packages) {
            return std::nullopt;
        }
    }
    // C/C++ ライブラリ（[cpp.dependencies]）のための vcpkg を用意する
    auto vcpkg = kirx::driver::time_build_step("vcpkg-preparation", [&] {
        return kirx::driver::prepare_vcpkg(project.root, *manifest);
    });
    if (!vcpkg) {
        print_diagnostic(vcpkg.error(), none);
        return std::nullopt;
    }

    kirx::driver::ProgramOptions options;
    std::filesystem::path root_file = project.main_source();
    if (test) {
        options.test = true;
        options.extra_modules = source_files(project.root / "src");
        // ライブラリ（src/main.kirx がなく src/lib.kirx がある）なら lib.kirx を入口にする
        std::error_code ec;
        if (!std::filesystem::is_regular_file(root_file, ec) &&
            std::filesystem::is_regular_file(project.root / "src" / kirx::source::kLibFile, ec)) {
            root_file = project.root / "src" / kirx::source::kLibFile;
        }
    }
    const auto generate = [&] -> std::optional<std::vector<kirx::codegen::CppFile>> {
        SourceManager sources;
        DiagnosticEngine diagnostics;
        auto files = kirx::driver::compile_program_files(*packages, root_file, sources, diagnostics,
                                                         options);
        print_diagnostics(diagnostics, sources);
        return files;
    };
    kirx::driver::ProjectBuild build = project.build(release);
    if (test) {
        build.target_dir = project.root / "target" / "test";
    }
    build.source_dirs.clear();
    for (const kirx::driver::Package& package : *packages) {
        build.source_dirs.push_back(package.src_dir);
    }
    // C++ のソースとヘッダは、入口のパッケージと同梱のライブラリの src/ から
    build.cpp_dirs.push_back(project.root / "src");
    for (const kirx::driver::Package& package : *packages) {
        const std::optional<std::filesystem::path> bundled =
            kirx::driver::bundled_package(package.name);
        if (bundled && package.src_dir == *bundled / "src") {
            build.cpp_dirs.push_back(package.src_dir);
        }
    }
    build.vcpkg = std::move(*vcpkg);
    build.system_dependencies = manifest->system_dependencies;
    const auto built = kirx::driver::build_project(build, *toolchain, generate);
    if (!built) {
        print_diagnostic(built.error(), none);
        return std::nullopt;
    }
    if (!*built) {
        return std::nullopt;
    }
    return kirx::driver::project_output(build);
}

unsigned clang_major_version() {
    const auto result =
        kirx::driver::run_command({"clang", "-dumpversion"}, kirx::driver::compiler_env());
    if (result && result->status == 0) {
        const auto& output = result->output;
        unsigned major = 0;
        const auto parsed = std::from_chars(output.data(), output.data() + output.size(), major);
        if (parsed.ec == std::errc{}) {
            return major;
        }
    }
    // Allow emit-llvm without a local clang, targeting LLVM 19 by default.
    return 19;
}

int emit_llvm(const std::filesystem::path& file, const std::filesystem::path& binary = {}) {
    SourceManager sources;
    DiagnosticEngine diagnostics;
    const std::vector<kirx::driver::Package> packages{
        {.name = {}, .src_dir = file.parent_path(), .dependencies = {}}};
    const auto program = kirx::driver::analyze_program(packages, file, sources, diagnostics);
    if (program->analysis && !diagnostics.has_errors()) {
        kirx::driver::check_entry_point(*program->analysis,
                                        sources.file(program->modules.front().file->file), diagnostics);
    }
    print_diagnostics(diagnostics, sources);
    if (!program->analysis || diagnostics.has_errors()) {
        return kFailure;
    }
    const auto ir = kirx::codegen::generate_llvm(kirx::kir::lower(*program->analysis), sources,
                                                 clang_major_version);
    if (!ir) {
        std::println(stderr, "Unsupported LLVM input: unsupported type, expression or statement");
        return kFailure;
    }
    if (binary.empty()) {
        std::print("{}", ir->ir);
        return 0;
    }
    auto temp = make_work_dir();
    if (!temp) {
        return temp.error();
    }
    const auto path = temp->path() / "program.ll";
    if (auto written = write_file(path, ir->ir); !written) {
        print_diagnostic(written.error(), sources);
        return kFailure;
    }
    std::vector<std::string> command{"clang", "-O2", path.string(), "-o", binary.string()};
    if (ir->runtime) {
        const auto toolchain = kirx::driver::find_toolchain();
        if (!toolchain) {
            print_diagnostic(toolchain.error(), sources);
            return kFailure;
        }
        const auto& include = toolchain->runtime_include;
        if (ir->files || ir->json || ir->process || ir->threads) {
            // Clang handles IR. Use the configured C++23 toolchain for std::expected.
            auto object = (temp->path() / "program.o").string();
            command.back() = object;
            command.push_back("-c");
            auto compiled = kirx::driver::run_command(command, kirx::driver::compiler_env());
            if (!compiled || compiled->status != 0) {
                std::println(stderr, "LLVM object generation failed: {}",
                             compiled ? compiled->output : compiled.error());
                return kFailure;
            }
            command = toolchain->cxx;
            command.insert(command.end(), {"-O2", object, "-o", binary.string()});
            if (ir->threads) {
                command.emplace_back("-DKIRX_LLVM_THREADS");
            }
            if (ir->files) {
                command.emplace_back("-DKIRX_LLVM_FILES");
            }
            if (ir->json) {
                command.emplace_back("-DKIRX_LLVM_JSON");
            }
            if (ir->process) {
                command.emplace_back("-DKIRX_LLVM_PROCESS");
            }
        } else {
            command.front() = "clang++";
        }
        if (kirx::i18n::language() == kirx::i18n::Language::Japanese) {
            command.emplace_back("-DKIRX_LANG_JA");
        }
        command.insert(command.end(), {"-std=c++23", "-I" + include.string(),
                                       (include.parent_path() / "llvm_support.cpp").string()});
    }
    const auto result = kirx::driver::run_command(command, kirx::driver::compiler_env());
    if (!result || result->status != 0) {
        std::println(stderr, "LLVM build failed (clang): {}",
                     result ? result->output : result.error());
        return kFailure;
    }
    return 0;
}

int export_cpp(const std::filesystem::path& file, const std::filesystem::path& directory) {
    SourceManager sources;
    DiagnosticEngine diagnostics;
    kirx::driver::ProgramOptions options;
    options.library = true;
    const std::vector<kirx::driver::Package> packages{
        {.name = {}, .src_dir = file.parent_path(), .dependencies = {}}};
    const auto files = kirx::driver::compile_program_files(packages, file, sources, diagnostics,
                                                           options);
    print_diagnostics(diagnostics, sources);
    if (!files) {
        return kFailure;
    }
    // A fresh directory prevents overwriting host sources or linking stale modules.
    std::error_code ec;
    if (!std::filesystem::create_directories(directory, ec)) {
        std::println(stderr, "Cannot create new output directory '{}': {}",
                     directory.string(), ec ? ec.message() : "already exists");
        return kFailure;
    }
    for (const auto& unit : *files) {
        const auto path = directory / unit.path;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            std::println(stderr, "{}", ec.message());
            return kFailure;
        }
        if (auto written = write_file(path, unit.content); !written) {
            print_diagnostic(written.error(), sources);
            return kFailure;
        }
    }
    return 0;
}

int run_build(BuildRequest request) {
    if (request.source.empty()) {
        const std::optional<Project> project = find_project();
        if (!project) {
            return kFailure;
        }
        if (!request.emit_cpp.empty() || !request.output.empty()) {
            // 使い方の誤り（CLI11 の解析エラーと同じ扱いで、診断コードは付けない）
            std::fputs(
                i18n::tr(
                    "プロジェクトのビルドでは -o と --emit-cpp を使えない（実行ファイルは "
                    "target/debug/ か target/release/ に、生成した C++ は target/gen/ に置く）\n"),
                stderr);
            return kFailure;
        }
        const std::optional<std::filesystem::path> binary =
            build_project(*project, request.release);
        if (!binary) {
            return kFailure;
        }
        // プログラムの出力と混ざらないよう、kirx の報告は標準エラー出力に書く
        std::error_code ec;
        const std::filesystem::path cwd = std::filesystem::current_path(ec);
        std::println(stderr, "{}",
                     i18n::format("{} をビルドした",
                                  (ec ? *binary : binary->lexically_relative(cwd)).string()));
        return 0;
    }
    if (request.output.empty()) {
        request.output = default_output(request.source);
    }
    auto work_dir = make_work_dir();
    if (!work_dir) {
        return work_dir.error();
    }
    return build(request, work_dir->path()) ? 0 : kFailure;
}

int run_program(const std::filesystem::path& binary, const std::vector<std::string>& args) {
    std::vector<std::string> command{binary.string()};
    command.insert(command.end(), args.begin(), args.end());

    // kirx 自身の出力を先に書き出しておく（プログラムの出力と順番が入れ替わらないように）
    std::fflush(stdout);
    std::fflush(stderr);

    reproc::process process;
    reproc::options options;
    options.redirect.parent = true;
    const SourceManager none;
    if (const std::error_code ec = process.start(command, options)) {
        print_diagnostic(Diagnostic::error(kirx::diag::Code::CannotRunProgram,
                                           i18n::tr("ビルドしたプログラムを起動できない"))
                             .note(ec.message()),
                         none);
        return kFailure;
    }
    const auto [status, ec] = process.wait(reproc::infinite);
    if (ec) {
        print_diagnostic(Diagnostic::error(kirx::diag::Code::CannotRunProgram,
                                           i18n::tr("プログラムの終了を待てない"))
                             .note(ec.message()),
                         none);
        return kFailure;
    }
    if (const std::optional<int> signal = kirx::platform::terminating_signal(status)) {
        const std::string message = i18n::format("プログラムがシグナル {} で止まった\n", *signal);
        std::fputs(message.c_str(), stderr);
        return 128 + *signal;
    }
    return status;
}

int run_run(std::string source, bool release, bool llvm, std::vector<std::string> args) {
    if (!source.empty() && !source.ends_with(kirx::source::kExtension)) {
        // `kirx run -- a b`（プロジェクトを実行する）の a は、プログラムの引数
        args.insert(args.begin(), std::move(source));
        source.clear();
    }
    if (llvm && (source.empty() || !release)) {
        std::println(stderr, "--llvm requires a .kirx file and --release");
        return kFailure;
    }
    if (source.empty()) {
        const std::optional<Project> project = find_project();
        if (!project) {
            return kFailure;
        }
        const std::optional<std::filesystem::path> binary = build_project(*project, release);
        if (!binary) {
            return kFailure;
        }
        return run_program(*binary, args);
    }
    auto work_dir = make_work_dir();
    if (!work_dir) {
        return work_dir.error();
    }
    const std::filesystem::path binary =
        work_dir->path() / ("program" + std::string{kirx::platform::kExecutableSuffix});
    if (llvm) {
        return emit_llvm(source, binary) == 0 ? run_program(binary, args) : kFailure;
    }
    const BuildRequest request{
        .source = source,
        .output = binary,
        .release = release,
        .emit_cpp = {},
    };
    if (!build(request, work_dir->path())) {
        return kFailure;
    }
    return run_program(binary, args);
}

// テストの実行ファイル binary のテストを 1 つずつ別のプロセスで走らせる。filter が空でなければ、
// 名前に filter を含むテストだけ。すべて通れば 0。
int run_tests(const std::filesystem::path& binary, std::string_view filter) {
    const SourceManager none;
    const auto fail = [&](std::string note) {
        print_diagnostic(Diagnostic::error(kirx::diag::Code::CannotRunProgram,
                                           i18n::tr("テストの実行ファイルを実行できない"))
                             .note(std::move(note)),
                         none);
        return kFailure;
    };
    const auto listed = kirx::driver::run_command({binary.string(), "--list"}, {});
    if (!listed) {
        return fail(listed.error());
    }
    if (listed->status != 0) {
        return fail(listed->output);
    }
    std::vector<std::string> names;
    std::string_view rest = listed->output;
    while (!rest.empty()) {
        const std::size_t newline = rest.find('\n');
        const std::string_view name = rest.substr(0, newline);
        if (!name.empty() && name.contains(filter)) {
            names.emplace_back(name);
        }
        rest.remove_prefix(newline == std::string_view::npos ? rest.size() : newline + 1);
    }
    if (names.empty()) {
        std::println("{}", i18n::tr("テストがない（`void test_名前()` の関数がテストになる）"));
        return 0;
    }

    std::println("{}", i18n::format("{} 個のテストを走らせる", names.size()));
    std::vector<std::pair<std::string, std::string>> failures;
    for (const std::string& name : names) {
        const auto result = kirx::driver::run_command({binary.string(), "--run", name}, {});
        if (!result) {
            return fail(result.error());
        }
        if (result->status == 0) {
            std::println("test {} ... ok", name);
            continue;
        }
        std::println("{}", i18n::format("test {} ... 失敗", name));
        std::string output = result->output;
        if (const std::optional<int> signal = kirx::platform::terminating_signal(result->status)) {
            output += i18n::format("（シグナル {} で止まった）", *signal);
        }
        while (output.ends_with('\n')) {
            output.pop_back();
        }
        failures.emplace_back(name, std::move(output));
    }
    for (const auto& [name, output] : failures) {
        std::println("\n---- {} ----\n{}", name, output);
    }
    std::println("{}", i18n::format("\n結果: {} 個成功、{} 個失敗", names.size() - failures.size(),
                                    failures.size()));
    return failures.empty() ? 0 : kFailure;
}

int run_test(std::string source, std::string filter, bool release) {
    if (!source.empty() && !source.ends_with(kirx::source::kExtension)) {
        // `kirx test name`（プロジェクトのテストを名前で絞る）
        filter = std::move(source);
        source.clear();
    }
    if (source.empty()) {
        const std::optional<Project> project = find_project();
        if (!project) {
            return kFailure;
        }
        const std::optional<std::filesystem::path> binary =
            build_project(*project, release, /*test=*/true);
        if (!binary) {
            return kFailure;
        }
        return run_tests(*binary, filter);
    }
    auto work_dir = make_work_dir();
    if (!work_dir) {
        return work_dir.error();
    }
    const std::filesystem::path binary =
        work_dir->path() / ("tests" + std::string{kirx::platform::kExecutableSuffix});
    const BuildRequest request{
        .source = source,
        .output = binary,
        .release = release,
        .emit_cpp = {},
    };
    if (!build(request, work_dir->path(), {.test = true, .extra_modules = {}, .overlays = {}})) {
        return kFailure;
    }
    return run_tests(binary, filter);
}

// .kirx ファイルを整形する。files が空なら、プロジェクトの src/ の .kirx ファイルすべて。check
// なら 書き換えずに、整形されていないファイルを報告する。
int run_fmt(std::vector<std::string> files, bool check) {
    std::vector<std::filesystem::path> paths(files.begin(), files.end());
    if (paths.empty()) {
        const std::optional<Project> project = find_project();
        if (!project) {
            return kFailure;
        }
        paths = source_files(project->root / "src");
    }
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    const auto display = [&](const std::filesystem::path& path) {
        const std::filesystem::path relative = path.lexically_relative(cwd);
        return (ec || relative.empty() || relative.string().starts_with("..") ? path : relative)
            .string();
    };
    bool failed = false;
    std::vector<std::string> unformatted;
    for (const std::filesystem::path& path : paths) {
        SourceManager sources;
        DiagnosticEngine diagnostics;
        const auto id = sources.load_file(display(path));
        if (!id) {
            diagnostics.report(kirx::diag::load_error_diagnostic(id.error()));
            print_diagnostics(diagnostics, sources);
            failed = true;
            continue;
        }
        const std::optional<std::string> formatted =
            kirx::format::format_source(sources.file(*id), diagnostics);
        print_diagnostics(diagnostics, sources);
        if (!formatted) {
            failed = true;
            continue;
        }
        if (*formatted == sources.file(*id).text()) {
            continue;
        }
        if (check) {
            unformatted.push_back(display(path));
            continue;
        }
        if (auto written = write_file(path, *formatted); !written) {
            print_diagnostic(written.error(), sources);
            failed = true;
            continue;
        }
        std::println(stderr, "{}", i18n::format("{} を整形した", display(path)));
    }
    if (!unformatted.empty()) {
        Diagnostic d = Diagnostic::error(kirx::diag::Code::NotFormatted,
                                         i18n::tr("整形されていないファイルがある"));
        for (const std::string& path : unformatted) {
            d.note(path);
        }
        d.help(i18n::tr("`kirx fmt` で整形する"));
        const SourceManager none;
        print_diagnostic(d, none);
        failed = true;
    }
    return failed ? kFailure : 0;
}

// `kirx bindgen`。C のヘッダから extern cpp の宣言の .kirx を生成する。
int run_bindgen(kirx::bindgen::Options options, const std::string& allow_file,
                const std::string& output) {
    const SourceManager none;
    if (!allow_file.empty()) {
        std::ifstream in{allow_file};
        if (!in) {
            print_diagnostic(Diagnostic::error(kirx::diag::Code::CannotReadFile,
                                               i18n::format("{} を読めない", allow_file)),
                             none);
            return kFailure;
        }
        for (std::string line; std::getline(in, line);) {
            if (const std::size_t hash = line.find('#'); hash != std::string::npos) {
                line.erase(hash);
            }
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())) != 0) {
                line.pop_back();
            }
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())) != 0) {
                line.erase(line.begin());
            }
            if (!line.empty()) {
                options.allow.push_back(line);
            }
        }
    }
    const auto generated = kirx::bindgen::generate(options);
    if (!generated) {
        print_diagnostic(generated.error(), none);
        return kFailure;
    }
    if (output.empty() || output == "-") {
        std::fwrite(generated->data(), 1, generated->size(), stdout);
        return 0;
    }
    if (auto written = write_file(output, *generated); !written) {
        print_diagnostic(written.error(), none);
        return kFailure;
    }
    std::println(stderr, "{}", i18n::format("{} を書いた", output));
    return 0;
}

// `kirx add`。今いるディレクトリのプロジェクトの kirx.toml に依存を加える。
int run_add(const kirx::driver::AddRequest& request) {
    const std::optional<Project> project = find_project();
    if (!project) {
        return kFailure;
    }
    SourceManager sources;
    DiagnosticEngine diagnostics;
    const std::optional<std::string> line =
        kirx::driver::add_dependency(project->root, request, sources, diagnostics);
    print_diagnostics(diagnostics, sources);
    if (!line) {
        return kFailure;
    }
    std::println(stderr, "{}",
                 i18n::format("kirx.toml の [{}] に `{}` を加えた",
                              request.cpp ? "cpp.dependencies" : "dependencies", *line));
    return 0;
}

int run_new(const std::string& name) {
    const std::filesystem::path dir{name};
    // `kirx new path/to/myapp` なら、パッケージの名前は最後の部分
    const std::string package = dir.filename().string();
    if (auto created = kirx::driver::create_project(dir, package); !created) {
        const SourceManager none;
        print_diagnostic(created.error(), none);
        return kFailure;
    }
    std::println("{}",
                 i18n::format("プロジェクト {} を作った（`cd {}` して `kirx run` で実行できる）",
                              package, dir.string()));
    return 0;
}

int run_update_command(const kirx::driver::UpdateRequest& request) {
    const std::expected<int, Diagnostic> status = kirx::driver::run_update(request);
    if (!status) {
        const SourceManager none;
        print_diagnostic(status.error(), none);
        return kFailure;
    }
    return *status;
}

} // namespace

// main の引数の型は規格で決まっているので const を付けられない。
// 標準ライブラリ（std::format など）はメモリ不足などで例外を投げうるが、kirx のコードは
// 例外を受け止めない方針なので、そのときはプログラムが終了してよい。
// NOLINTNEXTLINE(misc-const-correctness,bugprone-exception-escape)
int main(int argc, char** argv) {
    kirx::platform::init_console();
    // メッセージの言語を決める（KIRX_LANG、今いるディレクトリのプロジェクトの kirx.toml の
    // lang、なければ英語）。kirx.toml の誤りもその言語で報告するよう、最初に決める
    {
        std::error_code ec;
        kirx::driver::use_project_language(
            kirx::driver::find_project_root(std::filesystem::current_path(ec)));
    }

    CLI::App app{"kirx: a programming language that compiles to C++23", "kirx"};
    app.set_version_flag("-V,--version", std::string{"kirx "} + std::string{kirx::version});
    app.require_subcommand(1);

    std::string new_name;
    CLI::App* new_cmd = app.add_subcommand("new", "Create a new project");
    new_cmd->add_option("name", new_name, "The project (and package) name")->required();

    std::string llvm_source;
    auto* llvm_cmd = app.add_subcommand("emit-llvm", "Experimental release LLVM IR");
    llvm_cmd->add_option("file", llvm_source)->required();

    std::string export_source;
    std::string export_directory;
    auto* export_cmd = app.add_subcommand("export-cpp", "Generate C++ library headers and sources");
    export_cmd->add_option("file", export_source)->required();
    export_cmd->add_option("-o,--output", export_directory, "New output directory")->required();

    bool build_llvm = false;
    BuildRequest build_request;
    CLI::App* build_cmd =
        app.add_subcommand("build", "Build the project in this directory, or a .kirx file");
    build_cmd->add_option("file", build_request.source,
                          "The .kirx file to build (default: the project in this directory)");
    std::string output;
    build_cmd->add_option("-o,--output", output,
                          "Output executable (default: the file name without .kirx)");
    build_cmd->add_flag("--llvm", build_llvm, "Use experimental LLVM backend (single file, --release)");
    build_cmd->add_flag("--release", build_request.release,
                        "Optimize, and wrap around on integer overflow instead of panicking");
    build_cmd->add_option("--emit-cpp", build_request.emit_cpp,
                          "Also write the generated C++ to this path");

    std::string run_source;
    bool run_llvm = false;
    bool run_release = false;
    std::vector<std::string> run_args;
    CLI::App* run_cmd =
        app.add_subcommand("run", "Build and run the project in this directory, or a .kirx file");
    run_cmd->add_option("file", run_source,
                        "The .kirx file to run (default: the project in this directory)");
    run_cmd->add_flag("--llvm", run_llvm, "Use experimental LLVM backend (single file, --release)");
    run_cmd->add_flag("--release", run_release,
                      "Optimize, and wrap around on integer overflow instead of panicking");
    run_cmd->add_option("args", run_args, "Arguments for the program (after --)");

    std::string test_source;
    std::string test_filter;
    bool test_release = false;
    CLI::App* test_cmd = app.add_subcommand(
        "test", "Run the tests in the project in this directory, or a .kirx file");
    test_cmd->add_option("file", test_source,
                         "The .kirx file to test (default: the project in this directory)");
    test_cmd->add_option("filter", test_filter, "Run only the tests whose name contains this");
    test_cmd->add_flag("--release", test_release,
                       "Optimize, and wrap around on integer overflow instead of panicking");

    std::vector<std::string> fmt_files;
    bool fmt_check = false;
    CLI::App* fmt_cmd =
        app.add_subcommand("fmt", "Format the .kirx files in the project in this directory");
    fmt_cmd->add_option("files", fmt_files,
                        "The .kirx files to format (default: the project's src/)");
    fmt_cmd->add_flag("--check", fmt_check, "Do not write; fail if a file is not formatted");

    kirx::driver::AddRequest add_request;
    CLI::App* add_cmd = app.add_subcommand(
        "add", "Add a dependency (a kirx package, or a C/C++ library with --cpp) to kirx.toml");
    add_cmd->add_option("name", add_request.name, "The package (or library) name")->required();
    add_cmd->add_flag("--cpp", add_request.cpp, "A C/C++ library from vcpkg");
    add_cmd->add_option("--git", add_request.git, "The git repository of the package");
    add_cmd->add_option("--rev", add_request.rev, "The commit to use (with --git)");
    add_cmd->add_option("--tag", add_request.tag, "The tag to use (with --git)");
    add_cmd->add_option("--branch", add_request.branch, "The branch to use (with --git)");
    add_cmd->add_option("--path", add_request.path, "A local directory of the package");
    add_cmd->add_option("--version", add_request.version,
                        "The minimum vcpkg version (with --cpp. default: vcpkg's version)");
    add_cmd->add_option("--features", add_request.features, "vcpkg features (with --cpp)")
        ->delimiter(',');

    kirx::bindgen::Options bindgen_options;
    std::string bindgen_allow;
    std::string bindgen_output;
    std::string cpp_header;
    std::string cpp_output;
    std::string python = "python3";
    std::vector<std::string> cpp_types;
    std::vector<std::string> clang_flags;
    auto* import_cmd = app.add_subcommand("import-cpp", "Generate KIRX bindings using libclang");
    import_cmd->add_option("header", cpp_header)->required();
    import_cmd->add_option("-o,--output", cpp_output, "New .kirx file beside header")->required();
    import_cmd->add_option("--python", python, "Python interpreter with clang.cindex");
    import_cmd->add_option("--type", cpp_types, "Template arguments, e.g. i32,f64 (repeatable)")
        ->expected(1, -1)->allow_extra_args(false);
    import_cmd->add_option("--flag", clang_flags, "Clang parsing option (repeatable)")
        ->expected(1, -1)->allow_extra_args(false);

    CLI::App* bindgen_cmd = app.add_subcommand(
        "bindgen", "Generate extern cpp declarations (.kirx) from a C header (needs libclang)");
    bindgen_cmd
        ->add_option("header", bindgen_options.header,
                     "The header to read (\"<GLFW/glfw3.h>\" or a file path)")
        ->required();
    bindgen_cmd->add_option("--prefix", bindgen_options.prefixes,
                            "Only names starting with this (case-insensitive. repeatable)");
    bindgen_cmd->add_option("--allow", bindgen_allow,
                            "A file listing functions and optional types and constants (one per line)");
    bindgen_cmd
        ->add_option("--clang-arg", bindgen_options.clang_args,
                     "An option for libclang, such as -I<dir> (repeatable)")
        ->allow_extra_args(false);
    bindgen_cmd->add_option("--import", bindgen_options.import_header,
                            "The header for `import cpp` in the output (default: the header)");
    bindgen_cmd->add_option("--vk-xml", bindgen_options.vk_xml,
                            "The Vulkan registry (vk.xml): add sType defaults, optional "
                            "arguments and List wrappers from it");
    bindgen_cmd->add_option("-o,--output", bindgen_output,
                            "The .kirx file to write (default: stdout)");

    CLI::App* lsp_cmd =
        app.add_subcommand("lsp", "Run the language server (LSP) over stdin and stdout");

    kirx::driver::UpdateRequest update_request;
    CLI::App* update_cmd = app.add_subcommand(
        "update", "Update kirx to the latest release, and the tools it needs (install.sh)");
    update_cmd->add_flag("--check", update_request.check,
                         "Only show whether an update is available and what is missing");
    update_cmd->add_flag("-y,--yes", update_request.yes, "Install packages without asking");
    update_cmd->add_flag("--force", update_request.force, "Rebuild kirx even if it is up to date");
    update_cmd->add_option("--version", update_request.version,
                           "The version to install (v0.3.0, main. default: the latest release)");

    // CLI11 は解析エラーを例外で知らせる。kirx のコードは例外を使わない方針
    // (docs/tech-stack.md §2.1) なので、CLI11 との境界であるここでだけ受け止める。
    CLI11_PARSE(app, argc, argv);

    if (new_cmd->parsed()) {
        return run_new(new_name);
    }
    if (add_cmd->parsed()) {
        return run_add(add_request);
    }
    if (import_cmd->parsed()) {
        std::vector<std::string> command{
            python, kirx::driver::cpp_import_tool().string(), "-o", cpp_output};
        for (const auto& type : cpp_types) {
            command.push_back("--type=" + type);
        }
        for (const auto& flag : clang_flags) {
            command.push_back("--flag=" + flag);
        }
        command.emplace_back("--");
        command.push_back(cpp_header);
        const auto result = kirx::driver::run_command(command);
        if (!result) {
            std::println(stderr, "Cannot run {}: {}", python, result.error());
            return kFailure;
        }
        std::print(stderr, "{}", result->output);
        return result->status;
    }
    if (bindgen_cmd->parsed()) {
        return run_bindgen(std::move(bindgen_options), bindgen_allow, bindgen_output);
    }
    if (llvm_cmd->parsed()) {
        return emit_llvm(llvm_source);
    }
    if (export_cmd->parsed()) {
        return export_cpp(export_source, export_directory);
    }
    if (build_cmd->parsed()) {
        if (build_llvm) {
            if (build_request.source.empty() || !build_request.release || !build_request.emit_cpp.empty()) {
                std::println(stderr, "--llvm requires a file and --release, and excludes --emit-cpp");
                return kFailure;
            }
            return emit_llvm(build_request.source, output.empty() ? default_output(build_request.source)
                                                                  : std::filesystem::path{output});
        }
        build_request.output = output;
        return run_build(std::move(build_request));
    }
    if (run_cmd->parsed()) {
        return run_run(run_source, run_release, run_llvm, run_args);
    }
    if (test_cmd->parsed()) {
        return run_test(test_source, test_filter, test_release);
    }
    if (fmt_cmd->parsed()) {
        return run_fmt(fmt_files, fmt_check);
    }
    if (update_cmd->parsed()) {
        return run_update_command(update_request);
    }
    if (lsp_cmd->parsed()) {
        // 標準出力は LSP のメッセージ専用。ほかのものを書かないこと
        return kirx::lsp::run(std::cin, std::cout);
    }
    return kFailure;
}
