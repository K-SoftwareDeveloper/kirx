#include "driver/compile.hpp"

#include "ast/arena.hpp"
#include "ast/ast.hpp"
#include "codegen/cpp.hpp"
#include "driver/bundled.hpp"
#include "driver/noalloc.hpp"
#include "i18n/i18n.hpp"
#include "kir/kir.hpp"
#include "kir/lower.hpp"
#include "parser/parser.hpp"
#include "sema/stdlib.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace kirx::driver {

void check_entry_point(const sema::Analysis& analysis, const source::SourceFile& file,
                       diag::DiagnosticEngine& diagnostics) {
    const sema::Function* main = analysis.find_function("main");
    if (main == nullptr) {
        diagnostics.report(
            diag::Diagnostic::error(diag::Code::MissingMain,
                                    i18n::format("{} に main 関数がない", file.path()))
                .help(i18n::tr("プログラムは `void main() { ... }` から実行が始まる")));
        return;
    }
    const ast::FunctionDecl& decl = main->decl();
    const sema::Type ret = main->return_type();
    if (!ret.is_void() && ret.kind() != sema::TypeKind::I32) {
        const ast::TypeExpr* type = decl.return_type();
        diagnostics.report(diag::Diagnostic::error(
                               diag::Code::InvalidMain,
                               i18n::tr("main 関数の戻り値の型は void か int でなければならない"))
                               .primary(type != nullptr ? type->span() : decl.name().span,
                                        i18n::format("戻り値の型が {} になっている", ret.name()))
                               .note(i18n::tr("int の戻り値はプログラムの終了コードになる")));
    }
    if (!decl.params().empty()) {
        diagnostics.report(
            diag::Diagnostic::error(diag::Code::InvalidMain,
                                    i18n::tr("main 関数は引数を受け取れない"))
                .primary(decl.params().front().span, i18n::tr("ここで引数を宣言している")));
    }
}

std::optional<CppProgram> compile_to_cpp(const std::string& path, source::SourceManager& sources,
                                         diag::DiagnosticEngine& diagnostics,
                                         const ProgramOptions& options) {
    const std::filesystem::path file{path};
    return compile_program(file, file.parent_path(), sources, diagnostics, options);
}

namespace {

std::string join(const std::vector<std::string>& parts, std::string_view separator) {
    std::string out;
    for (const std::string& part : parts) {
        if (!out.empty()) {
            out += separator;
        }
        out += part;
    }
    return out;
}

std::filesystem::path overlay_key(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        absolute = path;
    }
    return absolute.lexically_normal();
}

#include "driver/modern.inc"

constexpr std::uint64_t kLargeCopy = 1024;

struct CopySize {
    std::map<const sema::Struct*, std::uint64_t> sizes;

    std::uint64_t bytes(sema::Type type) {
        if (type.is_array()) {
            return std::min(kLargeCopy, type.array_size() * bytes(type.element()));
        }
        if (type.is_struct()) {
            const auto* st = type.as_struct();
            auto [it, inserted] = sizes.try_emplace(st, 0);
            if (inserted) {
                for (const auto* field : st->fields()) {
                    it->second = std::min(kLargeCopy, it->second + bytes(field->type()));
                    if (it->second == kLargeCopy) {
                        break;
                    }
                }
            }
            return it->second;
        }
        if (type.is_bool()) {
            return 1;
        }
        if (type.is_char() || type.is_float()) {
            return type.kind() == sema::TypeKind::F64 ? 8 : 4;
        }
        return type.bit_width() / 8;
    }
};

