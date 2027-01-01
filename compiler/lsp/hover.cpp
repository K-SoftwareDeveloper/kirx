#include "lsp/hover.hpp"

#include "ast/ast.hpp"
#include "driver/compile.hpp"
#include "i18n/i18n.hpp"
#include "sema/sema.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace kirx::lsp {
namespace {

struct Hit {
    source::Span span;
    std::optional<sema::Symbol> symbol;
    const sema::EnumCase* enum_case = nullptr;
    const ast::Expr* expr = nullptr;
};

std::string type_name(sema::Type type) {
    return std::string{type.name()};
}

std::string code_block(const std::string& code) {
    return "```kirx\n" + code + "\n```";
}

std::string describe(const sema::Variable& var) {
    std::string prefix;
    if (var.is_const_ref()) {
        prefix = "const ref ";
    } else if (var.is_ref()) {
        prefix = "ref ";
    } else if (var.is_const()) {
        prefix = "const ";
    }
    const std::string_view kind = var.is_param() ? i18n::tr("引数") : i18n::tr("変数");
    return code_block(std::format("{}{} {}", prefix, type_name(var.type()), var.name().name)) +
           "\n\n" + std::string{kind};
}

std::string describe(const sema::Function& fn) {
    std::string params;
    for (const sema::Variable* param : fn.params()) {
        if (!params.empty()) {
            params += ", ";
        }
        if (param->is_const_ref()) {
            params += "const ref ";
        } else if (param->is_ref()) {
            params += "ref ";
        }
        params += std::format("{} {}", type_name(param->type()), param->name().name);
    }
    std::string name{fn.name()};
    if (const sema::Struct* owner = fn.owner()) {
        if (fn.is_constructor()) {
            name = std::string{owner->name()};
        } else if (fn.is_destructor()) {
            name = std::format("{}.~{}", owner->name(), owner->name());
        } else {
            name = std::format("{}.{}", owner->name(), fn.name());
        }
    }
    std::string signature;
    if (fn.is_static()) {
        signature += "static ";
    }
    if (fn.decl().is_unsafe()) {
        signature += "unsafe ";
    }
    if (fn.is_constructor() || fn.is_destructor()) {
        signature += std::format("{}({})", name, params);
    } else {
        signature += std::format("{} {}({})", type_name(fn.return_type()), name, params);
    }
    if (fn.is_const()) {
        signature += " const";
    }
    const std::string_view kind = fn.is_method() ? i18n::tr("メソッド") : i18n::tr("関数");
    return code_block(signature) + "\n\n" + std::string{kind};
}

std::string describe(const sema::Field& field) {
    std::string prefix;
    if (field.is_static()) {
        prefix = "static ";
    }
    if (field.is_weak()) {
        prefix += "weak ";
    }
    return code_block(std::format("{}{} {}.{}", prefix, type_name(field.type()),
                                  field.owner().name(), field.name())) +
           i18n::tr("\n\nフィールド");
}

std::string describe(const sema::Struct& st) {
    std::string keyword = "struct";
    if (st.is_interface()) {
        keyword = "interface";
    } else if (st.is_class()) {
        keyword = "class";
    } else if (st.is_unique()) {
        keyword = "unique struct";
    }
    std::string text = std::format("{} {}", keyword, type_name(st.type()));
    std::string bases;
    if (const sema::Struct* base = st.base()) {
        bases = std::string{base->name()};
    }
    for (const sema::Struct* iface : st.interfaces()) {
        bases += bases.empty() ? "" : ", ";
        bases += iface->name();
    }
    if (!bases.empty()) {
        text += " : " + bases;
    }
    return code_block(text);
}

std::string describe(const sema::EnumCase& c) {
    std::string text = std::format("{}.{}", c.owner().name(), c.name());
    const auto fields = c.decl().fields;
    if (!c.fields().empty()) {
        std::string list;
        for (std::size_t i = 0; i < c.fields().size(); ++i) {
            list += i == 0 ? "" : ", ";
            list += type_name(c.fields().at(i));
            if (i < fields.size() && !fields.subspan(i, 1).front().name.name.empty()) {
                list += ' ';
                list += fields.subspan(i, 1).front().name.name;
            }
        }
        text += "(" + list + ")";
    }
    return code_block(text) + i18n::tr("\n\nenum のケース");
}

std::string describe(const sema::Enum& e) {
    std::string cases;
    for (const auto& c : e.cases()) {
        cases += cases.empty() ? "" : ", ";
        cases += c->name();
    }
    return code_block(std::format("enum {} {{ {} }}", e.name(), cases));
}

std::string describe(const sema::Symbol& symbol) {
    return std::visit(
        [](const auto& target) -> std::string {
            using T = std::decay_t<decltype(target)>;
            if constexpr (std::is_same_v<T, sema::BuiltinFunction>) {
                switch (target) {
                    case sema::BuiltinFunction::Println:
                        return code_block("void println(x)") +
                               i18n::tr("\n\n組み込み関数（改行あり）");
                    case sema::BuiltinFunction::Print:
                        return code_block("void print(x)") +
                               i18n::tr("\n\n組み込み関数（改行なし）");
                    case sema::BuiltinFunction::Native:
                        return i18n::tr("標準ライブラリの関数");
                }
                return {};
            } else {
                return target != nullptr ? describe(*target) : std::string{};
            }
        },
        symbol);
}

class Finder {
public:
    Finder(const sema::Analysis& analysis, source::FileId file, std::uint32_t offset)
        : analysis_(analysis), file_(file), offset_(offset) {}

