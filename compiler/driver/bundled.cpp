#include "driver/bundled.hpp"

#include "ast/arena.hpp"
#include "driver/toolchain.hpp"
#include "parser/parser.hpp"
#include "platform/platform.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace kirx::driver {

namespace {

std::optional<std::filesystem::path> executable_dir() {
    const std::optional<std::filesystem::path> self = platform::executable_path();
    if (!self) {
        return std::nullopt;
    }
    return self->parent_path();
}

// dir の .kirx ファイル（ディレクトリの中も）。
std::vector<std::filesystem::path> ks_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator{dir, ec};
         !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->path().extension() == kirx::source::kExtension && it->is_regular_file(ec)) {
            files.push_back(it->path());
        }
    }
    std::ranges::sort(files);
    return files;
}

// dir の .kirx ファイルが import するパスの先頭の名前（重なりなし）。構文のエラーは無視する
// （本当のビルドで報告する）。
std::vector<std::string> imported_roots(const std::filesystem::path& dir) {
    std::vector<std::string> roots;
    for (const std::filesystem::path& file : ks_files(dir)) {
        source::SourceManager sources;
        diag::DiagnosticEngine ignored;
        const auto id = sources.load_file(file.string());
        if (!id) {
            continue;
        }
        ast::Arena arena;
        const ast::File parsed = parser::parse_file(sources.file(*id), arena, ignored);
        for (const ast::ImportDecl& import : parsed.imports) {
            if (import.path.empty()) {
                continue;
            }
            const std::string root{import.path.front().name};
            if (std::ranges::find(roots, root) == roots.end()) {
                roots.push_back(root);
            }
        }
    }
    return roots;
}

} // namespace

std::filesystem::path cpp_import_tool() {
    if (const auto exe = executable_dir()) {
        const auto installed = *exe / ".." / "share" / "kirx" / "tools" / "import_cpp.py";
        std::error_code ec;
        if (std::filesystem::is_regular_file(installed, ec)) {
            return installed.lexically_normal();
        }
    }
    return std::filesystem::path{KIRX_SOURCE_LIB_DIR}.parent_path() / "tools" / "import_cpp.py";
}

std::optional<std::filesystem::path> bundled_dir() {
    std::error_code ec;
    if (const std::optional<std::string> dir = env_value("KIRX_LIB_DIR")) {
        return std::filesystem::path{*dir};
    }
    if (const std::optional<std::filesystem::path> exe = executable_dir()) {
        const std::filesystem::path installed = *exe / ".." / "share" / "kirx" / "lib";
        if (std::filesystem::is_directory(installed, ec)) {
            return installed.lexically_normal();
        }
    }
    std::filesystem::path source_tree{KIRX_SOURCE_LIB_DIR};
    if (std::filesystem::is_directory(source_tree, ec)) {
        return source_tree;
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> bundled_package(std::string_view name) {
    const std::optional<std::filesystem::path> dir = bundled_dir();
    if (!dir || name.empty() || name == "std") {
        return std::nullopt;
    }
    std::error_code ec;
    std::filesystem::path package = *dir / name;
    if (!std::filesystem::is_regular_file(package / "kirx.toml", ec)) {
        return std::nullopt;
    }
    return package;
}

bool add_bundled_packages(std::vector<Package>& packages,
                          std::vector<CppDependency>& cpp_dependencies,
                          std::vector<SystemDependency>& system_dependencies,
                          source::SourceManager& sources, diag::DiagnosticEngine& diagnostics) {
    // 加えたパッケージの import もたどる
    for (std::size_t i = 0; i < packages.size(); ++i) {
        for (const std::string& root : imported_roots(packages.at(i).src_dir)) {
            if (packages.at(i).dependencies.contains(root)) {
                continue;
            }
            const std::optional<std::filesystem::path> dir = bundled_package(root);
            if (!dir) {
                continue;
            }
            // 同じ同梱のライブラリは 1 つだけ加える
            std::optional<std::size_t> index;
            for (std::size_t k = 0; k < packages.size(); ++k) {
                if (k != 0 && packages.at(k).name == root) {
                    index = k;
                }
            }
            if (!index) {
                const std::optional<Manifest> manifest =
                    load_manifest(*dir / "kirx.toml", sources, diagnostics);
                if (!manifest) {
                    return false;
                }
                for (const CppDependency& dep : manifest->cpp_dependencies) {
                    if (std::ranges::none_of(cpp_dependencies, [&](const CppDependency& d) {
                            return d.name == dep.name;
                        })) {
                        cpp_dependencies.push_back(dep);
                    }
                }
                for (const SystemDependency& dep : manifest->system_dependencies) {
                    if (std::ranges::none_of(system_dependencies, [&](const SystemDependency& d) {
                            return d.name == dep.name;
                        })) {
                        system_dependencies.push_back(dep);
                    }
                }
                index = packages.size();
                packages.push_back(
                    {.name = root, .src_dir = *dir / "src", .dependencies = {}, .bundled = true});
            }
            packages.at(i).dependencies.emplace(root, *index);
        }
    }
    return true;
}

} // namespace kirx::driver
