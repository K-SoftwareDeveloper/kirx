#include "ast/dump.hpp"

#include "lexer/literal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <span>
#include <string_view>
#include <utility>

namespace kirx::ast {

namespace {

constexpr std::string_view kOmitted = "_";

class Dumper {
public:
    std::string take() { return std::move(out_); }

    void file(const File& f) {
        out_ += "(file";
        indented([&] {
            for (const ImportDecl& import : f.imports) {
                newline();
                out_ += "(import ";
                bool first = true;
                for (const Identifier& part : import.path) {
                    out_ += first ? "" : ".";
                    out_ += part.name;
                    first = false;
                }
                if (import.has_names) {
                    out_ += " {";
                    first = true;
                    for (const Identifier& name : import.names) {
                        out_ += first ? "" : " ";
                        out_ += name.name;
                        first = false;
                    }
                    out_ += '}';
                }
                out_ += ')';
            }
            for (const CppInclude& include : f.cpp_includes) {
                newline();
                out_ += std::format("(import-cpp \"{}\")", include.header);
            }
            for (const Decl* d : f.decls) {
                newline();
                if (const ExternCpp* info = d->extern_cpp()) {
                    out_ += std::format("extern-cpp \"{}\" ", info->ns);
                    if (!info->specialization.empty()) {
                        out_ += std::format("\"{}\" ", info->specialization);
                    }
                }
                if (d->is_public()) {
                    out_ += "public ";
                }
                decl(*d);
            }
        });
        out_ += ')';
    }

    void decl(const Decl& d) {
        if (const auto* st = dyn_cast<StructDecl>(&d)) {
            struct_decl(*st);
            return;
        }
        if (const auto* en = dyn_cast<EnumDecl>(&d)) {
            enum_decl(*en);
            return;
        }
        function(*cast<FunctionDecl>(&d));
    }

    void enum_decl(const EnumDecl& en) {
        out_ += "(enum ";
        out_ += en.name().name;
        indented([&] {
            for (const EnumCaseDecl& c : en.cases()) {
                newline();
                out_ += "(case ";
                out_ += c.name.name;
                for (const EnumFieldDecl& f : c.fields) {
                    out_ += " (";
                    type(*f.type);
                    if (!f.name.name.empty()) {
                        out_ += ' ';
                        out_ += f.name.name;
                    }
                    out_ += ')';
                }
                out_ += ')';
            }
        });
        out_ += ')';
    }

    void struct_decl(const StructDecl& st) {
        if (st.is_interface()) {
            out_ += "(interface ";
        } else if (st.is_class()) {
            out_ += st.is_shared() ? "(shared class " : "(class ";
        } else {
            out_ += st.is_unique() ? "(unique struct " : "(struct ";
        }
        out_ += st.name().name;
        type_params(st.type_params());
        std::string_view separator = " : ";
        for (const Identifier& base : st.bases()) {
            out_ += separator;
            out_ += base.name;
            separator = " ";
        }
        indented([&] {
            for (const FieldDecl& f : st.fields()) {
                newline();
                out_ += f.is_static ? "(static-field " : "(field ";
                access(f.access);
                if (f.is_weak) {
                    out_ += "weak ";
                }
                if (f.is_const) {
                    out_ += "const ";
                }
                type(*f.type);
                out_ += ' ';
                out_ += f.name.name;
                if (f.default_value != nullptr) {
                    out_ += ' ';
                    expr(*f.default_value);
                }
                out_ += ')';
            }
            for (const FunctionDecl* m : st.methods()) {
                newline();
                function(*m);
            }
        });
        out_ += ')';
    }

    void access(Access a) {
        switch (a) {
            case Access::Default:
                return;
            case Access::Public:
                out_ += "public ";
                return;
            case Access::Private:
                out_ += "private ";
                return;
            case Access::Protected:
                out_ += "protected ";
                return;
        }
    }