void diagnose_copies(const kir::Module& module, const source::SourceManager& sources,
                     diag::DiagnosticEngine& diagnostics) {
    const auto* setting = std::getenv("KIRX_TRACE_OWNERSHIP");
    const bool trace = setting && std::string_view{setting} == "1";
    CopySize size;
    for (const auto& [ref, borrowed] : module.ownership_uses) {
        const auto type = ref->type();
        const bool shared = type.is_list() || type.is_map() || type.is_set();
        const bool warn = !borrowed && !ref->is_move() && !shared && size.bytes(type) >= kLargeCopy;
        if (!trace && !warn) {
            continue;
        }
        const auto span = ref->span();
        const auto& file = sources.file(span.file);
        const auto name = ref->local().name();
        if (name.empty() || file.text().substr(span.begin, span.size()) != name) {
            continue;
        }
        const auto pos = file.line_column(span.begin);
        if (trace) {
            std::println(stderr, "{}:{}:{} kirx-ownership {} {} {}", file.path(), pos.line,
                         pos.column,
                         borrowed         ? "borrow"
                         : ref->is_move() ? "move"
                         : shared         ? "share"
                                          : "copy",
                         name, type.name());
        }
        if (warn) {
            if (pos.line > 1) {
                const auto prev = file.line_text(pos.line - 1);
                const auto start = prev.find_first_not_of(" \t");
                if (start != std::string_view::npos &&
                    prev.substr(start) == "// kirx:allow(W0004)") {
                    continue;
                }
            }
            diagnostics.report(
                diag::Diagnostic::warning(
                    diag::Code::LargeCopy,
                    i18n::format("`{}` を暗黙にコピーしている（{} バイト以上）", name, kLargeCopy))
                    .primary(span)
                    .help(
                        i18n::tr("読み取りだけなら const ref を使う。意図したコピーなら直前の行に "
                                 "// kirx:allow(W0004) と書く")));
        }
    }
}

template <typename Generate>
auto compile_with(std::span<const Package> packages, const std::filesystem::path& root_file,
                  source::SourceManager& sources, diag::DiagnosticEngine& diagnostics,
                  const ProgramOptions& options, Generate generate)
    -> std::optional<decltype(generate(kir::Module{}, codegen::CppOptions{}))> {
    const auto program = analyze_program(packages, root_file, sources, diagnostics, options);
    if (!program->analysis || diagnostics.has_errors()) {
        return std::nullopt;
    }
    const sema::Analysis& analysis = *program->analysis;
    codegen::CppOptions cpp_options;
    if (options.library) {
        cpp_options.entry_point = false;
    } else if (options.test) {
        cpp_options.entry_point = false;
        cpp_options.test_entry_point = true;
        for (std::uint32_t i = 0; i < program->module_package.size(); ++i) {
            if (program->module_package.at(i) == 0) {
                cpp_options.test_modules.push_back(i);
            }
        }
    } else {
        const source::SourceFile& file = sources.file(program->modules.front().file->file);
        check_entry_point(analysis, file, diagnostics);
        if (diagnostics.has_errors()) {
            return std::nullopt;
        }
    }
    const kir::Module module =
        program->checked_module ? std::move(*program->checked_module) : kir::lower(analysis);
    diagnose_copies(module, sources, diagnostics);
    return generate(module, cpp_options);
}

} // namespace