    [[nodiscard]] const std::optional<Hit>& hit() const { return hit_; }

    void file(const ast::File& file) {
        for (const ast::Decl* decl : file.decls) {
            this->decl(decl);
        }
    }

private:
    [[nodiscard]] bool contains(source::Span span) const {
        return span.file == file_ && span.begin <= offset_ && offset_ < span.end;
    }

    void record(Hit hit) {
        if (!contains(hit.span)) {
            return;
        }
        if (!hit_ || hit.span.size() <= hit_->span.size()) {
            hit_ = hit;
        }
    }

    void name(const ast::Identifier& id, std::optional<sema::Symbol> symbol) {
        if (!id.name.empty() && symbol) {
            record({
                .span = id.span,
                .symbol = symbol,
                .enum_case = nullptr,
                .expr = nullptr,
            });
        }
    }

    const sema::Struct* struct_of(const ast::StructDecl& decl) const {
        for (const auto& st : analysis_.structs()) {
            if (&st->decl() == &decl) {
                return st.get();
            }
        }
        return nullptr;
    }

    const sema::Enum* enum_of(const ast::EnumDecl& decl) const {
        for (const auto& e : analysis_.enums()) {
            if (&e->decl() == &decl) {
                return e.get();
            }
        }
        return nullptr;
    }

    void function(const ast::FunctionDecl& decl) {
        const sema::Function* fn = analysis_.function_of(decl);
        if (fn != nullptr) {
            name(decl.name(), sema::Symbol{fn});
        }
        const auto params = decl.params();
        for (std::size_t i = 0; i < params.size(); ++i) {
            const ast::Param& param = params.subspan(i, 1).front();
            if (fn != nullptr && i < fn->params().size()) {
                name(param.name, sema::Symbol{fn->params().at(i)});
            }
            expr(param.default_value);
        }
        if (decl.body() != nullptr) {
            stmt(decl.body());
        }
    }

