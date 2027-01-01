#include "lsp/completion.hpp"

#include "ast/ast.hpp"
#include "ast/modern.hpp"
#include "driver/compile.hpp"
#include "sema/sema.hpp"
#include "sema/stdlib.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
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

constexpr std::array<std::string_view, 42> kKeywords{
    "auto", "break", "class", "const", "continue", "defer", "else", "enum",
    "escaping", "extern", "false", "fn", "for", "if", "import", "in",
    "interface", "match", "null", "override", "private", "protected", "public", "ref",
    "return", "shared", "static", "struct", "super", "this", "true", "unique",
    "unsafe", "virtual", "weak", "while", "pub", "impl", "init", "drop", "part", "as",
};

constexpr std::array<std::string_view, 27> kBuiltinTypes{
    "void", "bool", "char", "string", "int", "uint", "float", "double", "i8",
    "i16", "i32", "i64", "isize", "u8", "u16", "u32", "u64", "usize",
    "f32", "f64", "List", "Map", "Set", "Result", "Mutex", "Atomic", "Channel",
};

bool is_name_byte(char c) {
    const auto u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
           (u >= '0' && u <= '9') || u == '_' || u >= 0x80;
}

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::uint32_t name_start(std::string_view text, std::uint32_t offset) {
    while (offset > 0 && is_name_byte(text.at(offset - 1))) {
        --offset;
    }
    return offset;
}

std::uint32_t skip_space(std::string_view text, std::uint32_t offset) {
    while (offset > 0 && is_space(text.at(offset - 1))) {
        --offset;
    }
    return offset;
}

bool contains(source::Span span, source::FileId file, std::uint32_t offset) {
    return span.file == file && span.begin <= offset && offset <= span.end;
}

std::string type_name(sema::Type type) {
    return std::string{type.name()};
}

