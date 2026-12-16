#include "kir/dump.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace kirx::kir {

namespace {

constexpr std::string_view kOmitted = "_";

class Dumper {
public:
    std::string take() { return std::move(out_); }

    void module(const Module& m) {
        out_ += "(module";
        indented([&] {
            for (const Struct* st : m.structs()) {
                newline();
                struct_decl(*st);
            }
            for (const Enum* en : m.enums()) {
                newline();
                enum_decl(*en);
            }
            for (const Function* fn : m.functions()) {
                newline();
                function(*fn);
            }
        });
        out_ += ')';
    }

    void enum_decl(const Enum& en) {
        out_ += "(enum ";
        out_ += en.name();
        for (const EnumCase& c : en.cases()) {
            out_ += " (";
            out_ += c.name;
            for (const EnumField& f : c.fields) {
                out_ += ' ';
                out_ += f.type.name();
                if (f.boxed) {
                    out_ += " boxed";
                }
            }
            out_ += ')';
        }
        out_ += ')';
    }

    void struct_decl(const Struct& st) {
        if (st.is_interface()) {
            out_ += "(interface ";
        } else {
            out_ += st.is_class() ? "(class " : "(struct ";
        }
        out_ += st.name();
        indented([&] {
            const auto field = [&](const Field& f) {
                newline();
                out_ += f.is_static() ? "(static-field " : "(field ";
                out_ += f.type().name();
                out_ += ' ';
                out_ += f.name();
                if (f.default_value() != nullptr) {
                    operand(*f.default_value());
                }
                out_ += ')';
            };
            for (const Field* f : st.fields()) {
                field(*f);
            }
            for (const Field* f : st.static_fields()) {
                field(*f);
            }
            for (const Function* m : st.methods()) {
                newline();
                function(*m);
            }
        });
        out_ += ')';
    }

    void function(const Function& fn) {
        if (fn.is_constructor()) {
            out_ += "(constructor ";
        } else if (fn.is_destructor()) {
            out_ += "(destructor ";
        } else {
            out_ += "(fn ";
        }
        if (fn.is_static()) {
            out_ += "static ";
        }
        out_ += fn.return_type().name();
        out_ += ' ';
        out_ += fn.name();
        out_ += " (";
        bool first = true;
        for (const Local* p : fn.params()) {
            if (!first) {
                out_ += ' ';
            }
            first = false;
            out_ += '(';
            if (p->is_ref()) {
                out_ += "ref ";
            }
            if (p->is_const_ref()) {
                out_ += "const ref ";
            }
            out_ += p->type().name();
            out_ += ' ';
            local(*p);
            out_ += ')';
        }
        out_ += ')';
        if (fn.is_const()) {
            out_ += " const";
        }
        if (fn.body() != nullptr) {
            child_stmt(fn.body());
        }
        out_ += ')';
    }

    void stmt(const Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block:
                out_ += "(block";
                indented([&] {
                    for (const Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                        newline();
                        stmt(*child);
                    }
                });
                out_ += ')';
                return;
            case StmtKind::Expr:
                out_ += "(expr ";
                expr(*cast<ExprStmt>(&s)->expr());
                out_ += ')';
                return;
            case StmtKind::Let: {
                const auto& l = *cast<LetStmt>(&s);
                out_ += l.local().is_const() ? "(let const " : "(let ";
                out_ += l.local().type().name();
                out_ += ' ';
                local(l.local());
                if (l.init() != nullptr) {
                    out_ += ' ';
                    expr(*l.init());
                }
                out_ += ')';
                return;
            }
            case StmtKind::If: {
                const auto& i = *cast<IfStmt>(&s);
                out_ += "(if ";
                expr(*i.cond());
                child_stmt(i.then_branch());
                child_stmt(i.else_branch());
                out_ += ')';
                return;
            }
            case StmtKind::Loop: {
                const auto& l = *cast<LoopStmt>(&s);
                out_ += "(loop ";
                optional_expr(l.cond());
                out_ += ' ';
                optional_expr(l.step());
                child_stmt(l.body());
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
        }
        std::abort();
    }