    void decl(const ast::Decl* decl) {
        if (decl == nullptr) {
            return;
        }
        // impl は型宣言の範囲外や別の構成ファイルにも置ける。
        if (const auto* sd = ast::dyn_cast<ast::StructDecl>(decl)) {
            for (const ast::FunctionDecl* method : sd->methods()) {
                if (method != nullptr && contains(method->span())) {
                    function(*method);
                }
            }
            if (!contains(sd->span())) {
                return;
            }
            const sema::Struct* st = struct_of(*sd);
            if (st != nullptr) {
                name(sd->name(), sema::Symbol{st});
            }
            for (const ast::FieldDecl& field : sd->fields()) {
                if (st != nullptr) {
                    for (const sema::Field* f : st->fields()) {
                        if (&f->decl() == &field) {
                            name(field.name, sema::Symbol{f});
                        }
                    }
                    for (const sema::Field* f : st->static_fields()) {
                        if (&f->decl() == &field) {
                            name(field.name, sema::Symbol{f});
                        }
                    }
                }
                expr(field.default_value);
            }
            return;
        }
        if (!contains(decl->span())) {
            return;
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(decl)) {
            function(*fn);
        } else if (const auto* ed = ast::dyn_cast<ast::EnumDecl>(decl)) {
            const sema::Enum* e = enum_of(*ed);
            if (e == nullptr) {
                return;
            }
            name(ed->name(), sema::Symbol{e});
            for (const ast::EnumCaseDecl& c : ed->cases()) {
                if (const sema::EnumCase* found = e->find_case(c.name.name)) {
                    record({
                        .span = c.name.span,
                        .symbol = std::nullopt,
                        .enum_case = found,
                        .expr = nullptr,
                    });
                }
            }
        }
    }