    void function(const FunctionDecl& fn_ref) {
        const FunctionDecl* fn = &fn_ref;
        switch (fn->function_kind()) {
            case FunctionKind::Normal:
                out_ += "(fn ";
                break;
            case FunctionKind::Constructor:
                out_ += "(constructor ";
                break;
            case FunctionKind::Destructor:
                out_ += "(destructor ";
                break;
        }
        access(fn->access());
        if (fn->is_virtual()) {
            out_ += "virtual ";
        }
        if (fn->is_override()) {
            out_ += "override ";
        }
        if (fn->is_static()) {
            out_ += "static ";
        }
        if (fn->is_unsafe()) {
            out_ += "unsafe ";
        }
        if (fn->is_constant()) {
            out_ += "const ";
        }
        type(*fn->return_type());
        out_ += ' ';
        out_ += fn->name().name;
        type_params(fn->type_params());
        out_ += " (";
        bool first = true;
        for (const Param& p : fn->params()) {
            if (!first) {
                out_ += ' ';
            }
            first = false;
            out_ += '(';
            if (p.is_ref) {
                out_ += "ref ";
            }
            if (p.is_const_ref) {
                out_ += "const ref ";
            }
            if (p.is_escaping) {
                out_ += "escaping ";
            }
            type(*p.type);
            out_ += ' ';
            out_ += p.name.name;
            if (p.default_value != nullptr) {
                out_ += " = ";
                expr(*p.default_value);
            }
            out_ += ')';
        }
        out_ += ')';
        if (fn->is_const()) {
            out_ += " const";
        }
        if (fn->body() != nullptr) {
            child_stmt(fn->body());
        }
        out_ += ')';
    }

    void stmt(const Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block: {
                out_ += "(block";
                indented([&] {
                    for (const Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                        newline();
                        stmt(*child);
                    }
                });
                out_ += ')';
                return;
            }
            case StmtKind::Expr:
                out_ += "(expr ";
                expr(*cast<ExprStmt>(&s)->expr());
                out_ += ')';
                return;
            case StmtKind::VarDecl: {
                const auto& v = *cast<VarDeclStmt>(&s);
                out_ += v.is_const() ? "(const " : "(var ";
                type(*v.type());
                out_ += ' ';
                out_ += v.name().name;
                if (v.init() != nullptr) {
                    out_ += ' ';
                    expr(*v.init());
                }
                out_ += ')';
                return;
            }
            case StmtKind::If: {
                const auto& i = *cast<IfStmt>(&s);
                out_ += "(if ";
                if (const VarDeclStmt* b = i.binding()) {
                    out_ += "(let ";
                    type(*b->type());
                    out_ += ' ';
                    out_ += b->name().name;
                    out_ += ' ';
                    expr(*i.cond());
                    out_ += ')';
                } else {
                    expr(*i.cond());
                }
                child_stmt(i.then_branch());
                child_stmt(i.else_branch());
                out_ += ')';
                return;
            }
            case StmtKind::While: {
                const auto& w = *cast<WhileStmt>(&s);
                out_ += "(while ";
                expr(*w.cond());
                child_stmt(w.body());
                out_ += ')';
                return;
            }
            case StmtKind::For: {
                const auto& f = *cast<ForStmt>(&s);
                out_ += "(for";
                child_stmt(f.init());
                indented([&] {
                    newline();
                    optional_expr(f.cond());
                    newline();
                    optional_expr(f.step());
                });
                child_stmt(f.body());
                out_ += ')';
                return;
            }
            case StmtKind::ForIn: {
                const auto& f = *cast<ForInStmt>(&s);
                out_ += "(for-in ";
                type(*f.type());
                out_ += ' ';
                if (f.value_name()) {
                    out_ += std::format("({} {})", f.name().name, f.value_name()->name);
                } else {
                    out_ += f.name().name;
                }
                out_ += ' ';
                if (f.range_end() != nullptr) {
                    out_ += "(.. ";
                    expr(*f.iterable());
                    out_ += ' ';
                    expr(*f.range_end());
                    out_ += ')';
                } else {
                    expr(*f.iterable());
                }
                child_stmt(f.body());
                out_ += ')';
                return;
            }
            case StmtKind::Return: {
                const auto& r = *cast<ReturnStmt>(&s);
                out_ += "(return";
                if (r.value() != nullptr) {
                    out_ += ' ';
                    expr(*r.value());
                }
                out_ += ')';
                return;
            }
            case StmtKind::Break:
                out_ += "(break)";
                return;
            case StmtKind::Continue:
                out_ += "(continue)";
                return;
            case StmtKind::Defer:
                out_ += "(defer";
                child_stmt(cast<DeferStmt>(&s)->body());
                out_ += ')';
                return;
            case StmtKind::Unsafe:
                out_ += "(unsafe";
                child_stmt(cast<UnsafeStmt>(&s)->body());
                out_ += ')';
                return;
        }
        std::abort();
    }

