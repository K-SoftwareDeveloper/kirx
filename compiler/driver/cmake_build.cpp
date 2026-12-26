#include "driver/cmake_build.hpp"

#include "driver/build_timing.hpp"
#include "i18n/i18n.hpp"
#include "platform/platform.hpp"
#include "source/source_manager.hpp"

#include <kirx/version.hpp>

#include <reproc++/drain.hpp>
#include <reproc++/reproc.hpp>
#include <xxhash.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace kirx::driver {

namespace {

// CMake の引用符付きの引数にする（"..." の中の \ " $ をエスケープする）。
std::string cmake_quote(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\\' || c == '"' || c == '$') {
            out += '\\';
        }
        out += c;
    }
    out += '"';
    return out;
}

std::string join(const std::vector<std::string>& words, std::string_view separator) {
    std::string out;
    for (const std::string& word : words) {
        if (!out.empty()) {
            out += separator;
        }
        out += word;
    }
    return out;
}

diag::Diagnostic build_failed(std::string message, std::string detail) {
    return diag::Diagnostic::error(diag::Code::BuildFailed, std::move(message))
        .note(std::move(detail));
}

diag::Diagnostic cannot_write(const std::filesystem::path& path, std::string_view reason) {
    return diag::Diagnostic::error(diag::Code::CannotWriteFile,
                                   i18n::format("{} を書き込めない", path.string()))
        .note(std::string{reason});
}

// The Windows linker and the staged executable can have the same timestamp
// even when a very short incremental build changed the binary.
bool identical_files(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::ifstream a{left, std::ios::binary};
    std::ifstream b{right, std::ios::binary};
    if (!a || !b) {
        return false;
    }
    std::array<char, 16384> x, y;
    while (a && b) {
        a.read(x.data(), x.size());
        b.read(y.data(), y.size());
        if (a.gcount() != b.gcount() || !std::equal(x.begin(), x.begin() + a.gcount(), y.begin())) {
            return false;
        }
    }
    return a.eof() && b.eof() && !a.bad() && !b.bad();
}

std::optional<std::string> read_file(const std::filesystem::path& path) {
    const std::ifstream in{path, std::ios::binary};
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << in.rdbuf();
    return std::move(text).str();
}

// contents を path に書く（ディレクトリがなければ作る）。
std::expected<void, diag::Diagnostic> write_file(const std::filesystem::path& path,
                                                 std::string_view contents) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return std::unexpected{cannot_write(path.parent_path(), ec.message())};
    }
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

// contents を path に書く。中身が同じなら書かない（ファイルの更新時刻を変えると、CMake や
// Ninja がやり直すため）。
std::expected<void, diag::Diagnostic> write_if_changed(const std::filesystem::path& path,
                                                       std::string_view contents) {
    if (const std::optional<std::string> old = read_file(path); old && *old == contents) {
        return {};
    }
    return write_file(path, contents);
}

// gen/ にある、keep に含まれないファイル（消したモジュールのもの）を消す。
void remove_stale(const std::filesystem::path& gen,
                  const std::map<std::string, std::uint64_t>& keep) {
    std::error_code ec;
    std::vector<std::filesystem::path> stale;
    for (auto it = std::filesystem::recursive_directory_iterator{gen, ec};
         !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->is_regular_file(ec) &&
            !keep.contains(it->path().lexically_relative(gen).generic_string())) {
            stale.push_back(it->path());
        }
    }
    for (const std::filesystem::path& path : stale) {
        std::filesystem::remove(path, ec);
    }
}

// 前回のビルドの記録（target/kirx-state.txt）。1 行に 1 つ、`<xxHash の 16 進> <名前>`。
//
//   <hash> :inputs          入力（kirx のバージョン、kirx.toml、.kirx ファイル）のハッシュ
//   <hash> main.cpp         生成したファイル（target/gen/ からのパス）の中身のハッシュ
//   0000000000000000 :exceptions main.cpp   例外を有効にしてコンパイルする .cpp
constexpr std::string_view kInputsKey = ":inputs";
constexpr std::string_view kExceptionsKey = ":exceptions ";

// 時間のかかる処理の前に、何をしているかを標準エラー出力に書く。
void progress(std::string_view message) {
    const std::string line = std::format("{}\n", message);
    std::fputs(line.c_str(), stderr);
    std::fflush(stderr);
}