std::string function_detail(const sema::Function& fn) {
    std::string params;
    for (const sema::Variable* param : fn.params()) {
        if (param == nullptr) {
            continue;
        }
        if (!params.empty()) {
            params += ", ";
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

    void add_function(const sema::Function& fn, bool method) {
        const auto kind = fn.decl().is_constant() ? CompletionKind::Constant
                          : method ? CompletionKind::Method : CompletionKind::Function;
        add(fn.name(), kind, function_detail(fn));
    }

    void add_struct(const sema::Struct& st) { add(st.name(), struct_kind(st)); }
    void add_enum(const sema::Enum& e) { add(e.name(), CompletionKind::Enum); }
    std::vector<CompletionItem> take() { return std::move(items_); }

private:
    std::set<std::string, std::less<>> seen_;
    std::vector<CompletionItem> items_;
};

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

// 型本体の範囲外や構成ファイルにある impl も、メソッド自身の位置で判定する。
class ScopeWalker {
public:
    ScopeWalker(const sema::Analysis& analysis, source::FileId file, std::uint32_t offset)
        : analysis_(analysis), file_(file), offset_(offset) {}

    const std::vector<const sema::Variable*>& variables() const { return vars_; }
    const sema::Function* function() const { return function_; }
    const ast::Expr* found() const { return found_; }

    void decl(const ast::Decl* declaration) {
        if (declaration == nullptr) {
            return;
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(declaration)) {
            visit_function(*fn);
        } else if (const auto* sd = ast::dyn_cast<ast::StructDecl>(declaration)) {
            for (const auto& field : sd->fields()) {
                expr(field.default_value);
            }
            for (const auto* method : sd->methods()) {
                if (method != nullptr) {
                    visit_function(*method);
                }
            }
        }
    }

private:
    bool at(source::Span span) const { return contains(span, file_, offset_); }

    void add(const sema::Variable* var) {
        if (var != nullptr) {
            vars_.push_back(var);
        }
    }

    void visit_function(const ast::FunctionDecl& fn) {
        if (!at(fn.span())) {
            return;
        }
        function_ = analysis_.function_of(fn);
        if (function_ != nullptr) {
            for (const auto* param : function_->params()) {
                add(param);
            }
        }
        for (const auto& param : fn.params()) {
            expr(param.default_value);
        }
        stmt(fn.body());
    }

    void stmt(const ast::Stmt* node) {
        if (node == nullptr || !at(node->span())) {
            return;
        }
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(node)) {
            for (const auto* child : block->stmts()) {
                if (child == nullptr || child->span().file != file_ ||
                    child->span().begin > offset_) {
                    continue;
                }
                if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(child);
                    var != nullptr && var->span().end <= offset_) {
                    add(analysis_.variable_of(*var));
                }
                stmt(child);
            }
        } else if (const auto* es = ast::dyn_cast<ast::ExprStmt>(node)) {
            expr(es->expr());
        } else if (const auto* var = ast::dyn_cast<ast::VarDeclStmt>(node)) {
            expr(var->init());
        } else if (const auto* is = ast::dyn_cast<ast::IfStmt>(node)) {
            expr(is->cond());
            if (is->binding() != nullptr && is->then_branch() != nullptr &&
                at(is->then_branch()->span())) {
                const auto* bound = analysis_.variable_of(*is->binding());
                if (bound == nullptr) {
                    if (const auto* binding = analysis_.if_binding_of(*is)) {
                        bound = binding->var;
                    }
                }
                add(bound);
            }
            stmt(is->then_branch());
            stmt(is->else_branch());
        } else if (const auto* ws = ast::dyn_cast<ast::WhileStmt>(node)) {
            expr(ws->cond());
            stmt(ws->body());
        } else if (const auto* fs = ast::dyn_cast<ast::ForStmt>(node)) {
            if (const auto* init = ast::dyn_cast<ast::VarDeclStmt>(fs->init());
                init != nullptr && init->span().end <= offset_) {
                add(analysis_.variable_of(*init));
            }
            stmt(fs->init());
            expr(fs->cond());
            expr(fs->step());
            stmt(fs->body());
        } else if (const auto* fi = ast::dyn_cast<ast::ForInStmt>(node)) {
            if (fi->body() != nullptr && at(fi->body()->span())) {
                if (const auto* vars = analysis_.for_in_of(*fi)) {
                    add(vars->var);
                    if (fi->value_name()) {
                        add(vars->value_var);
                    }
                }
            }
            expr(fi->iterable());
            expr(fi->range_end());
            stmt(fi->body());
        } else if (const auto* rs = ast::dyn_cast<ast::ReturnStmt>(node)) {
            expr(rs->value());
        } else if (const auto* ds = ast::dyn_cast<ast::DeferStmt>(node)) {
            stmt(ds->body());
        } else if (const auto* us = ast::dyn_cast<ast::UnsafeStmt>(node)) {
            stmt(us->body());
        }
    }

    void pattern_vars(const ast::Pattern* pattern) {
        if (const auto* np = ast::dyn_cast<ast::NamePattern>(pattern)) {
            add(analysis_.pattern_var_of(*np));
        } else if (const auto* cp = ast::dyn_cast<ast::CasePattern>(pattern)) {
            for (const auto* arg : cp->args()) {
                pattern_vars(arg);
            }
        }
    }

    void expr(const ast::Expr* node) {
        if (node == nullptr || !at(node->span())) {
            return;
        }
        if (node->span().end == offset_ && !ast::isa<ast::ErrorExpr>(*node) &&
            (found_ == nullptr || node->span().size() <= found_->span().size())) {
            found_ = node;
        }
        if (const auto* le = ast::dyn_cast<ast::LambdaExpr>(node)) {
            if (const auto* info = analysis_.lambda_of(*le)) {
                for (const auto* param : info->params) {
                    add(param);
                }
            }
            expr(le->body_expr());
            stmt(le->body_block());
            return;
        }
        if (const auto* mx = ast::dyn_cast<ast::MatchExpr>(node)) {
            expr(mx->subject());
            for (const auto& arm : mx->arms()) {
                if (at(arm.span)) {
                    pattern_vars(arm.pattern);
                    expr(arm.value);
                    stmt(arm.block);
                }
            }
            return;
        }
        for_each_child(node, [this](const auto* child) { expr(child); },
                       [this](const auto* child) { stmt(child); });
    }

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const sema::Analysis& analysis_;
    source::FileId file_;
    std::uint32_t offset_;
    std::vector<const sema::Variable*> vars_;
    const sema::Function* function_ = nullptr;
    const ast::Expr* found_ = nullptr;
};

