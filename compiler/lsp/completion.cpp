#include "lsp/completion.hpp"

#include "ast/ast.hpp"
#include "driver/compile.hpp"
#include "sema/sema.hpp"
#include "sema/stdlib.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::lsp {
namespace {

// 予約語のうち、今書けるもの（`panic`・`self`・`case`・`default` はまだ使えないので出さない）。
constexpr std::array<std::string_view, 36> kKeywords{
    "auto",      "break",   "class",  "const",    "continue", "defer",     "else",   "enum",
    "escaping",  "extern",  "false",  "fn",       "for",      "if",        "import", "in",
    "interface", "match",   "null",   "override", "private",  "protected", "public", "ref",
    "return",    "shared",  "static", "struct",   "super",    "this",      "true",   "unique",
    "unsafe",    "virtual", "weak",   "while",
};

constexpr std::array<std::string_view, 27> kBuiltinTypes{
    "void", "bool", "char", "string", "int", "uint",   "float", "double", "i8",
    "i16",  "i32",  "i64",  "isize",  "u8",  "u16",    "u32",   "u64",    "usize",
    "f32",  "f64",  "List", "Map",    "Set", "Result", "Mutex", "Atomic", "Channel",
};

bool is_name_byte(char c) {
    const auto u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' ||
           u >= 0x80;
}

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// offset の直前の名前の始まり。
std::uint32_t name_start(std::string_view text, std::uint32_t offset) {
    while (offset > 0 && is_name_byte(text.at(offset - 1))) {
        --offset;
    }
    return offset;
}

bool contains(source::Span span, std::uint32_t offset) {
    return span.begin <= offset && offset <= span.end;
}

std::string type_name(sema::Type type) {
    return std::string{type.name()};
}

// `(i32 a, i32 b) -> i32`
std::string function_detail(const sema::Function& fn) {
    std::string params;
    for (const sema::Variable* param : fn.params()) {
        if (!params.empty()) {
            params += ", ";
        }
        if (param == nullptr) {
            continue;
        }
        if (param->is_const_ref()) {
            params += "const ref ";
        } else if (param->is_ref()) {
            params += "ref ";
        }
        params += type_name(param->type());
        params += ' ';
        params += param->name().name;
    }
    if (fn.decl().is_constant()) {
        return type_name(fn.return_type());
    }
    std::string detail = "(" + params + ")";
    if (!fn.is_constructor() && !fn.is_destructor()) {
        detail += " -> " + type_name(fn.return_type());
    }
    return detail;
}

// `f64(f64)` のような標準ライブラリの型の書き方を、そのまま補足にする。
std::string native_detail(const sema::NativeFunction& fn) {
    return std::string{fn.signature};
}

CompletionKind struct_kind(const sema::Struct& st) {
    if (st.is_interface()) {
        return CompletionKind::Interface;
    }
    return st.is_class() ? CompletionKind::Class : CompletionKind::Struct;
}

class Items {
public:
    void add(std::string_view label, CompletionKind kind, std::string detail = {}) {
        if (label.empty() || !seen_.emplace(label).second) {
            return;
        }
        items_.push_back({.label = std::string{label}, .kind = kind, .detail = std::move(detail)});
    }

    void add_function(const sema::Function& fn, bool is_method) {
        CompletionKind kind = is_method ? CompletionKind::Method : CompletionKind::Function;
        if (fn.decl().is_constant()) {
            kind = CompletionKind::Constant;
        }
        add(fn.name(), kind, function_detail(fn));
    }

    void add_struct(const sema::Struct& st) { add(st.name(), struct_kind(st)); }

    void add_enum(const sema::Enum& e) { add(e.name(), CompletionKind::Enum); }