    void expr(const Expr& e) {
        switch (e.kind()) {
            case ExprKind::IntegerLiteral: {
                const auto& lit = *cast<IntegerLiteralExpr>(&e);
                out_ += std::format("{}", lit.value());
                out_ += lexer::numeric_suffix_spelling(lit.suffix());
                return;
            }
            case ExprKind::FloatLiteral: {
                const auto& lit = *cast<FloatLiteralExpr>(&e);
                const std::string text = std::format("{}", lit.value());
                out_ += text;
                // 整数と見分けられるように、`1` は `1.0` と書く
                if (text.find_first_of(".eEn") == std::string::npos) {
                    out_ += ".0";
                }
                out_ += lexer::numeric_suffix_spelling(lit.suffix());
                return;
            }
            case ExprKind::BoolLiteral:
                out_ += cast<BoolLiteralExpr>(&e)->value() ? "true" : "false";
                return;
            case ExprKind::NullLiteral:
                out_ += "null";
                return;
            case ExprKind::StringLiteral:
                string_literal(cast<StringLiteralExpr>(&e)->value());
                return;
            case ExprKind::CharLiteral:
                out_ += std::format("(char U+{:04X})",
                                    static_cast<std::uint32_t>(cast<CharLiteralExpr>(&e)->value()));
                return;
            case ExprKind::Name:
                out_ += cast<NameExpr>(&e)->name().name;
                type_args(cast<NameExpr>(&e)->type_args());
                return;
            case ExprKind::Member: {
                const auto& m = *cast<MemberExpr>(&e);
                out_ += m.is_optional() ? "(?. " : "(. ";
                expr(*m.object());
                out_ += ' ';
                out_ += m.member().name;
                out_ += ')';
                return;
            }
            case ExprKind::This:
                out_ += "this";
                return;
            case ExprKind::Super:
                out_ += "super";
                return;
            case ExprKind::InterpolatedString: {
                const auto& str = *cast<InterpolatedStringExpr>(&e);
                out_ += "(interp ";
                string_literal(str.texts().front());
                std::size_t i = 1;
                for (const Interpolation& hole : str.holes()) {
                    out_ += ' ';
                    if (hole.spec.empty()) {
                        expr(*hole.value);
                    } else {
                        out_ += "(fmt ";
                        expr(*hole.value);
                        out_ += ' ';
                        string_literal(hole.spec);
                        out_ += ')';
                    }
                    out_ += ' ';
                    string_literal(str.texts().subspan(i, 1).front());
                    ++i;
                }
                out_ += ')';
                return;
            }
            case ExprKind::ListLiteral: {
                out_ += "(list";
                for (const Expr* element : cast<ListLiteralExpr>(&e)->elements()) {
                    out_ += ' ';
                    expr(*element);
                }
                out_ += ')';
                return;
            }
            case ExprKind::TupleLiteral: {
                out_ += "(tuple";
                for (const Expr* element : cast<TupleLiteralExpr>(&e)->elements()) {
                    out_ += ' ';
                    expr(*element);
                }
                out_ += ')';
                return;
            }
            case ExprKind::MapLiteral: {
                out_ += "(map";
                for (const MapEntry& entry : cast<MapLiteralExpr>(&e)->entries()) {
                    out_ += " (";
                    expr(*entry.key);
                    out_ += ' ';
                    expr(*entry.value);
                    out_ += ')';
                }
                out_ += ')';
                return;
            }
            case ExprKind::Index: {
                const auto* index = cast<IndexExpr>(&e);
                out_ += "([] ";
                expr(*index->object());
                out_ += ' ';
                expr(*index->index());
                out_ += ')';
                return;
            }
            case ExprKind::Ref:
                out_ += "(ref ";
                expr(*cast<RefExpr>(&e)->inner());
                out_ += ')';
                return;
            case ExprKind::Try:
                out_ += "(? ";
                expr(*cast<TryExpr>(&e)->operand());
                out_ += ')';
                return;
            case ExprKind::StructLiteral: {
                const auto& lit = *cast<StructLiteralExpr>(&e);
                out_ += "(new ";
                out_ += lit.type_name().name;
                type_args(lit.type_args());
                for (const FieldInit& init : lit.inits()) {
                    out_ += ' ';
                    if (!init.name.name.empty()) {
                        out_ += init.name.name;
                        out_ += ": ";
                    }
                    expr(*init.value);
                }
                out_ += ')';
                return;
            }
            case ExprKind::Paren:
                out_ += "(paren ";
                expr(*cast<ParenExpr>(&e)->inner());
                out_ += ')';
                return;
            case ExprKind::Unary: {
                const auto& u = *cast<UnaryExpr>(&e);
                out_ += '(';
                if (u.op() == UnaryOp::PreInc || u.op() == UnaryOp::PreDec) {
                    out_ += "pre";
                } else if (is_postfix(u.op())) {
                    out_ += "post";
                }
                out_ += op_spelling(u.op());
                out_ += ' ';
                expr(*u.operand());
                out_ += ')';
                return;
            }
            case ExprKind::Binary: {
                const auto& b = *cast<BinaryExpr>(&e);
                out_ += '(';
                out_ += op_spelling(b.op());
                out_ += ' ';
                expr(*b.lhs());
                out_ += ' ';
                expr(*b.rhs());
                out_ += ')';
                return;
            }
            case ExprKind::Assign: {
                const auto& a = *cast<AssignExpr>(&e);
                out_ += '(';
                out_ += op_spelling(a.op());
                out_ += ' ';
                expr(*a.target());
                out_ += ' ';
                expr(*a.value());
                out_ += ')';
                return;
            }
            case ExprKind::Call: {
                const auto& c = *cast<CallExpr>(&e);
                out_ += "(call ";
                expr(*c.callee());
                std::size_t i = 0;
                for (const Expr* arg : c.args()) {
                    out_ += ' ';
                    if (const Identifier* name = c.arg_name(i)) {
                        out_ += name->name;
                        out_ += ": ";
                    }
                    expr(*arg);
                    ++i;
                }
                out_ += ')';
                return;
            }
            case ExprKind::Match: {
                const auto& m = *cast<MatchExpr>(&e);
                out_ += "(match ";
                expr(*m.subject());
                indented([&] {
                    for (const MatchArm& arm : m.arms()) {
                        newline();
                        out_ += "(arm ";
                        pattern(*arm.pattern);
                        if (arm.value != nullptr) {
                            out_ += ' ';
                            expr(*arm.value);
                        } else {
                            child_stmt(arm.block);
                        }
                        out_ += ')';
                    }
                });
                out_ += ')';
                return;
            }
            case ExprKind::Lambda: {
                const auto& l = *cast<LambdaExpr>(&e);
                out_ += "(lambda";
                if (!l.captures().empty()) {
                    out_ += " [";
                    bool first = true;
                    for (const LambdaCapture& c : l.captures()) {
                        out_ += first ? "ref " : ", ref ";
                        out_ += c.name.name;
                        first = false;
                    }
                    out_ += ']';
                }
                out_ += " (";
                bool first = true;
                for (const LambdaParam& p : l.params()) {
                    out_ += first ? "" : " ";
                    first = false;
                    out_ += '(';
                    if (p.type != nullptr) {
                        type(*p.type);
                        out_ += ' ';
                    }
                    out_ += p.name.name;
                    out_ += ')';
                }
                out_ += ')';
                if (l.body_expr() != nullptr) {
                    out_ += ' ';
                    expr(*l.body_expr());
                } else {
                    child_stmt(l.body_block());
                }
                out_ += ')';
                return;
            }
            case ExprKind::Error:
                out_ += "<error>";
                return;
        }
        std::abort();
    }