class Completer {
public:
    Completer(const driver::ProgramAnalysis& program, source::FileId file)
        : analysis_(*program.analysis), syntax_(program.arena.syntax), file_id_(file) {
        const auto owner = syntax_.owner_file(file);
        for (std::size_t i = 0; i < program.modules.size(); ++i) {
            const auto& input = program.modules.at(i);
            if (input.file != nullptr && input.file->file == owner) {
                module_ = static_cast<std::uint32_t>(i);
                input_ = &input;
                break;
            }
        }
    }

    const ast::File* file() const { return input_ == nullptr ? nullptr : input_->file; }

    ScopeWalker walk(std::uint32_t offset) const {
        ScopeWalker scope{analysis_, file_id_, offset};
        if (file() != nullptr) {
            for (const auto* decl : file()->decls) {
                scope.decl(decl);
            }
        }
        return scope;
    }

    std::vector<CompletionItem> members(std::string_view text, std::uint32_t separator,
                                        bool scoped) {
        Items items;
        if (file() == nullptr) {
            return items.take();
        }
        const auto context = walk(separator);
        current_ = context.function();
        auto end = separator;
        const bool optional = !scoped && end > 0 && text.at(end - 1) == '?';
        if (optional) {
            --end;
        }
        end = skip_space(text, end);
        const auto word = name_start(text, end);
        const auto name = text.substr(word, end - word);
        const auto before = skip_space(text, word);
        const bool after_member = before > 0 && text.at(before - 1) == '.';
        const bool after_scope = before >= 2 && text.substr(before - 2, 2) == "::";
        if (!name.empty() && !after_member && !after_scope && module_members(name, items)) {
            return items.take();
        }
        if (!scoped && after_member && !name.empty()) {
            const auto receiver_end = skip_space(text, before - 1);
            const auto receiver = walk(receiver_end);
            const sema::Struct* owner = nullptr;
            if (const auto* object = receiver.found()) {
                const auto type = analysis_.type_of(*object);
                if (type) {
                    owner = type->as_struct();
                }
            }
            if (owner == nullptr && current_ != nullptr && current_->has_this() &&
                is_leading_dot(text, before - 1)) {
                owner = current_->owner();
            }
            if (owner != nullptr && group_members(*owner, name, items)) {
                return items.take();
            }
        }
        if (!scoped && !optional && is_leading_dot(text, separator) && current_ != nullptr &&
            current_->has_this() && current_->owner() != nullptr) {
            instance_members(*current_->owner(), current_->owner()->type(), items);
            return items.take();
        }
        const auto scope = walk(end);
        const auto* object = scope.found();
        if (object != nullptr) {
            if (const auto* ne = ast::dyn_cast<ast::NameExpr>(object)) {
                if (const auto symbol = analysis_.symbol_of(*ne)) {
                    if (const auto* st = std::get_if<const sema::Struct*>(&*symbol)) {
                        static_members(**st, items);
                        return items.take();
                    }
                    if (const auto* e = std::get_if<const sema::Enum*>(&*symbol)) {
                        enum_members(**e, items);
                        return items.take();
                    }
                }
            }
        }
        if (scoped) {
            std::optional<std::uint32_t> target = module_;
            if (after_scope || after_member) {
                const auto prefix_end = skip_space(text, before - (after_scope ? 2U : 1U));
                const auto prefix = name_start(text, prefix_end);
                target = module_target(text.substr(prefix, prefix_end - prefix));
            }
            if (target) {
                for (const auto& st : analysis_.structs()) {
                    if (st->module() == *target && st->name() == name &&
                        (*target == module_ || st->is_public())) {
                        static_members(*st, items);
                    }
                }
                for (const auto& e : analysis_.enums()) {
                    if (e->module() == *target && e->name() == name &&
                        (*target == module_ || e->is_public())) {
                        enum_members(*e, items);
                    }
                }
            }
            return items.take();
        }
        auto type = object == nullptr ? std::optional<sema::Type>{} : analysis_.type_of(*object);
        if ((!type || type->is_error()) && !after_member && !after_scope) {
            for (const auto* var : std::views::reverse(scope.variables())) {
                if (var->name().name == name) {
                    type = var->type();
                    break;
                }
            }
        }
        if (type) {
            if (type->is_optional() && optional) {
                type = type->element();
            }
            value_members(*type, items);
        }
        return items.take();
    }