    std::vector<CompletionItem> take() { return std::move(items_); }

private:
    std::set<std::string, std::less<>> seen_;
    std::vector<CompletionItem> items_;
};

// --- `.` の左の式を探す ---------------------------------------------------------------------

// 式 expr の子（式と文）を順に渡す。
template <typename ExprFn, typename StmtFn>
void for_each_child(const ast::Expr* expr, const ExprFn& on_expr, const StmtFn& on_stmt) {
    if (const auto* me = ast::dyn_cast<ast::MemberExpr>(expr)) {
        on_expr(me->object());
    } else if (const auto* call = ast::dyn_cast<ast::CallExpr>(expr)) {
        on_expr(call->callee());
        for (const ast::Expr* arg : call->args()) {
            on_expr(arg);
        }
    } else if (const auto* pe = ast::dyn_cast<ast::ParenExpr>(expr)) {
        on_expr(pe->inner());
    } else if (const auto* ue = ast::dyn_cast<ast::UnaryExpr>(expr)) {
        on_expr(ue->operand());
    } else if (const auto* be = ast::dyn_cast<ast::BinaryExpr>(expr)) {
        on_expr(be->lhs());
        on_expr(be->rhs());
    } else if (const auto* ae = ast::dyn_cast<ast::AssignExpr>(expr)) {
        on_expr(ae->target());
        on_expr(ae->value());
    } else if (const auto* is = ast::dyn_cast<ast::InterpolatedStringExpr>(expr)) {
        for (const ast::Interpolation& hole : is->holes()) {
            on_expr(hole.value);
        }
    } else if (const auto* ll = ast::dyn_cast<ast::ListLiteralExpr>(expr)) {
        for (const ast::Expr* e : ll->elements()) {
            on_expr(e);
        }
    } else if (const auto* tl = ast::dyn_cast<ast::TupleLiteralExpr>(expr)) {
        for (const ast::Expr* e : tl->elements()) {
            on_expr(e);
        }
    } else if (const auto* ml = ast::dyn_cast<ast::MapLiteralExpr>(expr)) {
        for (const ast::MapEntry& entry : ml->entries()) {
            on_expr(entry.key);
            on_expr(entry.value);
        }
    } else if (const auto* ie = ast::dyn_cast<ast::IndexExpr>(expr)) {
        on_expr(ie->object());
        on_expr(ie->index());
    } else if (const auto* re = ast::dyn_cast<ast::RefExpr>(expr)) {
        on_expr(re->inner());
    } else if (const auto* te = ast::dyn_cast<ast::TryExpr>(expr)) {
        on_expr(te->operand());
    } else if (const auto* le = ast::dyn_cast<ast::LambdaExpr>(expr)) {
        on_expr(le->body_expr());
        on_stmt(le->body_block());
    } else if (const auto* sl = ast::dyn_cast<ast::StructLiteralExpr>(expr)) {
        for (const ast::FieldInit& init : sl->inits()) {
            on_expr(init.value);
        }
    } else if (const auto* mx = ast::dyn_cast<ast::MatchExpr>(expr)) {
        on_expr(mx->subject());
        for (const ast::MatchArm& arm : mx->arms()) {
            on_expr(arm.value);
            on_stmt(arm.block);
        }
    }
}

// 終わりが end の式のうち、いちばん狭いもの。
class EndFinder {
public:
    explicit EndFinder(std::uint32_t end) : end_(end) {}

    [[nodiscard]] const ast::Expr* found() const { return found_; }

    void decl(const ast::Decl* decl) {
        if (decl == nullptr || !contains(decl->span(), end_)) {
            return;
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(decl)) {
            function(*fn);
        } else if (const auto* sd = ast::dyn_cast<ast::StructDecl>(decl)) {
            for (const ast::FieldDecl& field : sd->fields()) {
                expr(field.default_value);
            }
            for (const ast::FunctionDecl* method : sd->methods()) {
                if (method != nullptr) {
                    function(*method);
                }
            }
        }
    }

private:
    void function(const ast::FunctionDecl& fn) {
        if (!contains(fn.span(), end_)) {
            return;
        }
        for (const ast::Param& param : fn.params()) {
            expr(param.default_value);
        }
        stmt(fn.body());
    }