    void pattern(const Pattern& p) {
        switch (p.kind()) {
            case PatternKind::Wildcard:
                out_ += '_';
                return;
            case PatternKind::Name:
                out_ += cast<NamePattern>(&p)->name().name;
                return;
            case PatternKind::Literal:
                expr(*cast<LiteralPattern>(&p)->value());
                return;
            case PatternKind::Case: {
                const auto& c = *cast<CasePattern>(&p);
                out_ += "(case ";
                if (c.enum_name()) {
                    out_ += c.enum_name()->name;
                    out_ += '.';
                }
                out_ += c.name().name;
                if (c.has_parens()) {
                    out_ += " (";
                    bool first = true;
                    for (const Pattern* arg : c.args()) {
                        if (!first) {
                            out_ += ' ';
                        }
                        first = false;
                        pattern(*arg);
                    }
                    out_ += ')';
                }
                out_ += ')';
                return;
            }
            case PatternKind::Error:
                out_ += "<error>";
                return;
        }
        std::abort();
    }

    // `<T, U: Comparable + Drawable>`（なければ何も書かない）。
    void type_params(std::span<const TypeParam> params) {
        if (params.empty()) {
            return;
        }
        out_ += '<';
        bool first = true;
        for (const TypeParam& p : params) {
            if (!first) {
                out_ += ", ";
            }
            first = false;
            out_ += p.name.name;
            std::string_view separator = ": ";
            for (const Identifier& c : p.constraints) {
                out_ += separator;
                out_ += c.name;
                separator = " + ";
            }
        }
        out_ += '>';
    }