    std::vector<CompletionItem> names(std::uint32_t offset) {
        Items items;
        if (file() == nullptr) {
            return items.take();
        }
        const auto scope = walk(offset);
        current_ = scope.function();
        for (const auto* v : std::views::reverse(scope.variables())) {
            if (!v->name().name.starts_with("kirxInitValue")) {
                items.add(v->name().name, CompletionKind::Variable, type_name(v->type()));
            }
        }
        if (current_ != nullptr && current_->owner() != nullptr) {
            if (current_->has_this()) {
                instance_members(*current_->owner(), current_->owner()->type(), items);
            }
            static_members(*current_->owner(), items);
        }
        for (const auto& fn : analysis_.functions()) {
            if (fn->module() == module_ && fn->owner() == nullptr && !fn->is_duplicate() &&
                !generated(*fn)) {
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
        for (const auto name : kBuiltinTypes) {
            items.add(name, CompletionKind::Struct);
        }
        for (const auto keyword : kKeywords) {
            items.add(keyword, CompletionKind::Keyword);
        }
        return items.take();
    }

private:
    static bool is_leading_dot(std::string_view text, std::uint32_t dot) {
        const auto end = skip_space(text, dot);
        if (end == 0) {
            return true;
        }
        const auto c = text.at(end - 1);
        if (std::string_view{"({[;,=!:<>+-*/%&|^~"}.find(c) != std::string_view::npos) {
            return true;
        }
        const auto start = name_start(text, end);
        const auto keyword = text.substr(start, end - start);
        return keyword == "return" || keyword == "if" || keyword == "while" ||
               keyword == "match" || keyword == "in" || keyword == "ref";
    }

    bool generated(const sema::Function& fn) const {
        return syntax_.generated_methods.contains(&fn.decl());
    }

    bool accessible(const sema::Struct& owner, ast::Access access) const {
        if (access == ast::Access::Default || access == ast::Access::Public) {
            return true;
        }
        const auto* caller = current_ == nullptr ? nullptr : current_->owner();
        if (access == ast::Access::Private) {
            return caller == &owner;
        }
        for (const auto* st = caller; st != nullptr; st = st->base()) {
            if (st == &owner) {
                return true;
            }
        }
        return false;
    }

    ast::ModernSyntax::ImportView view(const ast::ImportDecl& decl) const {
        const auto it = syntax_.import_views.find(ast::ModernSyntax::location(decl.span));
        if (it != syntax_.import_views.end()) {
            return it->second;
        }
        return {decl.path.back(), decl.names, decl.has_names};
    }

    std::optional<std::uint32_t> import_target(std::size_t i) const {
        if (input_ != nullptr && i < input_->imports.size()) {
            if (const auto target = input_->imports.at(i).module) {
                return target;
            }
        }
        const auto& decl = file()->imports.subspan(i, 1).front();
        for (std::uint32_t m = 0; m < analysis_.module_count(); ++m) {
            const auto& path = analysis_.module_path(m);
            if (path.size() == decl.path.size() &&
                std::ranges::equal(path, decl.path, {}, {}, &ast::Identifier::name)) {
                return m;
            }
        }
        return std::nullopt;
    }

    std::optional<std::uint32_t> module_target(std::string_view alias) const {
        const auto declarations = file()->imports;
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            const auto& decl = declarations[i];
            if (decl.path.empty() || !syntax_.import_visible(decl, file_id_)) {
                continue;
            }
            const auto visible = view(decl);
            if (!visible.has_names && visible.visible.name == alias) {
                return import_target(i);
            }
        }
        return std::nullopt;
    }

    void imports(Items& items) const {
        const auto declarations = file()->imports;
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            const auto& decl = declarations[i];
            if (decl.path.empty() || !syntax_.import_visible(decl, file_id_)) {
                continue;
            }
            const auto visible = view(decl);
            if (!visible.has_names) {
                items.add(visible.visible.name, CompletionKind::Module);
                continue;
            }
            const auto target = import_target(i);
            for (const auto& name : visible.selected) {
                if (target) {
                    add_public(*target, name.name, items);
                } else {
                    items.add(name.name, CompletionKind::Variable);
                }
            }
        }
    }