// コマンドを実行する。失敗したら E0016（message と、コマンドとその出力）。
std::expected<void, diag::Diagnostic> run_step(const std::vector<std::string>& args,
                                               std::string message) {
    // vcpkg の取得なども含め、Windows の一時ディレクトリが ASCII でなければ "." に作らせる
    auto result = run_command(args, compiler_env());
    if (!result) {
        return std::unexpected{build_failed(std::move(message), std::move(result.error()))};
    }
    if (result->status != 0) {
        return std::unexpected{
            build_failed(std::move(message), i18n::format("実行したコマンド: {}\n{}",
                                                          join(args, " "), result->output))};
    }
    return {};
}

std::expected<std::filesystem::path, diag::Diagnostic> find_tool(const std::string& name,
                                                                 std::string_view help) {
    if (std::optional<std::filesystem::path> path = find_in_path(name)) {
        return std::filesystem::absolute(*path);
    }
    return std::unexpected{
        diag::Diagnostic::error(
            diag::Code::BuildToolNotFound,
            i18n::format("{} が見つからない（プロジェクトのビルドに使う）", name))
            .help(std::string{help})};
}

// C++ コンパイラのコマンドを、ランチャー（ccache など）・コンパイラ・追加のオプションに分ける。
struct CompilerCommand {
    std::string launcher;
    std::string compiler;
    std::vector<std::string> flags;
};

CompilerCommand split_compiler(const std::vector<std::string>& cxx) {
    CompilerCommand result;
    std::size_t i = 0;
    if (cxx.size() > 1) {
        const std::string first = std::filesystem::path{cxx.front()}.filename().string();
        if (first == "ccache" || first == "sccache") {
            result.launcher = cxx.front();
            i = 1;
        }
    }
    result.compiler = cxx.at(i);
    // CMake にはフルパスで渡す（PATH の探し方の違いでコンパイラが変わらないように）
    if (const std::optional<std::filesystem::path> path = find_in_path(result.compiler)) {
        result.compiler = std::filesystem::absolute(*path).generic_string();
    }
    for (++i; i < cxx.size(); ++i) {
        result.flags.push_back(cxx.at(i));
    }
    return result;
}

// C++ コンパイラのランチャー。CXX で指定していなければ、ccache があれば使う
// （環境変数 KIRX_NO_CCACHE を設定すれば使わない）。
std::string compiler_launcher(const CompilerCommand& compiler) {
    if (!compiler.launcher.empty()) {
        return compiler.launcher;
    }
    if (env_value("KIRX_NO_CCACHE")) {
        return {};
    }
    if (const std::optional<std::filesystem::path> ccache = find_in_path("ccache")) {
        return std::filesystem::absolute(*ccache).generic_string();
    }
    return {};
}

// 使うリンカの -fuse-ld= の名前。空ならシステムのリンカ。
// - Linux: 速いリンカ。mold → lld の順に探す
// - Windows: lld（Unicode のパスを開ける。GNU ld は ANSI のコードページで開くので、ASCII でない
//   文字を含むパスのライブラリを扱えない。Clang から使うとき。docs/tech-stack.md §6.1）
// - macOS: システムのリンカ
// kirx の vcpkg の triplet（share/kirx/triplets。開発中はソースツリーの triplets）。
std::optional<std::filesystem::path> triplets_dir() {
    std::error_code ec;
    if (const std::optional<std::filesystem::path> self = platform::executable_path()) {
        const std::filesystem::path installed =
            self->parent_path() / ".." / "share" / "kirx" / "triplets";
        if (std::filesystem::is_directory(installed, ec)) {
            return installed.lexically_normal();
        }
    }
    const std::filesystem::path source_tree{KIRX_SOURCE_TRIPLETS_DIR};
    if (std::filesystem::is_directory(source_tree, ec)) {
        return source_tree;
    }
    return std::nullopt;
}

std::string_view fast_linker() {
    if constexpr (platform::kOs == platform::Os::MacOs) {
        return {};
    }
    if (platform::kOs == platform::Os::Linux && find_in_path("mold")) {
        return "mold";
    }
    if (find_in_path("ld.lld")) {
        return "lld";
    }
    return {};
}