    void stmt(const ast::Stmt* stmt) {
        if (stmt == nullptr || !contains(stmt->span())) {
            return;
        }
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(stmt)) {
            for (const ast::Stmt* s : block->stmts()) {
                this->stmt(s);
            }
        } else if (const auto* es = ast::dyn_cast<ast::ExprStmt>(stmt)) {
            expr(es->expr());
        } else if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(stmt)) {
            var_decl(*var);
        } else if (const auto* is = ast::dyn_cast<ast::IfStmt>(stmt)) {
            if (is->binding() != nullptr) {
                var_decl(*is->binding());
            }
            expr(is->cond());
            this->stmt(is->then_branch());
            this->stmt(is->else_branch());
        } else if (const auto* ws = ast::dyn_cast<ast::WhileStmt>(stmt)) {
            expr(ws->cond());
            this->stmt(ws->body());
        } else if (const auto* fs = ast::dyn_cast<ast::ForStmt>(stmt)) {
            this->stmt(fs->init());
            expr(fs->cond());
            expr(fs->step());
            this->stmt(fs->body());
        } else if (const auto* fi = ast::dyn_cast<ast::ForInStmt>(stmt)) {
            if (const auto* vars = analysis_.for_in_of(*fi)) {
                if (vars->var != nullptr) {
                    name(fi->name(), sema::Symbol{vars->var});
                }
                if (fi->value_name() && vars->value_var != nullptr) {
                    name(*fi->value_name(), sema::Symbol{vars->value_var});
                }
            }
            expr(fi->iterable());
            expr(fi->range_end());
            this->stmt(fi->body());
        } else if (const auto* rs = ast::dyn_cast<ast::ReturnStmt>(stmt)) {
            expr(rs->value());
        } else if (const auto* ds = ast::dyn_cast<ast::DeferStmt>(stmt)) {
            this->stmt(ds->body());
        } else if (const auto* us = ast::dyn_cast<ast::UnsafeStmt>(stmt)) {
            this->stmt(us->body());
        }
    }

    void var_decl(const ast::VarDeclStmt& var) {
        if (const sema::Variable* v = analysis_.variable_of(var)) {
            name(var.name(), sema::Symbol{v});
        }
        expr(var.init());
    }

    void pattern(const ast::Pattern* pattern) {
        if (pattern == nullptr || !contains(pattern->span())) {
            return;
        }
        if (const auto* np = ast::dyn_cast<ast::NamePattern>(pattern)) {
            if (const sema::Variable* v = analysis_.pattern_var_of(*np)) {
                name(np->name(), sema::Symbol{v});
            }
        } else if (const auto* cp = ast::dyn_cast<ast::CasePattern>(pattern)) {
            if (const sema::EnumCase* c = analysis_.pattern_case_of(*cp)) {
                record({
                    .span = cp->name().span,
                    .symbol = std::nullopt,
                    .enum_case = c,
                    .expr = nullptr,
                });
            }
            for (const ast::Pattern* arg : cp->args()) {
                this->pattern(arg);
            }
        } else if (const auto* lp = ast::dyn_cast<ast::LiteralPattern>(pattern)) {
            expr(lp->value());
        }
    }

    void expr(const ast::Expr* expr) {
        if (expr == nullptr || !contains(expr->span())) {
            return;
        }
        if (analysis_.type_of(*expr)) {
            record({
                .span = expr->span(),
                .symbol = std::nullopt,
                .enum_case = nullptr,
                .expr = expr,
            });
        }
        if (const auto* ne = ast::dyn_cast<ast::NameExpr>(expr)) {
            if (const auto symbol = analysis_.symbol_of(*ne)) {
                record({
                    .span = ne->name().span,
                    .symbol = symbol,
                    .enum_case = nullptr,
                    .expr = analysis_.type_of(*ne) ? expr : nullptr,
                });
            }
        } else if (const auto* me = ast::dyn_cast<ast::MemberExpr>(expr)) {
            this->expr(me->object());
            if (const sema::EnumCase* c = analysis_.enum_case_of(*me)) {
                record({
                    .span = me->member().span,
                    .symbol = std::nullopt,
                    .enum_case = c,
                    .expr = nullptr,
                });
            } else if (const auto member = analysis_.member_of(*me)) {
                std::optional<sema::Symbol> symbol;
                if (const auto* const* field = std::get_if<const sema::Field*>(&*member)) {
                    symbol = sema::Symbol{*field};
                } else if (const auto* const* fn = std::get_if<const sema::Function*>(&*member)) {
                    symbol = sema::Symbol{*fn};
                }
                record({
                    .span = me->member().span,
                    .symbol = symbol,
                    .enum_case = nullptr,
                    .expr = nullptr,
                });
            } else if (analysis_.type_of(*me)) {
                record({
                    .span = me->member().span,
                    .symbol = std::nullopt,
                    .enum_case = nullptr,
                    .expr = expr,
                });
            }
        } else if (const auto* call = ast::dyn_cast<ast::CallExpr>(expr)) {
            this->expr(call->callee());
            if (const sema::EnumCase* c = analysis_.enum_case_of(*call)) {
                source::Span name_span = call->callee()->span();
                if (const auto* callee = ast::dyn_cast<ast::MemberExpr>(call->callee())) {
                    name_span = callee->member().span;
                } else if (const auto* named = ast::dyn_cast<ast::NameExpr>(call->callee())) {
                    name_span = named->name().span;
                }
                record({
                    .span = name_span,
                    .symbol = std::nullopt,
                    .enum_case = c,
                    .expr = nullptr,
                });
            }
            for (const ast::Expr* arg : call->args()) {
                this->expr(arg);
            }
        } else if (const auto* pe = ast::dyn_cast<ast::ParenExpr>(expr)) {
            this->expr(pe->inner());
        } else if (const auto* ue = ast::dyn_cast<ast::UnaryExpr>(expr)) {
            this->expr(ue->operand());
        } else if (const auto* be = ast::dyn_cast<ast::BinaryExpr>(expr)) {
            this->expr(be->lhs());
            this->expr(be->rhs());
        } else if (const auto* ae = ast::dyn_cast<ast::AssignExpr>(expr)) {
            this->expr(ae->target());
            this->expr(ae->value());
        } else if (const auto* is = ast::dyn_cast<ast::InterpolatedStringExpr>(expr)) {
            for (const ast::Interpolation& hole : is->holes()) {
                this->expr(hole.value);
            }
        } else if (const auto* ll = ast::dyn_cast<ast::ListLiteralExpr>(expr)) {
            for (const ast::Expr* e : ll->elements()) {
                this->expr(e);
            }
        } else if (const auto* tl = ast::dyn_cast<ast::TupleLiteralExpr>(expr)) {
            for (const ast::Expr* e : tl->elements()) {
                this->expr(e);
            }
        } else if (const auto* ml = ast::dyn_cast<ast::MapLiteralExpr>(expr)) {
            for (const ast::MapEntry& entry : ml->entries()) {
                this->expr(entry.key);
                this->expr(entry.value);
            }
        } else if (const auto* ie = ast::dyn_cast<ast::IndexExpr>(expr)) {
            this->expr(ie->object());
            this->expr(ie->index());
        } else if (const auto* re = ast::dyn_cast<ast::RefExpr>(expr)) {
            this->expr(re->inner());
        } else if (const auto* te = ast::dyn_cast<ast::TryExpr>(expr)) {
            this->expr(te->operand());
        } else if (const auto* le = ast::dyn_cast<ast::LambdaExpr>(expr)) {
            this->expr(le->body_expr());
            if (le->body_block() != nullptr) {
                stmt(le->body_block());
            }
        } else if (const auto* sl = ast::dyn_cast<ast::StructLiteralExpr>(expr)) {
            const auto* fields = analysis_.literal_fields_of(*sl);
            const auto inits = sl->inits();
            for (std::size_t i = 0; i < inits.size(); ++i) {
                const ast::FieldInit& init = inits.subspan(i, 1).front();
                if (fields != nullptr && i < fields->size() && fields->at(i) != nullptr) {
                    name(init.name, sema::Symbol{fields->at(i)});
                }
                this->expr(init.value);
            }
        } else if (const auto* mx = ast::dyn_cast<ast::MatchExpr>(expr)) {
            this->expr(mx->subject());
            for (const ast::MatchArm& arm : mx->arms()) {
                pattern(arm.pattern);
                this->expr(arm.value);
                if (arm.block != nullptr) {
                    stmt(arm.block);
                }
            }
        }
    }

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const sema::Analysis& analysis_;
    source::FileId file_;
    std::uint32_t offset_;
    std::optional<Hit> hit_;
};

} // namespace