    // `<int, string>`（なければ何も書かない）。
    void type_args(std::span<TypeExpr* const> args) {
        if (args.empty()) {
            return;
        }
        out_ += '<';
        bool first = true;
        for (const TypeExpr* arg : args) {
            if (!first) {
                out_ += ", ";
            }
            first = false;
            type(*arg);
        }
        out_ += '>';
    }

    void type(const TypeExpr& t) {
        switch (t.kind()) {
            case TypeExprKind::Named:
                out_ += cast<NamedTypeExpr>(&t)->name().name;
                return;
            case TypeExprKind::Generic: {
                const auto* g = cast<GenericTypeExpr>(&t);
                out_ += g->name().name;
                out_ += '<';
                bool first = true;
                for (const TypeExpr* arg : g->args()) {
                    if (!first) {
                        out_ += ", ";
                    }
                    first = false;
                    type(*arg);
                }
                out_ += '>';
                return;
            }
            case TypeExprKind::Auto:
                out_ += "auto";
                return;
            case TypeExprKind::Optional:
                type(*cast<OptionalTypeExpr>(&t)->inner());
                out_ += '?';
                return;
            case TypeExprKind::Function: {
                const auto* f = cast<FunctionTypeExpr>(&t);
                out_ += f->is_extern() ? "extern fn(" : "fn(";
                bool first = true;
                for (const TypeExpr* param : f->params()) {
                    if (!first) {
                        out_ += ", ";
                    }
                    first = false;
                    type(*param);
                }
                out_ += ')';
                if (f->return_type() != nullptr) {
                    out_ += " -> ";
                    type(*f->return_type());
                }
                return;
            }
            case TypeExprKind::Tuple: {
                out_ += '(';
                bool first = true;
                for (const TypeExpr* element : cast<TupleTypeExpr>(&t)->elements()) {
                    if (!first) {
                        out_ += ", ";
                    }
                    first = false;
                    type(*element);
                }
                out_ += ')';
                return;
            }
            case TypeExprKind::Array: {
                const auto* a = cast<ArrayTypeExpr>(&t);
                type(*a->element());
                out_ += std::format("[{}]", a->size());
                return;
            }
            case TypeExprKind::Pointer: {
                const auto* p = cast<PointerTypeExpr>(&t);
                out_ += p->is_const() ? "*const " : "*";
                type(*p->pointee());
                return;
            }
            case TypeExprKind::Error:
                out_ += "<error>";
                return;
        }
        std::abort();
    }

private:
    void newline() {
        out_ += '\n';
        out_.append(indent_ * 2, ' ');
    }

    template <typename F>
    void indented(F&& body) {
        ++indent_;
        std::forward<F>(body)();
        --indent_;
    }

    // 子の文を 1 段下げた次の行に書く。nullptr なら `_`。
    void child_stmt(const Stmt* s) {
        indented([&] {
            newline();
            if (s == nullptr) {
                out_ += kOmitted;
            } else {
                stmt(*s);
            }
        });
    }

    void optional_expr(const Expr* e) {
        if (e == nullptr) {
            out_ += kOmitted;
        } else {
            expr(*e);
        }
    }

    // value を `"..."` の形で書く。表示できない文字はエスケープする。
    void string_literal(std::string_view value) {
        out_ += '"';
        for (const char c : value) {
            switch (c) {
                case '"':
                    out_ += "\\\"";
                    break;
                case '\\':
                    out_ += "\\\\";
                    break;
                case '\n':
                    out_ += "\\n";
                    break;
                case '\r':
                    out_ += "\\r";
                    break;
                case '\t':
                    out_ += "\\t";
                    break;
                case '\0':
                    out_ += "\\0";
                    break;
                default: {
                    const auto byte = static_cast<unsigned char>(c);
                    if (byte < 0x20 || byte == 0x7F) {
                        out_ += std::format("\\u{{{:X}}}", byte);
                    } else {
                        out_ += c; // UTF-8 の多バイト文字はそのまま
                    }
                    break;
                }
            }
        }
        out_ += '"';
    }

    std::string out_;
    std::size_t indent_ = 0;
};

} // namespace

std::string dump(const File& file) {
    Dumper d;
    d.file(file);
    return d.take();
}

std::string dump(const Decl& decl) {
    Dumper d;
    d.decl(decl);
    return d.take();
}

std::string dump(const Stmt& stmt) {
    Dumper d;
    d.stmt(stmt);
    return d.take();
}

std::string dump(const Expr& expr) {
    Dumper d;
    d.expr(expr);
    return d.take();
}

std::string dump(const TypeExpr& type) {
    Dumper d;
    d.type(type);
    return d.take();
}

} // namespace kirx::ast