// vcpkg でビルドしたライブラリ（{0} は名前の並び）をリンクする。リンクするターゲットは、usage
// ファイルの `find_package(...)` と `target_link_libraries(main PRIVATE ...)` から、なければ
// CMake の設定ファイル（*Config.cmake / *-config.cmake）とそのターゲットから決める。
constexpr std::string_view kVcpkgLink = R"cmake(
# C/C++ libraries built with vcpkg ([cpp.dependencies] in kirx.toml)
set(kirx_vcpkg_prefix "${{VCPKG_INSTALLED_DIR}}/${{VCPKG_TARGET_TRIPLET}}")
target_include_directories(kirx_program SYSTEM PRIVATE "${{kirx_vcpkg_prefix}}/include")
foreach(kirx_port IN ITEMS{0})
    set(kirx_share "${{kirx_vcpkg_prefix}}/share/${{kirx_port}}")
    set(kirx_libs "")
    if(EXISTS "${{kirx_share}}/usage")
        file(READ "${{kirx_share}}/usage" kirx_text)
        string(REGEX MATCH "target_link_libraries\\(main PRIVATE ([^)]*)\\)" kirx_link
               "${{kirx_text}}")
        set(kirx_libs "${{CMAKE_MATCH_1}}")
        string(REGEX MATCH "find_package\\([^)]*\\)" kirx_find "${{kirx_text}}")
        if(kirx_libs AND kirx_find)
            cmake_language(EVAL CODE "${{kirx_find}}")
        endif()
    endif()
    if(NOT kirx_libs)
        file(GLOB kirx_configs "${{kirx_share}}/*Config.cmake" "${{kirx_share}}/*-config.cmake")
        foreach(kirx_config IN LISTS kirx_configs)
            get_filename_component(kirx_name "${{kirx_config}}" NAME)
            string(REGEX REPLACE "(-config|Config)\\.cmake$" "" kirx_package "${{kirx_name}}")
            find_package(${{kirx_package}} CONFIG REQUIRED)
        endforeach()
        file(GLOB kirx_files "${{kirx_share}}/*.cmake")
        foreach(kirx_file IN LISTS kirx_files)
            file(STRINGS "${{kirx_file}}" kirx_lines REGEX "add_library\\([^ ]+ [A-Z]+ IMPORTED")
            foreach(kirx_line IN LISTS kirx_lines)
                string(REGEX REPLACE ".*add_library\\(([^ ]+) .*" "\\1" kirx_target
                       "${{kirx_line}}")
                if(TARGET "${{kirx_target}}")
                    list(APPEND kirx_libs "${{kirx_target}}")
                endif()
            endforeach()
        endforeach()
    endif()
    if(kirx_libs)
        cmake_language(EVAL CODE "target_link_libraries(kirx_program PRIVATE ${{kirx_libs}})")
    endif()
endforeach()
)cmake";

} // namespace

