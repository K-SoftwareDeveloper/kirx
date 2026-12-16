#include "driver/llvm_build.hpp"

#include "driver/build_timing.hpp"
#include "driver/cmake_build.hpp"
#include "driver/toolchain.hpp"
#include "i18n/i18n.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace kirx::driver {
namespace {

std::expected<void, diag::Diagnostic> run(const std::vector<std::string>& args,
                                          std::string_view phase) {
    auto result = run_command(args, compiler_env());
    if (!result || result->status != 0) {
        return std::unexpected{
            diag::Diagnostic::error(diag::Code::BuildFailed, std::format("LLVM {} failed", phase))
                .note(result ? std::move(result->output) : std::move(result.error()))};
    }
    return {};
}

bool is_cache_object(const std::filesystem::path& path) {
    std::error_code ec;
    auto info = std::filesystem::symlink_status(path, ec);
    if (ec || !std::filesystem::is_regular_file(info)) {
        return false;
    }
    return std::filesystem::file_size(path, ec) > 0 && !ec;
}

void add_key(std::string& key, std::string_view part) {
    key += std::format("{}:", part.size());
    key += part;
}

bool add_file(std::string& key, const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        return false;
    }
    std::string text{std::istreambuf_iterator<char>{in}, {}};
    if (in.bad()) {
        return false;
    }
    add_key(key, path.generic_string());
    add_key(key, text);
    return true;
}

// This object has no user/project source in it. Its validity depends on the
// compiler, release options and the installed runtime source and headers.
std::optional<std::filesystem::path> cache_path(const Toolchain& toolchain,
                                                const std::vector<std::string>& flags,
                                                const std::filesystem::path& source) {
    if (env_value("KIRX_NO_LLVM_CACHE") || toolchain.cxx.size() != 1 ||
        env_value("KIRX_CXXFLAGS")) {
        return std::nullopt; // Custom launchers/flags can add untracked input files.
    }
    auto executable = find_in_path(toolchain.cxx.front());
    if (!executable) {
        return std::nullopt;
    }
    auto dir = platform::private_cache_dir("kirx-llvm-v1");
    if (!dir) {
        return std::nullopt;
    }
    std::error_code ec;
    auto canonical = std::filesystem::canonical(*executable, ec);
    if (ec) {
        return std::nullopt;
    }
    auto mtime = std::filesystem::last_write_time(canonical, ec);
    if (ec) {
        return std::nullopt;
    }
    auto bytes = std::filesystem::file_size(canonical, ec);
    if (ec) {
        return std::nullopt;
    }
    auto version = run_command({toolchain.cxx.front(), "--version"}, compiler_env());
    auto target = run_command({toolchain.cxx.front(), "-dumpmachine"}, compiler_env());
    if (!version || version->status != 0 || !target || target->status != 0) {
        return std::nullopt;
    }
    std::string key{"kirx llvm runtime cache v1"};
    add_key(key, std::format("{}:{}:{}", canonical.generic_string(),
                             mtime.time_since_epoch().count(), bytes));
    add_key(key, version->output);
    add_key(key, target->output);
    for (const auto& arg : flags) {
        add_key(key, arg);
    }
    // Non-default include search can introduce headers outside the runtime tree.
    for (const char* name :
         {"CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "SDKROOT", "GCC_EXEC_PREFIX",
          "COMPILER_PATH", "CLANG_CONFIG_FILE_SYSTEM_DIR", "CLANG_CONFIG_FILE_USER_DIR"}) {
        if (env_value(name)) {
            return std::nullopt;
        }
    }
    if (!add_file(key, source)) {
        return std::nullopt;
    }
    std::vector<std::filesystem::path> headers;
    for (auto it = std::filesystem::recursive_directory_iterator{toolchain.runtime_include, ec};
         !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            headers.push_back(it->path());
        }
    }
    if (ec) {
        return std::nullopt;
    }
    std::ranges::sort(headers);
    for (const auto& header : headers) {
        if (!add_file(key, header)) {
            return std::nullopt;
        }
    }
    return *dir / std::format("{:016x}.o", hash_text(key));
}