    void expr(const Expr& e) {
        switch (e.kind()) {
            case ExprKind::IntConst: {
                const auto& c = *cast<IntConstExpr>(&e);
                if (c.type().is_signed_integer()) {
                    out_ += std::format("{}", c.signed_value());
                } else {
                    out_ += std::format("{}", c.unsigned_value());
                }
                typed_suffix(e);
                return;
            }
            case ExprKind::FloatConst: {
                const std::string text = std::format("{}", cast<FloatConstExpr>(&e)->value());
                out_ += text;
                if (text.find_first_of(".eEn") == std::string::npos) {
                    out_ += ".0";
                }
                typed_suffix(e);
                return;
            }
            case ExprKind::CharConst:
                out_ += std::format("(char U+{:04X})",
                                    static_cast<std::uint32_t>(cast<CharConstExpr>(&e)->value()));
                return;
            case ExprKind::BoolConst:
                out_ += cast<BoolConstExpr>(&e)->value() ? "true" : "false";
                return;
            case ExprKind::StringConst:
                string_literal(cast<StringConstExpr>(&e)->value());
                return;
            case ExprKind::LocalRef:
                if (cast<LocalRefExpr>(&e)->is_move()) {
                    out_ += "(move ";
                    local(cast<LocalRefExpr>(&e)->local());
                    out_ += ')';
                    return;
                }
                local(cast<LocalRefExpr>(&e)->local());
                return;
            case ExprKind::Unary: {
                const auto& u = *cast<UnaryExpr>(&e);
                open(op_spelling(u.op()), e);
                operand(*u.operand());
                out_ += ')';
                return;
            }
            case ExprKind::Binary: {
                const auto& b = *cast<BinaryExpr>(&e);
                open(op_spelling(b.op()), e);
                operand(*b.lhs());
                operand(*b.rhs());
                out_ += ')';
                return;
            }
            case ExprKind::IncDec: {
                const auto& i = *cast<IncDecExpr>(&e);
                const std::string op = std::format("{}{}", i.is_prefix() ? "pre" : "post",
                                                   i.is_increment() ? "++" : "--");
                open(op, e);
                operand(*i.target());
                out_ += ')';
                return;
            }
            case ExprKind::Assign: {
                const auto& a = *cast<AssignExpr>(&e);
                open("=", e);
                operand(*a.target());
                operand(*a.value());
                out_ += ')';
                return;
            }
            case ExprKind::CompoundAssign: {
                const auto& a = *cast<CompoundAssignExpr>(&e);
                open(std::format("{}=", op_spelling(a.op())), e);
                operand(*a.target());
                operand(*a.value());
                out_ += ')';
                return;
            }
            case ExprKind::Call: {
                const auto& c = *cast<CallExpr>(&e);
                open("call", e);
                out_ += ' ';
                function_ref(c.callee());
                type_args(c.type_args());
                for (const Expr* arg : c.args()) {
                    operand(*arg);
                }
                order(c.order());
                out_ += ')';
                return;
            }
            case ExprKind::BuiltinCall: {
                const auto& c = *cast<BuiltinCallExpr>(&e);
                open(builtin_name(c.builtin()), e);
                for (const Expr* arg : c.args()) {
                    operand(*arg);
                }
                out_ += ')';
                return;
            }
            case ExprKind::Field: {
                const auto& f = *cast<FieldExpr>(&e);
                open(".", e);
                operand(*f.object());
                out_ += ' ';
                out_ += f.field().name();
                out_ += ')';
                return;
            }
            case ExprKind::StaticField: {
                const auto& f = *cast<StaticFieldExpr>(&e);
                open("static", e);
                out_ += ' ';
                out_ += f.receiver_type().name();
                out_ += '.';
                out_ += f.field().name();
                out_ += ')';
                return;
            }
            case ExprKind::This:
                out_ += "this";
                return;
            case ExprKind::MethodCall: {
                const auto& c = *cast<MethodCallExpr>(&e);
                open("method", e);
                out_ += ' ';
                if (c.method().owner() != nullptr) {
                    out_ += c.method().owner()->name();
                    out_ += '.';
                }
                function_ref(c.method());
                type_args(c.type_args());
                if (c.object() != nullptr) {
                    operand(*c.object());
                }
                for (const Expr* arg : c.args()) {
                    operand(*arg);
                }
                order(c.order());
                out_ += ')';
                return;
            }
            case ExprKind::StructLiteral: {
                const auto& lit = *cast<StructLiteralExpr>(&e);
                open("new", e);
                for (const FieldValue& v : lit.values()) {
                    out_ += ' ';
                    out_ += v.field->name();
                    out_ += ':';
                    operand(*v.value);
                }
                out_ += ')';
                return;
            }
            case ExprKind::New: {
                const auto& n = *cast<NewExpr>(&e);
                open("make", e);
                if (n.constructor() != nullptr) {
                    out_ += " constructor";
                    if (n.constructor()->overload_index() > 0) {
                        out_ += std::format("#{}", n.constructor()->overload_index());
                    }
                    for (const Expr* arg : n.args()) {
                        operand(*arg);
                    }
                    order(n.order());
                }
                for (const FieldValue& v : n.values()) {
                    out_ += ' ';
                    out_ += v.field->name();
                    out_ += ':';
                    operand(*v.value);
                }
                out_ += ')';
                return;
            }
            case ExprKind::Chain: {
                const auto& c = *cast<ChainExpr>(&e);
                open("?.", e);
                out_ += std::format(" #{}", c.id());
                operand(*c.object());
                operand(*c.inner());
                out_ += ')';
                return;
            }
            case ExprKind::ChainValue:
                out_ += std::format("#{}", cast<ChainValueExpr>(&e)->id());
                return;
            case ExprKind::ListLiteral: {
                if (e.type().is_map()) {
                    open("map", e);
                } else if (e.type().is_tuple()) {
                    open("tuple", e);
                } else {
                    open(e.type().is_set() ? "set" : "list", e);
                }
                for (const Expr* element : cast<ListLiteralExpr>(&e)->elements()) {
                    operand(*element);
                }
                out_ += ')';
                return;
            }
            case ExprKind::Index: {
                const auto& index = *cast<IndexExpr>(&e);
                open(index.is_write() ? "[]=" : "[]", e);
                operand(*index.object());
                operand(*index.index());
                out_ += ')';
                return;
            }
            case ExprKind::Interpolate: {
                const auto& str = *cast<InterpolateExpr>(&e);
                open("interp", e);
                out_ += ' ';
                string_literal(str.texts().front());
                std::size_t i = 1;
                for (const InterpolatedValue& v : str.values()) {
                    if (v.spec.empty()) {
                        operand(*v.value);
                    } else {
                        out_ += " (fmt";
                        operand(*v.value);
                        out_ += ' ';
                        string_literal(v.spec);
                        out_ += ')';
                    }
                    out_ += ' ';
                    string_literal(str.texts().subspan(i, 1).front());
                    ++i;
                }
                out_ += ')';
                return;
            }
            case ExprKind::Convert: {
                open("convert", e);
                operand(*cast<ConvertExpr>(&e)->operand());
                out_ += ')';
                return;
            }
            case ExprKind::EnumCase: {
                const auto& c = *cast<EnumCaseExpr>(&e);
                open(std::format("case {}", c.case_index()), e);
                for (const Expr* arg : c.args()) {
                    operand(*arg);
                }
                out_ += ')';
                return;
            }
            case ExprKind::CaseTest: {
                const auto& t = *cast<CaseTestExpr>(&e);
                open(std::format("is-case {}", t.case_index()), e);
                operand(*t.value());
                out_ += ')';
                return;
            }
            case ExprKind::TupleField: {
                const auto& f = *cast<TupleFieldExpr>(&e);
                open(std::format("tuple-field {}", f.index()), e);
                operand(*f.object());
                out_ += ')';
                return;
            }
            case ExprKind::AddrOf:
                open("addr-of", e);
                operand(*cast<AddrOfExpr>(&e)->place());
                out_ += ')';
                return;
            case ExprKind::Deref:
                open("deref", e);
                operand(*cast<DerefExpr>(&e)->pointer());
                out_ += ')';
                return;
            case ExprKind::CaseField: {
                const auto& f = *cast<CaseFieldExpr>(&e);
                open(std::format("case-field {} {}", f.case_index(), f.field_index()), e);
                operand(*f.value());
                out_ += ')';
                return;
            }
            case ExprKind::Lambda: {
                const auto& l = *cast<LambdaExpr>(&e);
                open("lambda", e);
                out_ += " (";
                bool first = true;
                for (const Local* p : l.params()) {
                    out_ += first ? "" : " ";
                    first = false;
                    local(*p);
                }
                out_ += ") [";
                first = true;
                for (const Capture& c : l.captures()) {
                    out_ += first ? "" : " ";
                    first = false;
                    out_ += c.by_ref ? "ref " : "";
                    local(*c.local);
                }
                if (l.captures_this()) {
                    out_ += first ? "this" : " this";
                }
                out_ += ']';
                child_stmt(l.body());
                out_ += ')';
                return;
            }
            case ExprKind::Invoke: {
                const auto& c = *cast<InvokeExpr>(&e);
                open("invoke", e);
                operand(*c.callee());
                for (const Expr* arg : c.args()) {
                    operand(*arg);
                }
                out_ += ')';
                return;
            }
            case ExprKind::FunctionRef:
                open("fnref", e);
                out_ += ' ';
                function_ref(cast<FunctionRefExpr>(&e)->function());
                out_ += ')';
                return;
            case ExprKind::Seq: {
                const auto& s = *cast<SeqExpr>(&e);
                open("seq", e);
                for (const Stmt* child : s.stmts()) {
                    child_stmt(child);
                }
                indented([&] {
                    newline();
                    optional_expr(s.result());
                });
                out_ += ')';
                return;
            }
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

    void local(const Local& l) { out_ += std::format("{}#{}", l.name(), l.index()); }

    void typed_suffix(const Expr& e) {
        out_ += ':';
        out_ += e.type().name();
    }

    // `(op:型` を書く。
    void open(std::string_view op, const Expr& e) {
        out_ += '(';
        out_ += op;
        typed_suffix(e);
    }

    // 呼ぶ関数の名前。オーバーロードした関数は `f#1` のように通し番号を付ける。
    // 型引数 `<i32, string>`（なければ何も書かない）。
    void type_args(std::span<const Type> args) {
        if (args.empty()) {
            return;
        }
        out_ += '<';
        bool first = true;
        for (const Type arg : args) {
            out_ += first ? "" : ", ";
            out_ += arg.name();
            first = false;
        }
        out_ += '>';
    }

    void function_ref(const Function& fn) {
        out_ += fn.name();
        if (fn.overload_index() > 0) {
            out_ += std::format("#{}", fn.overload_index());
        }
    }

    // 引数を評価する順（左から順でなければ）。
    void order(std::span<const std::uint32_t> order) {
        if (order.empty()) {
            return;
        }
        out_ += " (order";
        for (const std::uint32_t i : order) {
            out_ += std::format(" {}", i);
        }
        out_ += ')';
    }

    // 空白を 1 つ置いて式を書く。
    void operand(const Expr& e) {
        out_ += ' ';
        expr(e);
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

    // value を `"..."` の形で書く。表示できない文字はエスケープする（ast::dump と同じ書き方）。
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

std::string dump(const Module& module) {
    Dumper d;
    d.module(module);
    return d.take();
}

std::string dump(const Function& function) {
    Dumper d;
    d.function(function);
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

} // namespace kirx::kir