std::string generate_cmake_lists(const CMakeProject& project) {
    std::string sources;
    for (const std::string& source : project.sources) {
        sources += std::format("\n    {}", cmake_quote("gen/" + source));
    }
    for (const std::filesystem::path& source : project.cpp_sources) {
        sources += std::format("\n    {}", cmake_quote(source.generic_string()));
    }
    std::string include_dirs;
    for (const std::filesystem::path& dir : project.include_dirs) {
        include_dirs += std::format("\n    {}", cmake_quote(dir.generic_string()));
    }
    // C++ の関数を呼ぶラッパー、C++ のヘッダをインクルードするモジュール、プロジェクトの C++ の
    // ソースは、例外を有効にしてコンパイルする（docs/spec.md §9.2）
    std::string exceptions;
    for (const std::string& source : project.exception_sources) {
        exceptions += std::format("\n    {}", cmake_quote("gen/" + source));
    }
    for (const std::filesystem::path& source : project.cpp_sources) {
        exceptions += std::format("\n    {}", cmake_quote(source.generic_string()));
    }
    std::string extra;
    if (!project.llvm_source.empty()) {
        sources += "\n    \"${KIRX_LLVM_OBJECT}\"";
    }
    if (!exceptions.empty()) {
        extra += std::format("set_source_files_properties({}\n    PROPERTIES COMPILE_OPTIONS "
                             "-fexceptions\n)\n",
                             exceptions);
    }
    if (project.llvm_source.empty() &&
        project.sources.size() >= project.exception_sources.size() + 2) {
        extra += "\nif(KIRX_PRECOMPILE_RUNTIME AND NOT MINGW AND "
                 "CMAKE_CXX_COMPILER_ID MATCHES \"^(GNU|Clang|AppleClang)$\")\n"
                 "    target_precompile_headers(kirx_program PRIVATE <kirx/runtime.hpp>)\n";
        if (!exceptions.empty()) {
            extra += std::format("    set_source_files_properties({}\n"
                                 "        PROPERTIES SKIP_PRECOMPILE_HEADERS ON\n    )\n",
                                 exceptions);
        }
        extra += "endif()\n";
    }
    if (!project.system_packages.empty()) {
        std::string modules;
        for (const std::string& module : project.system_packages) {
            modules += " " + cmake_quote(module);
        }
        extra += std::format(
            "\n# OS libraries ([system.dependencies] in kirx.toml, found with pkg-config)\n"
            "find_package(PkgConfig REQUIRED)\n"
            "pkg_check_modules(kirx_system REQUIRED IMPORTED_TARGET{})\n"
            "target_link_libraries(kirx_program PRIVATE PkgConfig::kirx_system)\n"
            "# Windows (MinGW) links statically (-static): also link what the static libraries "
            "need\n"
            "if(MINGW)\n"
            "    target_link_libraries(kirx_program PRIVATE ${{kirx_system_STATIC_LDFLAGS}})\n"
            "endif()\n",
            modules);
    }
    if (!project.vcpkg_ports.empty()) {
        std::string ports;
        for (const std::string& port : project.vcpkg_ports) {
            ports += " " + cmake_quote(port);
        }
        extra += std::format(kVcpkgLink, ports);
    }
    const std::string llvm = project.llvm_source.empty()
                                 ? ""
                                 : std::format(
                                       R"(
set(KIRX_LLVM_OBJECT "${{CMAKE_CURRENT_BINARY_DIR}}/kirx_program_ir${{CMAKE_CXX_OUTPUT_EXTENSION}}")
add_custom_command(OUTPUT "${{KIRX_LLVM_OBJECT}}"
    COMMAND "${{KIRX_LLVM_CLANG}}" -O2 -c {0} -o "${{KIRX_LLVM_OBJECT}}"
    DEPENDS {0} "${{KIRX_LLVM_CLANG}}"
    WORKING_DIRECTORY "${{CMAKE_CURRENT_SOURCE_DIR}}"
    VERBATIM
)
set_source_files_properties("${{KIRX_LLVM_OBJECT}}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
)",
                                       cmake_quote("gen/" + project.llvm_source));
    return std::format(
        R"(# Generated by kirx. Do not edit.
cmake_minimum_required(VERSION 3.25)
project(kirx_{0} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
{6}
add_executable(kirx_program{1}
)
target_include_directories(kirx_program PRIVATE
    "${{CMAKE_CURRENT_SOURCE_DIR}}/gen"
    {2}{4}
)
target_compile_options(kirx_program PRIVATE -fno-exceptions ${{KIRX_CXXFLAGS}})
target_link_options(kirx_program PRIVATE ${{KIRX_LINK_OPTIONS}})
set_target_properties(kirx_program PROPERTIES
    LINKER_LANGUAGE CXX
    OUTPUT_NAME {3}
    RUNTIME_OUTPUT_DIRECTORY "${{KIRX_OUTPUT_DIR}}"
)
{5})",
        project.name, sources, cmake_quote(project.runtime_include.generic_string()),
        cmake_quote(project.name), include_dirs, extra, llvm);
}

std::filesystem::path project_output(const ProjectBuild& build) {
    return build.target() / (build.release ? "release" : "debug") /
           (build.name + std::string{platform::kExecutableSuffix});
}

std::uint64_t hash_text(std::string_view text) {
    return XXH3_64bits(text.data(), text.size());
}

std::optional<std::uint64_t> hash_inputs(const ProjectBuild& build) {
    // 入力を順に 1 つの文字列に並べてからハッシュする（パスと長さも入れて、境界を区別する）
    std::string all{kirx::version};
    // kirx 自身（作り直したら C++ に変換し直す。開発中に版を変えずに作り直したときのため）
    {
        if (const std::optional<std::filesystem::path> self = platform::executable_path()) {
            std::error_code ec;
            const auto size = std::filesystem::file_size(*self, ec);
            const auto time = std::filesystem::last_write_time(*self, ec);
            all += std::format("\n{}:{}:{}\n", self->string(), ec ? 0 : size,
                               ec ? 0 : time.time_since_epoch().count());
        }
    }
    const auto add = [&](const std::filesystem::path& path) -> bool {
        const std::optional<std::string> text = read_file(path);
        if (!text) {
            return false;
        }
        all += std::format("\n{}\n{}\n", path.string(), text->size());
        all += *text;
        return true;
    };
    if (build.llvm_clang) {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(*build.llvm_clang, ec);
        if (ec) {
            return std::nullopt;
        }
        all += std::format("\nclang:{}:{}\n", build.llvm_clang->generic_string(),
                           time.time_since_epoch().count());
    }
    if (!add(build.root / "kirx.toml")) {
        return std::nullopt;
    }
    for (const std::filesystem::path& dir : build.source_dirs) {
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator{dir, ec};
             !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
            if (it->path().extension() == kirx::source::kExtension && it->is_regular_file(ec)) {
                files.push_back(it->path());
            }
        }
        if (ec) {
            return std::nullopt;
        }
        std::ranges::sort(files);
        for (const std::filesystem::path& file : files) {
            if (!add(file)) {
                return std::nullopt;
            }
        }
    }
    return hash_text(all);
}