std::expected<std::filesystem::path, diag::Diagnostic>
runtime_object(const Toolchain& toolchain, const codegen::LlvmProgram& program,
               const std::filesystem::path& local) {
    const auto source = toolchain.runtime_include.parent_path() / "llvm_support.cpp";
    std::vector<std::string> flags{"-O2", "-DNDEBUG", "-std=c++23",
                                   "-I" + toolchain.runtime_include.string()};
    for (const auto& macro : llvm_runtime_macros(program)) {
        flags.push_back("-D" + macro);
    }
    if (i18n::language() == i18n::Language::Japanese) {
        flags.emplace_back("-DKIRX_LANG_JA");
    }
    if (auto extra = env_value("KIRX_CXXFLAGS")) {
        for (auto& arg : split_words(*extra)) {
            flags.push_back(std::move(arg));
        }
    }
    const auto compile = [&](const std::filesystem::path& output) {
        return time_build_step("llvm-runtime", [&] {
            auto args = toolchain.cxx;
            args.insert(args.end(), flags.begin(), flags.end());
            args.insert(args.end(), {"-c", source.string(), "-o", output.string()});
            return run(args, "runtime compilation");
        });
    };

    if (auto cache = cache_path(toolchain, flags, source)) {
        if (is_cache_object(*cache)) {
            return *cache;
        }
        // Same filesystem for an atomic rename, so concurrent readers never see
        // an incomplete object. Duplicate simultaneous misses are harmless.
        if (auto tmp = platform::make_temp_dir("build-", cache->parent_path())) {
            const auto staged = *tmp / "runtime.o";
            const auto built = compile(staged);
            std::error_code ec;
            if (built && is_cache_object(staged)) {
                std::filesystem::rename(staged, *cache, ec);
            }
            std::filesystem::remove_all(*tmp, ec);
            if (is_cache_object(*cache)) {
                return *cache;
            }
        }
    }
    if (auto built = compile(local); !built) {
        return std::unexpected{built.error()};
    }
    return local;
}
} // namespace

unsigned clang_major_version() {
    const auto clang = find_llvm_clang();
    if (!clang) {
        return 19; // emit-llvm remains usable without clang.
    }
    const auto result = run_command({clang->string(), "-dumpversion"}, compiler_env());
    if (result && result->status == 0) {
        const auto& output = result->output;
        unsigned major = 0;
        const auto parsed = std::from_chars(output.data(), output.data() + output.size(), major);
        if (parsed.ec == std::errc{}) {
            return major;
        }
    }
    return 19;
}

std::expected<std::filesystem::path, diag::Diagnostic> find_llvm_clang() {
    const auto name = env_value("KIRX_LLVM_CLANG").value_or("clang");
    if (auto path = find_in_path(name)) {
        return std::filesystem::absolute(*path);
    }
    return std::unexpected{diag::Diagnostic::error(
                               diag::Code::BuildToolNotFound,
                               std::format("LLVM builds require clang (could not find '{}')", name))
                               .help("Set KIRX_LLVM_CLANG to the Clang executable if needed.")};
}

std::vector<std::string> llvm_runtime_macros(const codegen::LlvmProgram& program) {
    std::vector<std::string> out;
    if (program.files) {
        out.emplace_back("KIRX_LLVM_FILES");
    }
    if (program.json) {
        out.emplace_back("KIRX_LLVM_JSON");
    }
    if (program.process) {
        out.emplace_back("KIRX_LLVM_PROCESS");
    }
    if (program.threads) {
        out.emplace_back("KIRX_LLVM_THREADS");
    }
    return out;
}

std::expected<void, diag::Diagnostic> compile_llvm(const codegen::LlvmProgram& program,
                                                   const std::filesystem::path& ir,
                                                   const std::filesystem::path& bridge,
                                                   const std::filesystem::path& output,
                                                   const std::filesystem::path& source_dir) {
    const auto clang = find_llvm_clang();
    if (!clang) {
        return std::unexpected{clang.error()};
    }
    std::vector<std::string> args{clang->string(), "-O2", ir.string()};
    if (!program.runtime && bridge.empty()) {
        args.insert(args.end(), {"-o", output.string()});
        return run(args, "native build");
    }

    const auto toolchain = find_toolchain();
    if (!toolchain) {
        return std::unexpected{toolchain.error()};
    }
    const auto ir_object = ir.parent_path() / "program.o";
    args.insert(args.end(), {"-c", "-o", ir_object.string()});
    if (auto built = run(args, "object generation"); !built) {
        return built;
    }
    args = toolchain->cxx;
    args.insert(args.end(), {"-O2", "-DNDEBUG", ir_object.string()});
    if (program.runtime) {
        auto object = runtime_object(*toolchain, program, ir.parent_path() / "llvm_runtime.o");
        if (!object) {
            return std::unexpected{object.error()};
        }
        args.push_back(object->string());
    }
    if (!bridge.empty()) {
        args.insert(args.end(), {"-std=c++23", "-I" + toolchain->runtime_include.string(),
                                 "-I" + source_dir.string(), bridge.string()});
        if (i18n::language() == i18n::Language::Japanese) {
            args.emplace_back("-DKIRX_LANG_JA");
        }
        if (auto flags = env_value("KIRX_CXXFLAGS")) {
            for (auto& arg : split_words(*flags)) {
                args.push_back(std::move(arg));
            }
        }
    }
    args.insert(args.end(), {"-o", output.string()});
    return run(args, "link");
}

} // namespace kirx::driver
