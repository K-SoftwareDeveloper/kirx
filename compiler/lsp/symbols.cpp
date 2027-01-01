#include "lsp/symbols.hpp"

#include "ast/ast.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirx::lsp {
namespace {

SymbolKind struct_kind(const ast::StructDecl& sd) {
    if (sd.is_interface()) {
        return SymbolKind::Interface;
    }
    return sd.is_class() ? SymbolKind::Class : SymbolKind::Struct;
}

std::string_view slice(std::string_view text, source::Span span, source::FileId target) {
    if (span.file != target || span.begin > span.end || span.end > text.size()) {
        return {};
    }
    return text.substr(span.begin, span.size());
}

source::Span cover(source::Span a, source::Span b) {
    if (a.file != b.file) {
        return b;
    }
    return {.file = a.file, .begin = std::min(a.begin, b.begin), .end = std::max(a.end, b.end)};
}

std::string function_detail(const ast::FunctionDecl& fn, std::string_view text,
                            source::FileId target) {
    if (fn.is_constant()) {
        return fn.return_type() != nullptr
                   ? std::string{slice(text, fn.return_type()->span(), target)}
                   : std::string{};
    }
    std::string params;
    for (const ast::Param& param : fn.params()) {
        const auto written = slice(text, param.span, target);
        if (!params.empty()) {
            params += ", ";
        }
        params += written.empty() ? param.name.name : written;
    }
    std::string detail = "(" + params + ")";
    if (fn.function_kind() == ast::FunctionKind::Normal && fn.return_type() != nullptr) {
        const auto result = slice(text, fn.return_type()->span(), target);
        if (!result.empty() && result != "init" && result != "fn") {
            detail += " -> ";
            detail += result;
        }
    }
    return detail;
}

DocumentSymbol function_symbol(const ast::FunctionDecl& fn, std::string_view text,
                               bool is_method, source::FileId target) {
    SymbolKind kind = is_method ? SymbolKind::Method : SymbolKind::Function;
    std::string name{fn.name().name};
    const auto written = slice(text, fn.name().span, target);
    switch (fn.function_kind()) {
        case ast::FunctionKind::Constructor:
            kind = SymbolKind::Constructor;
            if (written == "init") {
                name = "init";
            }
            break;
        case ast::FunctionKind::Destructor:
            kind = SymbolKind::Constructor;
            name = written == "drop" ? "drop" : "~" + name;
            break;
        case ast::FunctionKind::Normal:
            if (fn.is_constant()) {
                kind = SymbolKind::Constant;
            } else if (written == "init" &&
                       (name == "kirxModernInit" || name.starts_with("kirxModernInit_"))) {
                name = "init";
                kind = SymbolKind::Constructor;
            } else if (is_method && name.starts_with("kirxGroup") && !written.empty()) {
                name = std::string{written};
            }
            break;
    }
    if (const auto op = fn.modifiers().op) {
        name = "operator" + std::string{ast::op_spelling(*op)};
    }
    return {
        .name = std::move(name),
        .detail = function_detail(fn, text, target),
        .kind = kind,
        .range = cover(fn.span(), fn.name().span),
        .selection = fn.name().span,
        .children = {},
    };
}

} // namespace

std::vector<DocumentSymbol> document_symbols(const ast::File& file, std::string_view text,
                                              source::FileId target) {
    std::vector<DocumentSymbol> result;
    const auto position = [](const DocumentSymbol& symbol) { return symbol.range.begin; };
    for (const ast::Decl* decl : file.decls) {
        if (decl == nullptr) {
            continue;
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(decl)) {
            if (fn->name().span.file == target && !fn->name().name.empty()) {
                result.push_back(function_symbol(*fn, text, false, target));
            }
        } else if (const auto* sd = ast::dyn_cast<ast::StructDecl>(decl)) {
            const bool local = sd->name().span.file == target && !sd->name().name.empty();
            std::vector<DocumentSymbol> members;
            if (local) {
                for (const ast::FieldDecl& field : sd->fields()) {
                    if (field.name.name.empty() || field.name.span.file != target) {
                        continue;
                    }
                    members.push_back({
                        .name = std::string{field.name.name},
                        .detail = field.type != nullptr
                                      ? std::string{slice(text, field.type->span(), target)}
                                      : std::string{},
                        .kind = SymbolKind::Field,
                        .range = cover(field.span, field.name.span),
                        .selection = field.name.span,
                        .children = {},
                    });
                }
            }
            for (const ast::FunctionDecl* method : sd->methods()) {
                if (method == nullptr || method->name().name.empty() ||
                    method->name().span.file != target) {
                    continue;
                }
                auto item = function_symbol(*method, text, true, target);
                const auto span = sd->span();
                if (local && span.file == target && span.begin <= item.range.begin &&
                    item.range.end <= span.end) {
                    members.push_back(std::move(item));
                } else {
                    // 親の range に収まらない impl は子にしない。
                    result.push_back(std::move(item));
                }
            }
            if (local) {
                std::ranges::sort(members, {}, position);
                result.push_back({
                    .name = std::string{sd->name().name},
                    .detail = {},
                    .kind = struct_kind(*sd),
                    .range = cover(sd->span(), sd->name().span),
                    .selection = sd->name().span,
                    .children = std::move(members),
                });
            }
        } else if (const auto* ed = ast::dyn_cast<ast::EnumDecl>(decl)) {
            if (ed->name().name.empty() || ed->name().span.file != target) {
                continue;
            }
            DocumentSymbol symbol{
                .name = std::string{ed->name().name},
                .detail = {},
                .kind = SymbolKind::Enum,
                .range = cover(ed->span(), ed->name().span),
                .selection = ed->name().span,
                .children = {},
            };
            for (const ast::EnumCaseDecl& c : ed->cases()) {
                if (c.name.name.empty() || c.name.span.file != target) {
                    continue;
                }
                std::string detail;
                for (const ast::EnumFieldDecl& field : c.fields) {
                    if (!detail.empty()) {
                        detail += ", ";
                    }
                    if (field.type != nullptr) {
                        detail += slice(text, field.type->span(), target);
                    }
                    if (!field.name.name.empty()) {
                        detail += ' ';
                        detail += field.name.name;
                    }
                }
                symbol.children.push_back({
                    .name = std::string{c.name.name},
                    .detail = c.fields.empty() ? std::string{} : "(" + detail + ")",
                    .kind = SymbolKind::EnumMember,
                    .range = cover(c.span, c.name.span),
                    .selection = c.name.span,
                    .children = {},
                });
            }
            result.push_back(std::move(symbol));
        }
    }
    std::ranges::stable_sort(result, {}, position);
    return result;
}

} // namespace kirx::lsp