std::unique_ptr<ProgramAnalysis> analyze_program(std::span<const Package> packages,
                                                 const std::filesystem::path& root_file,
                                                 source::SourceManager& sources,
                                                 diag::DiagnosticEngine& diagnostics,
                                                 const ProgramOptions& options) {
    auto program = std::make_unique<ProgramAnalysis>();
    ast::Arena& arena = program->arena;
    std::deque<ast::File>& files = program->files;
    std::vector<sema::ModuleInput>& modules = program->modules;
    std::vector<std::size_t>& module_package = program->module_package;
    std::map<std::string, std::uint32_t> by_path;
    std::map<std::filesystem::path, source::Span> part_owners;
    std::set<std::filesystem::path> module_files;

    const auto read_source = [&](const std::filesystem::path& path) -> const source::SourceFile* {
        const auto overlay = options.overlays.find(overlay_key(path));
        const auto id = overlay != options.overlays.end()
                            ? sources.add_file(path.string(), overlay->second)
                            : sources.load_file(path.string());
        if (!id) {
            diagnostics.report(diag::load_error_diagnostic(id.error()));
            return nullptr;
        }
        return &sources.file(*id);
    };

    const auto load = [&](const std::filesystem::path& path,
                          const std::filesystem::path& src_dir) -> const ast::File* {
        std::error_code error;
        const auto canonical = std::filesystem::weakly_canonical(overlay_key(path), error);
        if (!error) {
            const auto existing = part_owners.find(canonical);
            if (existing != part_owners.end()) {
                modern_diagnostic(diagnostics, existing->second,
                                  "構成ファイルを独立したモジュールとして import できない");
                return nullptr;
            }
            module_files.insert(canonical);
        }
        const auto* main_source = read_source(path);
        if (main_source == nullptr) {
            return nullptr;
        }
        arena.syntax.load_part = [&](const source::SourceFile& parent,
                                     ast::Identifier part) -> const source::SourceFile* {
            const std::filesystem::path relative{part.name};
            if (relative.empty() || relative.has_root_path() ||
                relative.extension() != kirx::source::kExtension) {
                modern_diagnostic(diagnostics, part.span, "part には相対パスの .kirx ファイルを指定する");
                return nullptr;
            }
            std::error_code ec;
            const auto root = std::filesystem::weakly_canonical(
                overlay_key(src_dir.empty() ? std::filesystem::path{"."} : src_dir), ec);
            if (ec) {
                modern_diagnostic(diagnostics, part.span, "パッケージのソースルートを解決できない");
                return nullptr;
            }
            const auto requested = std::filesystem::path{parent.path()}.parent_path() / relative;
            const auto absolute = std::filesystem::absolute(requested, ec);
            if (ec) {
                modern_diagnostic(diagnostics, part.span, "構成ファイルのパスを解決できない");
                return nullptr;
            }
            const auto resolved = std::filesystem::weakly_canonical(absolute, ec);
            const auto within = resolved.lexically_relative(root);
            if (ec || within.empty() || within.has_root_path() || *within.begin() == "..") {
                modern_diagnostic(diagnostics, part.span, "ソースルートの外の part は読み込めない");
                return nullptr;
            }
            if (module_files.contains(resolved)) {
                modern_diagnostic(diagnostics, part.span, "独立したモジュールを part に指定できない");
                return nullptr;
            }
            if (!part_owners.emplace(resolved, part.span).second) {
                modern_diagnostic(diagnostics, part.span, "同じ構成ファイルを複数回所有できない");
                return nullptr;
            }
            return read_source(requested);
        };
        auto parsed = parser::parse_file(*main_source, arena, diagnostics);
        arena.syntax.load_part = {};
        return &files.emplace_back(parsed);
    };

    const ast::File* root = load(root_file, packages.front().src_dir);
    if (root == nullptr) {
        return program;
    }
    modules.push_back({.file = root, .path = {}, .imports = {}});
    module_package.push_back(0);
    std::error_code ec;
    const std::filesystem::path root_canonical = std::filesystem::weakly_canonical(root_file, ec);
    for (const std::filesystem::path& extra : options.extra_modules) {
        const auto canonical = std::filesystem::weakly_canonical(overlay_key(extra), ec);
        if (canonical == root_canonical || part_owners.contains(canonical)) {
            continue;
        }
        std::filesystem::path relative = extra.lexically_relative(packages.front().src_dir);
        relative.replace_extension();
        std::vector<std::string> path;
        for (const auto& part : relative) {
            path.push_back(part.string());
        }
        const std::string key = join(path, ".");
        if (path.empty() || by_path.contains(key)) {
            continue;
        }
        const ast::File* loaded = load(extra, packages.front().src_dir);
        if (loaded == nullptr) {
            continue;
        }
        by_path.emplace(key, static_cast<std::uint32_t>(modules.size()));
        modules.push_back({.file = loaded, .path = std::move(path), .imports = {}});
        module_package.push_back(0);
    }
    for (std::size_t i = 0; i < modules.size(); ++i) {
        const std::size_t package = module_package.at(i);
        std::vector<sema::ImportTarget> targets;
        for (const ast::ImportDecl& import : modules.at(i).file->imports) {
            if (import.path.empty()) {
                targets.push_back({.module = std::nullopt, .expected_file = {}});
                continue;
            }
            const bool std_source = import.path.size() == 2 && import.path.front().name == "std" &&
                                    sema::is_source_module(import.path.back().name);
            if (import.path.front().name == "std" && !std_source) {
                targets.push_back({.module = std::nullopt, .expected_file = {}});
                continue;
            }
            std::vector<std::string> written;
            for (const ast::Identifier& part : import.path) {
                written.emplace_back(part.name);
            }
            std::size_t target_package = package;
            std::vector<std::string> rest = written;
            const std::span<const Package> current = packages.subspan(package, 1);
            const auto& deps = current.front().dependencies;
            if (const auto dep = deps.find(written.front()); !std_source && dep != deps.end()) {
                bool local = false;
                if (packages.subspan(dep->second, 1).front().bundled) {
                    auto candidate = current.front().src_dir;
                    for (const auto& part : written) {
                        candidate /= part;
                    }
                    candidate += kirx::source::kExtension;
                    local = std::filesystem::is_regular_file(candidate, ec) ||
                            options.overlays.contains(overlay_key(candidate));
                }
                if (!local) {
                    target_package = dep->second;
                    rest.erase(rest.begin());
                }
            }
            const Package& target = packages.subspan(target_package, 1).front();
            std::filesystem::path module_file = target.src_dir;
            std::filesystem::path source_root = target.src_dir;
            if (std_source) {
                const auto lib = bundled_dir();
                if (!lib) {
                    targets.push_back(
                        {.module = std::nullopt, .expected_file = "lib/std/simd.kirx"});
                    continue;
                }
                module_file = *lib;
                source_root = *lib;
            }
            if (rest.empty()) {
                module_file /= "lib";
            }
            for (const std::string& part : rest) {
                module_file /= part;
            }
            module_file += kirx::source::kExtension;
            std::vector<std::string> path;
            if (!std_source && target_package != 0) {
                path.push_back(target.name);
            }
            path.insert(path.end(), rest.begin(), rest.end());
            const std::string key = (std_source ? "@stdlib/" : "") + join(path, ".");
            if (const auto found = by_path.find(key); found != by_path.end()) {
                targets.push_back({.module = found->second, .expected_file = {}});
                continue;
            }
            std::string display = module_file.string();
            if (!std_source && target_package == 0) {
                display =
                    (std::filesystem::path{"src"} / module_file.lexically_relative(target.src_dir))
                        .generic_string();
            }
            if (!std::filesystem::is_regular_file(module_file, ec) &&
                !options.overlays.contains(overlay_key(module_file))) {
                targets.push_back({.module = std::nullopt, .expected_file = display});
                continue;
            }
            if (std::filesystem::weakly_canonical(module_file, ec) == root_canonical) {
                diagnostics.report(
                    diag::Diagnostic::error(diag::Code::ImportCycle,
                                            i18n::format("入口のモジュール `{}` は import できない",
                                                         join(written, ".")))
                        .primary(import.path_span)
                        .note(i18n::tr(
                            "入口のモジュールは、ほかのすべてのモジュールを import する側")));
                targets.push_back({.module = std::nullopt, .expected_file = display});
                continue;
            }
            const ast::File* loaded = load(module_file, source_root);
            if (loaded == nullptr) {
                targets.push_back({.module = std::nullopt, .expected_file = display});
                continue;
            }
            const auto index = static_cast<std::uint32_t>(modules.size());
            by_path.emplace(key, index);
            modules.push_back({.file = loaded, .path = std::move(path), .imports = {}});
            module_package.push_back(target_package);
            targets.push_back({.module = index, .expected_file = {}});
        }
        modules.at(i).imports = std::move(targets);
    }
    if (diagnostics.has_errors()) {
        bool load_failed = false;
        for (const diag::Diagnostic& d : diagnostics.diagnostics()) {
            load_failed = load_failed || d.code == diag::Code::CannotReadFile ||
                          d.code == diag::Code::InvalidUtf8;
        }
        if (load_failed) {
            return program;
        }
    }
    program->analysis.emplace(analyze_modern(modules, arena, diagnostics));
    if (!diagnostics.has_errors() && has_noalloc(*program->analysis)) {
        program->checked_module.emplace(kir::lower(*program->analysis));
        check_noalloc(*program->checked_module, diagnostics);
    }
    return program;
}