std::optional<HoverInfo> hover(const driver::ProgramAnalysis& program, source::FileId file,
                               std::uint32_t offset) {
    if (!program.analysis) {
        return std::nullopt;
    }
    const sema::Analysis& analysis = *program.analysis;
    Finder finder{analysis, file, offset};
    const auto owner = program.arena.syntax.owner_file(file);
    for (const sema::ModuleInput& module : program.modules) {
        if (module.file != nullptr && module.file->file == owner) {
            finder.file(*module.file);
        }
    }
    const std::optional<Hit>& hit = finder.hit();
    if (!hit) {
        return std::nullopt;
    }
    std::string markdown;
    if (hit->enum_case != nullptr) {
        markdown = describe(*hit->enum_case);
    } else if (hit->symbol) {
        markdown = describe(*hit->symbol);
        const auto* fn = std::get_if<const sema::Function*>(&*hit->symbol);
        if (fn != nullptr && *fn != nullptr &&
            program.arena.syntax.generated_methods.contains(&(*fn)->decl())) {
            const auto internal = (*fn)->name();
            std::string visible;
            if (internal == "kirxModernInit" || internal.starts_with("kirxModernInit_")) {
                visible = "init";
            } else if (const auto* st = (*fn)->owner()) {
                for (const auto& group : program.arena.syntax.groups) {
                    if (group.owner.span != st->decl().name().span) {
                        continue;
                    }
                    const auto prefix = std::format("kirxGroup{}_{}_", group.name.name.size(),
                                                    group.name.name);
                    if (internal.starts_with(prefix)) {
                        visible = std::format("{}.{}", group.name.name,
                                              internal.substr(prefix.size()));
                        break;
                    }
                }
            }
            if (!visible.empty()) {
                if (const auto at = markdown.find(internal); at != std::string::npos) {
                    markdown.replace(at, internal.size(), visible);
                }
            }
        }
    }
    if (markdown.empty() && hit->expr != nullptr) {
        if (const auto type = analysis.type_of(*hit->expr)) {
            if (type->is_error()) {
                return std::nullopt;
            }
            markdown = code_block(type_name(*type));
        }
    }
    if (markdown.empty()) {
        return std::nullopt;
    }
    return HoverInfo{.markdown = std::move(markdown), .span = hit->span};
}

} // namespace kirx::lsp