    void stmt(const ast::Stmt* stmt) {
        if (stmt == nullptr || !contains(stmt->span(), end_)) {
            return;
        }
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(stmt)) {
            for (const ast::Stmt* s : block->stmts()) {
                this->stmt(s);
            }
        } else if (const auto* es = ast::dyn_cast<ast::ExprStmt>(stmt)) {
            expr(es->expr());
        } else if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(stmt)) {
            expr(var->init());
        } else if (const auto* is = ast::dyn_cast<ast::IfStmt>(stmt)) {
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

    void expr(const ast::Expr* expr) {
        if (expr == nullptr || !contains(expr->span(), end_)) {
            return;
        }
        if (expr->span().end == end_ && !ast::isa<ast::ErrorExpr>(*expr) &&
            (found_ == nullptr || expr->span().size() <= found_->span().size())) {
            found_ = expr;
        }
        for_each_child(
            expr, [this](const ast::Expr* child) { this->expr(child); },
            [this](const ast::Stmt* child) { this->stmt(child); });
    }

    std::uint32_t end_;
    const ast::Expr* found_ = nullptr;
};

// --- その位置で使える変数を集める ---------------------------------------------------------

class ScopeWalker {
public:
    ScopeWalker(const sema::Analysis& analysis, std::uint32_t offset)
        : analysis_(analysis), offset_(offset) {}

    // 内側（後に宣言したもの）ほど後ろ。
    [[nodiscard]] const std::vector<const sema::Variable*>& variables() const { return vars_; }

    [[nodiscard]] const sema::Function* function() const { return function_; }

    void decl(const ast::Decl* decl) {
        if (decl == nullptr || !contains(decl->span(), offset_)) {
            return;
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(decl)) {
            function(*fn);
        } else if (const auto* sd = ast::dyn_cast<ast::StructDecl>(decl)) {
            for (const ast::FunctionDecl* method : sd->methods()) {
                if (method != nullptr && contains(method->span(), offset_)) {
                    function(*method);
                }
            }
        }
    }

private:
    void add(const sema::Variable* var) {
        if (var != nullptr) {
            vars_.push_back(var);
        }
    }

    void function(const ast::FunctionDecl& decl) {
        function_ = analysis_.function_of(decl);
        if (function_ != nullptr) {
            for (const sema::Variable* param : function_->params()) {
                add(param);
            }
        }
        for (const ast::Param& param : decl.params()) {
            expr(param.default_value);
        }
        stmt(decl.body());
    }