std::optional<CppProgram> compile_program(const std::filesystem::path& root_file,
                                          const std::filesystem::path& src_dir,
                                          source::SourceManager& sources,
                                          diag::DiagnosticEngine& diagnostics,
                                          const ProgramOptions& options) {
    const std::vector<Package> packages{{.name = {}, .src_dir = src_dir, .dependencies = {}}};
    return compile_with(packages, root_file, sources, diagnostics, options,
                        [&](const kir::Module& module, const codegen::CppOptions& cpp_options) {
                            bool exceptions = false;
                            for (std::uint32_t m = 0; m < module.modules().size(); ++m) {
                                exceptions = exceptions || codegen::includes_cpp_headers(module, m);
                            }
                            return CppProgram{
                                .main = codegen::generate_cpp(module, sources, cpp_options),
                                .bridge =
                                    codegen::generate_cpp_bridge(module, sources, cpp_options),
                                .exceptions = exceptions,
                            };
                        });
}

std::optional<std::vector<codegen::CppFile>>
compile_program_files(std::span<const Package> packages, const std::filesystem::path& root_file,
                      source::SourceManager& sources, diag::DiagnosticEngine& diagnostics,
                      const ProgramOptions& options) {
    return compile_with(packages, root_file, sources, diagnostics, options,
                        [&](const kir::Module& module, const codegen::CppOptions& cpp_options) {
                            return codegen::generate_cpp_files(module, sources, cpp_options);
                        });
}

} // namespace kirx::driver