BuildState parse_state(std::string_view text) {
    BuildState state;
    std::istringstream in{std::string{text}};
    std::string line;
    while (std::getline(in, line)) {
        const std::size_t space = line.find(' ');
        if (space == std::string::npos) {
            continue;
        }
        std::uint64_t value = 0;
        const char* const begin = line.c_str();
        const char* const end = begin + space;
        if (const auto [ptr, ec] = std::from_chars(begin, end, value, 16);
            ec != std::errc{} || ptr != end) {
            continue;
        }
        std::string name = line.substr(space + 1);
        if (name == kInputsKey) {
            state.inputs = value;
        } else if (name.starts_with(kExceptionsKey)) {
            state.exceptions.insert(name.substr(kExceptionsKey.size()));
        } else {
            state.files.emplace(std::move(name), value);
        }
    }
    return state;
}

std::string format_state(const BuildState& state) {
    std::string text;
    if (state.inputs) {
        text += std::format("{:016x} {}\n", *state.inputs, kInputsKey);
    }
    for (const auto& [name, value] : state.files) {
        text += std::format("{:016x} {}\n", value, name);
    }
    for (const std::string& name : state.exceptions) {
        text += std::format("{:016x} {}{}\n", 0, kExceptionsKey, name);
    }
    return text;
}