    void add_public(std::uint32_t module, std::string_view name, Items& items) const {
        for (const auto& fn : analysis_.functions()) {
            if (fn->module() == module && fn->is_public() && fn->name() == name &&
                fn->owner() == nullptr && !generated(*fn)) {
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

    bool module_members(std::string_view alias, Items& items) const {
        const auto declarations = file()->imports;
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            const auto& decl = declarations[i];
            if (decl.path.empty() || !syntax_.import_visible(decl, file_id_)) {
                continue;
            }
            const auto visible = view(decl);
            if (visible.has_names || visible.visible.name != alias) {
                continue;
            }
            const auto physical = decl.path.back().name;
            if (decl.path.size() == 2 && decl.path.front().name == "std" &&
                !sema::is_source_module(physical)) {
                for (const auto& fn : sema::native_functions()) {
                    if (fn.module == physical) {
                        items.add(fn.name, CompletionKind::Function, std::string{fn.signature});
                    }
                }
                if (physical == "thread") {
                    items.add("scope", CompletionKind::Function);
                    items.add("Scope", CompletionKind::Struct);
                    items.add("Handle", CompletionKind::Struct);
                } else if (physical == "json") {
                    items.add("Value", CompletionKind::Struct);
                }
                return true;
            }
            const auto module = import_target(i);
            if (!module) {
                return true;
            }
            for (const auto& fn : analysis_.functions()) {
                if (fn->module() == *module && fn->owner() == nullptr && fn->is_public() &&
                    !fn->is_duplicate() && !generated(*fn)) {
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

    static void enum_members(const sema::Enum& e, Items& items) {
        for (const auto& c : e.cases()) {
            items.add(c->name(), CompletionKind::EnumMember);
        }
    }

    bool plain(const sema::Function& fn) const {
        return !generated(fn) && !fn.is_constructor() && !fn.is_destructor() && !fn.op();
    }

    // 名前付き impl の内部名を、宣言されたグループとメソッド名に戻す。
    bool group_members(const sema::Struct& st, std::string_view requested, Items& items) const {
        bool found = false;
        for (const auto* owner = &st; owner != nullptr; owner = owner->base()) {
            const auto key = ast::ModernSyntax::location(owner->decl().name().span);
            for (const auto& group : syntax_.groups) {
                if (ast::ModernSyntax::location(group.owner.span) != key ||
                    (!requested.empty() && requested != group.name.name)) {
                    continue;
                }
                const auto prefix = std::format("kirxGroup{}_{}_", group.name.name.size(),
                                                group.name.name);
                for (const auto& method : owner->methods()) {
                    if (!generated(*method) || !method->name().starts_with(prefix) ||
                        !accessible(*owner, method->decl().modifiers().access)) {
                        continue;
                    }
                    found = true;
                    if (requested.empty()) {
                        items.add(group.name.name, CompletionKind::Module);
                    } else {
                        items.add(method->name().substr(prefix.size()), CompletionKind::Method,
                                  function_detail(*method));
                    }
                }
            }
        }
        return found;
    }

    void instance_members(const sema::Struct& st, sema::Type receiver, Items& items) const {
        for (const auto* s = &st; s != nullptr; s = s->base()) {
            for (const auto* field : s->fields()) {
                if (accessible(*s, field->decl().access)) {
                    items.add(field->name(), CompletionKind::Field,
                              type_name(analysis_.member_type(field->type(), receiver)));
                }
            }
            for (const auto& method : s->methods()) {
                if (!method->is_static() && plain(*method) &&
                    accessible(*s, method->decl().modifiers().access)) {
                    items.add_function(*method, true);
                }
            }
            for (const auto* iface : s->interfaces()) {
                interface_members(*iface, items);
            }
        }
        group_members(st, {}, items);
    }

    void interface_members(const sema::Struct& iface, Items& items) const {
        for (const auto& method : iface.methods()) {
            if (!method->is_static() && plain(*method) &&
                accessible(iface, method->decl().modifiers().access)) {
                items.add_function(*method, true);
            }
        }
        for (const auto* base : iface.interfaces()) {
            interface_members(*base, items);
        }
    }

    void static_members(const sema::Struct& st, Items& items) const {
        for (const auto* s = &st; s != nullptr; s = s->base()) {
            for (const auto* field : s->static_fields()) {
                if (accessible(*s, field->decl().access)) {
                    items.add(field->name(), CompletionKind::Field, type_name(field->type()));
                }
            }
            for (const auto& method : s->methods()) {
                if (method->is_static() && plain(*method) &&
                    accessible(*s, method->decl().modifiers().access)) {
                    items.add_function(*method, true);
                }
            }
        }
    }

    void value_members(sema::Type type, Items& items) const {
        if (const auto* st = type.as_struct()) {
            instance_members(*st, type, items);
        }
        if (type.is_tuple()) {
            std::size_t i = 0;
            for (const auto element : type.elements()) {
                items.add(std::to_string(i++), CompletionKind::Field, type_name(element));
            }
        }
        for (const auto& member : sema::builtin_member_names(type)) {
            items.add(member.name,
                      member.is_method ? CompletionKind::Method : CompletionKind::Property);
        }
        for (const auto& fn : sema::native_functions()) {
            if (fn.module.empty() && fn.receiver == type.name()) {
                items.add(fn.name, CompletionKind::Method, std::string{fn.signature});
            }
        }
    }

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const sema::Analysis& analysis_;
    const ast::ModernSyntax& syntax_;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    source::FileId file_id_;
    std::uint32_t module_ = 0;
    const sema::ModuleInput* input_ = nullptr;
    const sema::Function* current_ = nullptr;
};

} // namespace

std::vector<CompletionItem> complete(const driver::ProgramAnalysis& program, source::FileId file,
                                     std::string_view text, std::uint32_t offset) {
    if (!program.analysis) {
        return {};
    }
    offset = std::min(offset, static_cast<std::uint32_t>(text.size()));
    Completer completer{program, file};
    const auto start = name_start(text, offset);
    if (start >= 2 && text.substr(start - 2, 2) == "::") {
        return completer.members(text, start - 2, true);
    }
    if (start > 0 && text.at(start - 1) == '.' && (start < 2 || text.at(start - 2) != '.')) {
        return completer.members(text, start - 1, false);
    }
    return completer.names(offset);
}

} // namespace kirx::lsp