    void stmt(const ast::Stmt* stmt) {
        if (stmt == nullptr || !contains(stmt->span(), offset_)) {
            return;
        }
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(stmt)) {
            for (const ast::Stmt* s : block->stmts()) {
                if (s == nullptr || s->span().begin >= offset_) {
                    break;
                }
                if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(s);
                    var != nullptr && var->span().end <= offset_) {
                    add(analysis_.variable_of(*var));
                }
                this->stmt(s);
            }
        } else if (const auto* es = ast::dyn_cast<ast::ExprStmt>(stmt)) {
            expr(es->expr());
        } else if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(stmt)) {
            expr(var->init());
        } else if (const auto* is = ast::dyn_cast<ast::IfStmt>(stmt)) {
            expr(is->cond());
            if (is->binding() != nullptr && is->then_branch() != nullptr &&
                contains(is->then_branch()->span(), offset_)) {
                const sema::Variable* bound = analysis_.variable_of(*is->binding());
                if (bound == nullptr) {
                    if (const auto* binding = analysis_.if_binding_of(*is)) {
                        bound = binding->var;
                    }
                }
                add(bound);
            }
            this->stmt(is->then_branch());
            this->stmt(is->else_branch());
        } else if (const auto* ws = ast::dyn_cast<ast::WhileStmt>(stmt)) {
            expr(ws->cond());
            this->stmt(ws->body());
        } else if (const auto* fs = ast::dyn_cast<ast::ForStmt>(stmt)) {
            if (const auto* init = ast::dyn_cast<ast::VarDeclStmt>(fs->init());
                init != nullptr && init->span().end <= offset_) {
                add(analysis_.variable_of(*init));
            }
            this->stmt(fs->init());
            expr(fs->cond());
            expr(fs->step());
            this->stmt(fs->body());
        } else if (const auto* fi = ast::dyn_cast<ast::ForInStmt>(stmt)) {
            if (fi->body() != nullptr && contains(fi->body()->span(), offset_)) {
                if (const auto* vars = analysis_.for_in_of(*fi)) {
                    add(vars->var);
                    if (fi->value_name()) {
                        add(vars->value_var);
                    }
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

    void pattern_vars(const ast::Pattern* pattern) {
        if (const auto* np = ast::dyn_cast<ast::NamePattern>(pattern)) {
            add(analysis_.pattern_var_of(*np));
        } else if (const auto* cp = ast::dyn_cast<ast::CasePattern>(pattern)) {
            for (const ast::Pattern* arg : cp->args()) {
                pattern_vars(arg);
            }
        }
    }

    void expr(const ast::Expr* expr) {
        if (expr == nullptr || !contains(expr->span(), offset_)) {
            return;
        }
        if (const auto* le = ast::dyn_cast<ast::LambdaExpr>(expr)) {
            if (const auto* info = analysis_.lambda_of(*le)) {
                for (const sema::Variable* param : info->params) {
                    add(param);
                }
            }
            this->expr(le->body_expr());
            stmt(le->body_block());
            return;
        }
        if (const auto* mx = ast::dyn_cast<ast::MatchExpr>(expr)) {
            this->expr(mx->subject());
            for (const ast::MatchArm& arm : mx->arms()) {
                if (contains(arm.span, offset_)) {
                    pattern_vars(arm.pattern);
                    this->expr(arm.value);
                    stmt(arm.block);
                }
            }
            return;
        }
        for_each_child(
            expr, [this](const ast::Expr* child) { this->expr(child); },
            [this](const ast::Stmt* child) { this->stmt(child); });
    }

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const sema::Analysis& analysis_;
    std::uint32_t offset_;
    std::vector<const sema::Variable*> vars_;
    const sema::Function* function_ = nullptr;
};

// --- 候補を作る -----------------------------------------------------------------------------

class Completer {
public:
    Completer(const driver::ProgramAnalysis& program, source::FileId file)
        : analysis_(*program.analysis) {
        for (std::size_t i = 0; i < program.modules.size(); ++i) {
            const sema::ModuleInput& input = program.modules.at(i);
            if (input.file != nullptr && input.file->file == file) {
                module_ = static_cast<std::uint32_t>(i);
                input_ = &input;
            }
        }
    }

    [[nodiscard]] const ast::File* file() const {
        return input_ != nullptr ? input_->file : nullptr;
    }

    // `.` の後。dot は `.` の位置。
    std::vector<CompletionItem> members(std::string_view text, std::uint32_t dot) {
        Items items;
        if (file() == nullptr) {
            return items.take();
        }
        std::uint32_t end = dot;
        const bool optional_chain = end > 0 && text.at(end - 1) == '?';
        if (optional_chain) {
            --end;
        }
        while (end > 0 && is_space(text.at(end - 1))) {
            --end;
        }
        // import したモジュールの別名（`math.`、`vec.`）
        const std::uint32_t word = name_start(text, end);
        if (word < end && (word == 0 || text.at(word - 1) != '.') &&
            module_members(text.substr(word, end - word), items)) {
            return items.take();
        }
        EndFinder finder{end};
        for (const ast::Decl* decl : file()->decls) {
            finder.decl(decl);
        }
        const ast::Expr* object = finder.found();
        if (object == nullptr) {
            return items.take();
        }
        // 型の名前なら static メンバか enum のケース
        if (const auto* ne = ast::dyn_cast<ast::NameExpr>(object)) {
            if (const auto symbol = analysis_.symbol_of(*ne)) {
                if (const auto* const* st = std::get_if<const sema::Struct*>(&*symbol)) {
                    static_members(**st, items);
                    return items.take();
                }
                if (const auto* const* e = std::get_if<const sema::Enum*>(&*symbol)) {
                    for (const auto& c : (*e)->cases()) {
                        items.add(c->name(), CompletionKind::EnumMember);
                    }
                    return items.take();
                }
            }
        }
        auto type = analysis_.type_of(*object);
        if (!type) {
            return items.take();
        }
        if (type->is_optional() && optional_chain) {
            type = type->element();
        }
        value_members(*type, items);
        return items.take();
    }

    // 名前の補完。
    std::vector<CompletionItem> names(std::uint32_t offset) {
        Items items;
        if (file() == nullptr) {
            return items.take();
        }
        ScopeWalker scope{analysis_, offset};
        for (const ast::Decl* decl : file()->decls) {
            scope.decl(decl);
        }
        const auto& vars = scope.variables();
        for (const sema::Variable* v : std::views::reverse(vars)) {
            items.add(v->name().name, CompletionKind::Variable, type_name(v->type()));
        }
        if (const sema::Function* fn = scope.function(); fn != nullptr && fn->owner() != nullptr) {
            if (fn->has_this()) {
                instance_members(*fn->owner(), fn->owner()->type(), items);
            }
            static_members(*fn->owner(), items);
        }
        for (const auto& fn : analysis_.functions()) {
            if (fn->module() == module_ && !fn->is_duplicate()) {
                items.add_function(*fn, false);
            }
        }
        for (const auto& st : analysis_.structs()) {
            if (st->module() == module_) {
                items.add_struct(*st);
            }
        }
        for (const auto& e : analysis_.enums()) {
            if (e->module() == module_) {
                items.add_enum(*e);
            }
        }
        imports(items);
        items.add("println", CompletionKind::Function, "void println(x)");
        items.add("print", CompletionKind::Function, "void print(x)");
        for (const std::string_view name : kBuiltinTypes) {
            items.add(name, CompletionKind::Struct);
        }
        for (const std::string_view keyword : kKeywords) {
            items.add(keyword, CompletionKind::Keyword);
        }
        return items.take();
    }

private:
    // file の i 番目の import の行き先のモジュール。
    std::optional<std::uint32_t> import_target(std::size_t i) const {
        if (input_ != nullptr && i < input_->imports.size()) {
            if (const auto module = input_->imports.at(i).module) {
                return module;
            }
        }
        const ast::ImportDecl& decl = file()->imports.subspan(i, 1).front();
        for (std::uint32_t m = 0; m < analysis_.module_count(); ++m) {
            const auto& path = analysis_.module_path(m);
            if (path.size() == decl.path.size() &&
                std::ranges::equal(path, decl.path, {}, {}, &ast::Identifier::name)) {
                return m;
            }
        }
        return std::nullopt;
    }

    static bool is_std_import(const ast::ImportDecl& decl) {
        return decl.path.size() == 2 && decl.path.front().name == "std";
    }

    void imports(Items& items) {
        const auto imports = file()->imports;
        for (std::size_t i = 0; i < imports.size(); ++i) {
            const ast::ImportDecl& decl = imports.subspan(i, 1).front();
            if (decl.path.empty()) {
                continue;
            }
            if (!decl.has_names) {
                items.add(decl.path.back().name, CompletionKind::Module);
                continue;
            }
            const auto module = import_target(i);
            for (const ast::Identifier& name : decl.names) {
                if (module) {
                    add_public(*module, name.name, items);
                } else {
                    items.add(name.name, CompletionKind::Variable);
                }
            }
        }
    }

    // モジュール module の公開された name を足す。
    void add_public(std::uint32_t module, std::string_view name, Items& items) const {
        for (const auto& fn : analysis_.functions()) {
            if (fn->module() == module && fn->is_public() && fn->name() == name) {
                items.add_function(*fn, false);
                return;
            }
        }
        for (const auto& st : analysis_.structs()) {
            if (st->module() == module && st->is_public() && st->name() == name) {
                items.add_struct(*st);
                return;
            }
        }
        for (const auto& e : analysis_.enums()) {
            if (e->module() == module && e->is_public() && e->name() == name) {
                items.add_enum(*e);
                return;
            }
        }
    }

    // alias が import したモジュールの別名なら、その名前を足して true。
    bool module_members(std::string_view alias, Items& items) const {
        const auto imports = file()->imports;
        for (std::size_t i = 0; i < imports.size(); ++i) {
            const ast::ImportDecl& decl = imports.subspan(i, 1).front();
            if (decl.has_names || decl.path.empty() || decl.path.back().name != alias) {
                continue;
            }
            if (is_std_import(decl) && !sema::is_source_module(alias)) {
                for (const sema::NativeFunction& fn : sema::native_functions()) {
                    if (fn.module == alias) {
                        items.add(fn.name, CompletionKind::Function, native_detail(fn));
                    }
                }
                if (alias == "thread") {
                    items.add("scope", CompletionKind::Function);
                    items.add("Scope", CompletionKind::Struct);
                    items.add("Handle", CompletionKind::Struct);
                } else if (alias == "json") {
                    items.add("Value", CompletionKind::Struct);
                }
                return true;
            }
            const auto module = import_target(i);
            if (!module) {
                return true;
            }
            for (const auto& fn : analysis_.functions()) {
                if (fn->module() == *module && fn->is_public() && !fn->is_duplicate()) {
                    items.add_function(*fn, false);
                }
            }
            for (const auto& st : analysis_.structs()) {
                if (st->module() == *module && st->is_public()) {
                    items.add_struct(*st);
                }
            }
            for (const auto& e : analysis_.enums()) {
                if (e->module() == *module && e->is_public()) {
                    items.add_enum(*e);
                }
            }
            return true;
        }
        return false;
    }

    static bool is_plain_method(const sema::Function& fn) {
        return !fn.is_constructor() && !fn.is_destructor() && !fn.op();
    }

    // receiver（st の値の型）から使えるフィールドとメソッド。基底 class のものも。
    void instance_members(const sema::Struct& st, sema::Type receiver, Items& items) const {
        for (const sema::Struct* s = &st; s != nullptr; s = s->base()) {
            for (const sema::Field* field : s->fields()) {
                items.add(field->name(), CompletionKind::Field,
                          type_name(analysis_.member_type(field->type(), receiver)));
            }
            for (const auto& method : s->methods()) {
                if (!method->is_static() && is_plain_method(*method)) {
                    items.add_function(*method, true);
                }
            }
            for (const sema::Struct* iface : s->interfaces()) {
                interface_members(*iface, items);
            }
        }
    }

    void interface_members(const sema::Struct& iface, Items& items) const {
        for (const auto& method : iface.methods()) {
            if (!method->is_static() && is_plain_method(*method)) {
                items.add_function(*method, true);
            }
        }
        for (const sema::Struct* base : iface.interfaces()) {
            interface_members(*base, items);
        }
    }

    static void static_members(const sema::Struct& st, Items& items) {
        for (const sema::Struct* s = &st; s != nullptr; s = s->base()) {
            for (const sema::Field* field : s->static_fields()) {
                items.add(field->name(), CompletionKind::Field, type_name(field->type()));
            }
            for (const auto& method : s->methods()) {
                if (method->is_static() && is_plain_method(*method)) {
                    items.add_function(*method, true);
                }
            }
        }
    }

    void value_members(sema::Type type, Items& items) const {
        if (const sema::Struct* st = type.as_struct()) {
            instance_members(*st, type, items);
        }
        if (type.is_tuple()) {
            std::size_t i = 0;
            for (const sema::Type element : type.elements()) {
                items.add(std::to_string(i++), CompletionKind::Field, type_name(element));
            }
        }
        for (const sema::BuiltinMemberName& member : sema::builtin_member_names(type)) {
            items.add(member.name,
                      member.is_method ? CompletionKind::Method : CompletionKind::Property);
        }
        const std::string_view name = type.name();
        for (const sema::NativeFunction& fn : sema::native_functions()) {
            if (fn.module.empty() && fn.receiver == name) {
                items.add(fn.name, CompletionKind::Method, native_detail(fn));
            }
        }
    }

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const sema::Analysis& analysis_;
    std::uint32_t module_ = 0;
    const sema::ModuleInput* input_ = nullptr;
};

} // namespace

std::vector<CompletionItem> complete(const driver::ProgramAnalysis& program, source::FileId file,
                                     std::string_view text, std::uint32_t offset) {
    if (!program.analysis) {
        return {};
    }
    offset = std::min(offset, static_cast<std::uint32_t>(text.size()));
    Completer completer{program, file};
    const std::uint32_t start = name_start(text, offset);
    // `0..10` の `..` の後は名前の補完
    if (start > 0 && text.at(start - 1) == '.' && (start < 2 || text.at(start - 2) != '.')) {
        return completer.members(text, start - 1);
    }
    return completer.names(offset);
}

} // namespace kirx::lsp