std::expected<bool, diag::Diagnostic> build_project(const ProjectBuild& build,
                                                    const Toolchain& toolchain,
                                                    const GenerateFiles& generate) {
    const auto cmake = find_tool("cmake", i18n::tr("CMake 3.25 以上をインストールする"));
    if (!cmake) {
        return std::unexpected{cmake.error()};
    }
    const auto ninja = find_tool("ninja", i18n::tr("Ninja をインストールする"));
    if (!ninja) {
        return std::unexpected{ninja.error()};
    }

    const std::filesystem::path target = build.target();
    const std::filesystem::path gen = target / "gen";
    const std::filesystem::path state_path = target / "kirx-state.txt";
    BuildState state = parse_state(read_file(state_path).value_or(""));

    // .kirx が前回 C++ にしたときから変わっていなければ、C++ への変換を省く
    const auto inputs = time_build_step("input-scan", [&] { return hash_inputs(build); });
    std::error_code ec;
    const bool up_to_date = inputs && state.inputs == inputs && !state.files.empty() &&
                            std::ranges::all_of(state.files, [&](const auto& entry) {
                                return std::filesystem::is_regular_file(gen / entry.first, ec);
                            });
    if (!up_to_date) {
        const auto files = time_build_step("frontend", generate);
        if (!files) {
            return false;
        }
        BuildState next;
        next.inputs = inputs;
        for (const codegen::CppFile& file : *files) {
            const std::uint64_t hash = hash_text(file.content);
            next.files.emplace(file.path, hash);
            if (file.exceptions) {
                next.exceptions.insert(file.path);
            }
            // 中身が変わったファイルだけ書く（更新時刻が変わると Ninja がコンパイルし直すため）
            const auto old = state.files.find(file.path);
            if (old != state.files.end() && old->second == hash &&
                std::filesystem::is_regular_file(gen / file.path, ec)) {
                continue;
            }
            if (auto written = write_file(gen / file.path, file.content); !written) {
                return std::unexpected{written.error()};
            }
        }
        remove_stale(gen, next.files);
        state = std::move(next);
        if (auto written = write_file(state_path, format_state(state)); !written) {
            return std::unexpected{written.error()};
        }
    }

    CMakeProject project{.name = build.name, .sources = {}, .runtime_include = {}};
    project.runtime_include = toolchain.runtime_include;
    for (const auto& [name, hash] : state.files) {
        if (name.ends_with(".ll")) {
            project.llvm_source = name;
        } else if (name.ends_with(".cpp")) {
            project.sources.push_back(name);
            if (state.exceptions.contains(name)) {
                project.exception_sources.push_back(name);
            }
        }
    }
    for (const SystemDependency& dep : build.system_dependencies) {
        project.system_packages.push_back(dep.version.empty() || dep.version == "*"
                                              ? dep.name
                                              : std::format("{}>={}", dep.name, dep.version));
    }
    if (build.vcpkg) {
        project.vcpkg_ports = build.vcpkg->ports;
        if (auto written = write_if_changed(target / "vcpkg.json", build.vcpkg->manifest_json);
            !written) {
            return std::unexpected{written.error()};
        }
    }
    // プロジェクト（と同梱のライブラリ）の C++ のソース（src/ の .cpp）と、そのヘッダを探す src/
    const std::vector<std::filesystem::path> cpp_dirs =
        build.cpp_dirs.empty() ? std::vector<std::filesystem::path>{build.root / "src"}
                               : build.cpp_dirs;
    for (const std::filesystem::path& src : cpp_dirs) {
        if (!std::filesystem::is_directory(src, ec)) {
            continue;
        }
        project.include_dirs.push_back(src);
        std::vector<std::filesystem::path> sources;
        for (auto it = std::filesystem::recursive_directory_iterator{src, ec};
             !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
            if (it->path().extension() == ".cpp" && it->is_regular_file(ec)) {
                sources.push_back(it->path());
            }
        }
        std::ranges::sort(sources);
        project.cpp_sources.insert(project.cpp_sources.end(), sources.begin(), sources.end());
    }
    if (auto written = write_if_changed(target / "CMakeLists.txt", generate_cmake_lists(project));
        !written) {
        return std::unexpected{written.error()};
    }

    // 構成（configure）の引数。前回と同じなら構成し直さない（CMakeLists.txt が変われば、
    // ビルドのときに CMake が自分で構成し直す）
    const std::filesystem::path out_dir = project_output(build).parent_path();
    const std::filesystem::path cmake_dir = out_dir / "cmake";
    // Windows では、実行ファイルを CMake のビルドディレクトリの中に作ってから out_dir にコピー
    // する。MinGW の GCC のドライバ・GNU ld は引数とファイル名を ANSI のコードページで扱うので、
    // ASCII でない文字を含むパスに書けない。ビルドディレクトリの中なら、Ninja が相対パス（ASCII）
    // で渡す（docs/tech-stack.md §6.1）
    const std::filesystem::path link_dir =
        platform::kOs == platform::Os::Windows ? cmake_dir / "out" : out_dir;
    const CompilerCommand compiler = split_compiler(toolchain.cxx);
    std::vector<std::string> flags = compiler.flags;
    // ランタイムのメッセージ（panic など）の言語（runtime/include/kirx/lang.hpp）
    if (i18n::language() == i18n::Language::Japanese) {
        flags.emplace_back("-DKIRX_LANG_JA");
    }
    if (const std::optional<std::string> extra = env_value("KIRX_CXXFLAGS")) {
        for (std::string& flag : split_words(*extra)) {
            flags.push_back(std::move(flag));
        }
    }
    std::vector<std::string> link_options;
    const auto invalid_option = [](std::string message) {
        return std::unexpected{diag::Diagnostic::error(diag::Code::CxxCompileFailed,
                                                       std::move(message))};
    };
    const std::string lto_mode = env_value("KIRX_LTO").value_or("0");
    const std::string pgo = env_value("KIRX_PGO").value_or("off");
    const std::string release_debug = env_value("KIRX_RELEASE_DEBUG").value_or("0");
    if ((lto_mode != "0" && lto_mode != "1") ||
        (release_debug != "0" && release_debug != "1") ||
        (pgo != "off" && pgo != "generate" && pgo != "use")) {
        return invalid_option("Expected KIRX_LTO=0|1, KIRX_RELEASE_DEBUG=0|1 and "
                              "KIRX_PGO=off|generate|use");
    }
    const bool lto = lto_mode == "1";
    const bool optimizing = lto || pgo != "off";
    if ((optimizing || release_debug == "1") && (!build.release || build.llvm_clang)) {
        return invalid_option("KIRX_LTO, KIRX_PGO and KIRX_RELEASE_DEBUG require "
                              "a Release project build using the C++ backend");
    }
    if (release_debug == "1") {
        flags.emplace_back("-g");
        flags.emplace_back("-fno-omit-frame-pointer");
    }
    const std::string compiler_name =
        std::filesystem::path{compiler.compiler}.filename().string();
    const bool clang = compiler_name.find("clang++") != std::string::npos;
    const bool gcc = compiler_name.find("g++") != std::string::npos && !clang;
    if (optimizing && !clang && !gcc) {
        return invalid_option("Select clang++ or g++ explicitly with CXX for LTO/PGO");
    }
    const auto add_both = [&](const std::string& option) {
        flags.push_back(option);
        link_options.push_back(option);
    };
    if (lto) {
        add_both(clang ? "-flto=thin" : "-flto=auto");
    }
    if (pgo != "off") {
        const auto profile_dir = std::filesystem::absolute(target / "kirx-pgo", ec);
        if (ec) {
            return invalid_option("Cannot resolve the PGO directory: " + ec.message());
        }
        const std::string directory = profile_dir.generic_string();
        if (directory.find(';') != std::string::npos) {
            return invalid_option("PGO paths cannot contain a semicolon");
        }
        if (pgo == "generate") {
            std::filesystem::create_directories(profile_dir, ec);
            if (ec) {
                return invalid_option("Cannot create the PGO directory: " + ec.message());
            }
            if (clang) {
                add_both("-fprofile-instr-generate=" + directory + "/%m-%p.profraw");
            } else {
                add_both("-fprofile-generate=" + directory);
                flags.emplace_back("-fprofile-update=atomic");
            }
        } else if (clang) {
            const auto data = profile_dir / "default.profdata";
            if (!std::filesystem::is_regular_file(data, ec)) {
                return invalid_option("Missing PGO data. Merge .profraw files with "
                                      "llvm-profdata into " + data.generic_string());
            }
            add_both("-fprofile-instr-use=" + data.generic_string());
        } else {
            bool found = false;
            for (auto it = std::filesystem::recursive_directory_iterator{profile_dir, ec};
                 !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
                if (it->path().extension() == ".gcda" && it->is_regular_file(ec)) {
                    found = true;
                    break;
                }
            }
            if (!found || ec) {
                return invalid_option("Missing GCC .gcda files. Build with KIRX_PGO=generate "
                                      "and run a training workload first");
            }
            add_both("-fprofile-use=" + directory);
            flags.emplace_back("-Werror=missing-profile");
        }
    }
    std::vector<std::string> configure{
        cmake->string(),
        "-S",
        target.string(),
        "-B",
        cmake_dir.string(),
        "-G",
        "Ninja",
        "-DCMAKE_MAKE_PROGRAM=" + ninja->generic_string(),
        std::string{"-DCMAKE_BUILD_TYPE="} + (build.release ? "Release" : "Debug"),
        "-DCMAKE_CXX_COMPILER=" + compiler.compiler,
        // CMake に渡すパスは / で区切る（Windows の \ はエスケープと読まれるため）
        "-DKIRX_OUTPUT_DIR=" + link_dir.generic_string(),
        "-DKIRX_CXXFLAGS=" + join(flags, ";"),
    };
    if (build.llvm_clang) {
        configure.push_back("-DKIRX_LLVM_CLANG=" + build.llvm_clang->generic_string());
    }
    if (env_value("KIRX_PCH") == "1") {
        configure.emplace_back("-DKIRX_PRECOMPILE_RUNTIME=ON");
    }
    if (const std::string launcher = compiler_launcher(compiler); !launcher.empty()) {
        configure.push_back("-DCMAKE_CXX_COMPILER_LAUNCHER=" + launcher);
    }
    const std::string_view linker = fast_linker();
    if (lto && clang) {
#if !defined(__APPLE__)
        if (!find_in_path("ld.lld")) {
            return invalid_option("Clang LTO requires ld.lld on this platform");
        }
        link_options.emplace_back("-fuse-ld=lld");
#endif
    } else if (!(lto && gcc) && !linker.empty()) {
        link_options.push_back(std::format("-fuse-ld={}", linker));
    }
    if constexpr (platform::kOs == platform::Os::Windows) {
        // MinGW の libstdc++ などの DLL がなくても（MSYS2 の外でも）動くようにする
        link_options.emplace_back("-static");
        // アセンブリを一時ファイル（%TEMP%）に書かせない。MSYS2 の as はファイル名を ANSI の
        // コードページで開くので、%TEMP% に ASCII でない文字があると読めないため。オブジェクトは
        // Ninja がビルドディレクトリからの相対パスで渡す
        configure.emplace_back("-DCMAKE_CXX_FLAGS=-pipe");
    }
    if (!link_options.empty()) {
        configure.push_back("-DKIRX_LINK_OPTIONS=" + join(link_options, ";"));
    }
    // kirx の vcpkg の triplet の置き場所（Windows だけで使う）
    const std::optional<std::filesystem::path> triplets =
        platform::kOs == platform::Os::Windows ? triplets_dir() : std::nullopt;
    if (build.vcpkg) {
        // vcpkg のツールチェーンが、構成のときに target/vcpkg.json のライブラリをビルドする。
        // ビルドしたものは debug / release で共有する。vcpkg.json が変われば構成し直す
        configure.push_back("-DCMAKE_TOOLCHAIN_FILE=" +
                            build.vcpkg->toolchain_file().generic_string());
        configure.push_back("-DVCPKG_INSTALLED_DIR=" +
                            (target / "vcpkg_installed").generic_string());
        configure.push_back(
            std::format("-DKIRX_VCPKG_MANIFEST={:016x}", hash_text(build.vcpkg->manifest_json)));
        if constexpr (platform::kOs == platform::Os::Windows) {
            // MSYS2 の MinGW-w64 の GCC / Clang でビルドするので、vcpkg も MinGW の triplet
            // にする（vcpkg の既定は MSVC 用）。Clang なら、ライブラリも Clang でビルドする
            // kirx の triplet（triplets/x64-mingw-clang-static.cmake）。GCC なら vcpkg の
            // x64-mingw-static。VCPKG_DEFAULT_TRIPLET で変えられる
            std::string default_triplet = "x64-mingw-static";
            if (compiler.compiler.find("clang") != std::string::npos) {
                if (triplets) {
                    default_triplet = "x64-mingw-clang-static";
                    configure.push_back("-DVCPKG_OVERLAY_TRIPLETS=" + triplets->generic_string());
                }
            }
            const std::string triplet =
                env_value("VCPKG_DEFAULT_TRIPLET").value_or(default_triplet);
            configure.push_back("-DVCPKG_TARGET_TRIPLET=" + triplet);
            configure.push_back("-DVCPKG_HOST_TRIPLET=" +
                                env_value("VCPKG_DEFAULT_HOST_TRIPLET").value_or(triplet));
        }
    }
    const std::filesystem::path stamp = cmake_dir / "kirx-configure.txt";
    const std::string key = join(configure, "\n");
    if (read_file(stamp) != key || !std::filesystem::exists(cmake_dir / "build.ninja", ec) ||
        !std::filesystem::exists(cmake_dir / "CMakeCache.txt", ec)) {
        if (build.vcpkg) {
            progress(
                i18n::tr("C/C++ ライブラリを vcpkg で用意している（初めてのときは時間がかかる）"));
        }
        std::filesystem::remove_all(cmake_dir, ec);
        if (auto configured = time_build_step(
                "cmake-configure",
                [&] { return run_step(configure, i18n::tr("CMake の構成に失敗した")); });
            !configured) {
            if (build.vcpkg || !build.system_dependencies.empty()) {
                // ライブラリを用意できなかったことがほとんど（名前の誤り、OS のライブラリがない）
                diag::Diagnostic d = diag::Diagnostic::error(
                    diag::Code::CppDependencyFailed,
                    i18n::tr("C/C++ ライブラリを用意できない（vcpkg・pkg-config か "
                             "CMake の構成が失敗した）"));
                for (diag::SubMessage& child : configured.error().children) {
                    d.children.push_back(std::move(child));
                }
                return std::unexpected{std::move(d).help(i18n::tr(
                    "kirx.toml の [cpp.dependencies] / [system.dependencies] のライブラリの名前と"
                    "版を確かめる。OS のライブラリは OS のパッケージで入れる（例: glfw3 は Arch "
                    "なら "
                    "glfw、Ubuntu なら libglfw3-dev）"))};
            }
            return std::unexpected{configured.error()};
        }
        if (auto written = write_file(stamp, key); !written) {
            return std::unexpected{written.error()};
        }
    }
    // Ninja 自身が必要な再構成を実行する。CMake のビルド時の環境設定がある場合と、
    // Windows で作業ディレクトリを切り替える場合は従来どおり CMake に任せる。
    // NOLINTBEGIN(concurrency-mt-unsafe)
    const bool use_cmake = platform::kOs == platform::Os::Windows ||
                           std::getenv("CMAKE_BUILD_PARALLEL_LEVEL") != nullptr ||
                           std::getenv("VERBOSE") != nullptr;
    // NOLINTEND(concurrency-mt-unsafe)
    const std::vector<std::string> build_args =
        use_cmake ? std::vector{cmake->string(), std::string{"--build"}, cmake_dir.string()}
                  : std::vector{ninja->string(), std::string{"-C"}, cmake_dir.string()};
    if (auto built = time_build_step(
            "native-build",
            [&] {
                return run_step(build_args, build.llvm_clang
                                                ? "LLVM project build failed"
                                                : i18n::tr("生成した C++ のビルドに失敗した"));
            });
        !built) {
        return std::unexpected{built.error()};
    }
    if (link_dir != out_dir) {
        const std::filesystem::path linked = link_dir / project_output(build).filename();
        if (identical_files(linked, project_output(build))) {
            return true;
        }
        std::filesystem::copy_file(linked, project_output(build),
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return std::unexpected{cannot_write(project_output(build), ec.message())};
        }
    }
    return true;
}

} // namespace kirx::driver
