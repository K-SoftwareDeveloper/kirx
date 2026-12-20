#include "driver/noalloc.hpp"

#include "i18n/i18n.hpp"
#include "kir/flatten.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace kirx::driver {

bool has_noalloc(const sema::Analysis& analysis) {
    const auto marked = [](const auto& fn) { return fn->decl().modifiers().noalloc; };
    if (std::ranges::any_of(analysis.functions(), marked)) {
        return true;
    }
    return std::ranges::any_of(analysis.structs(), [&](const auto& st) {
        return std::ranges::any_of(st->methods(), marked);
    });
}

namespace {

using namespace kir;

// 許可するのは、正常系でヒープ確保を必要としないことが分かる操作だけ。
bool safe_builtin(const BuiltinCallExpr& call) {
    switch (call.builtin()) {
        case Builtin::Native: {
            const auto name = call.native();
            return name == "math_sqrt" || name == "math_sin" || name == "math_cos" ||
                   name == "math_tan" || name == "math_atan2";
        }
        case Builtin::ListLen:
        case Builtin::ListCapacity:
        case Builtin::MapLen:
        case Builtin::SetLen:
        case Builtin::StringLen:
        case Builtin::ListContains:
        case Builtin::MapContains:
        case Builtin::SetContains:
        case Builtin::OptionalNone:
        case Builtin::OptionalHasValue:
        case Builtin::OptionalValue:
        case Builtin::OptionalWrap:
        case Builtin::OptionalUnwrap:
        case Builtin::OptionalCoalesce:
            return true;
        default:
            return false;
    }
}

// ベクトルなどの既定値も許可する。省略されたフィールドは value_type で検査する。
bool scalar_literal(const ast::Expr& e) {
    return ast::isa<ast::IntegerLiteralExpr>(e) || ast::isa<ast::FloatLiteralExpr>(e) ||
           ast::isa<ast::BoolLiteralExpr>(e) || ast::isa<ast::CharLiteralExpr>(e) ||
           ast::isa<ast::NullLiteralExpr>(e);
}

bool safe_default(const sema::Field& field) {
    const auto* init = field.default_value();
    if (!init || scalar_literal(*init)) {
        return true;
    }
    const auto* literal = ast::dyn_cast<ast::StructLiteralExpr>(init);
    return field.type().is_struct() && literal &&
           std::ranges::all_of(literal->inits(), [](const ast::FieldInit& item) {
               return item.value && scalar_literal(*item.value);
           });
}

// 直接呼び出しを幅優先でたどる。親を一つずつ保存するので再帰にも対応できる。
class Check {
public:
    explicit Check(diag::DiagnosticEngine& diagnostics) : diagnostics_(diagnostics) {}

    void run(const Function& root) {
        if (!root.noalloc()) {
            return;
        }
        parents_.clear();
        queue_.clear();
        inspected_.clear();
        failed_ = false;
        enqueue(root);
        while (!queue_.empty() && !failed_) {
            current_ = queue_.front();
            queue_.pop_front();
            if (!current_->body() || current_->is_extern() || current_->is_constructor() ||
                current_->is_destructor()) {
                reject(current_->span(), i18n::tr("確保の有無を検証できない関数"));
                break;
            }
            stmt(*current_->body());
            for (const auto* local : current_->locals()) {
                if (!local->is_ref() && !local->is_const_ref()) {
                    value_type(local->type(), local->span());
                }
            }
        }
    }

private:
    diag::DiagnosticEngine& diagnostics_;
    std::map<const Function*, const Function*> parents_;
    std::deque<const Function*> queue_;
    const Function* current_ = nullptr;
    bool failed_ = false;

    // コピー・初期化・破棄の暗黙の処理も対象にする。再帰型は一度だけ調べる。
    std::set<const sema::Struct*> inspected_;

    void value_type(Type type, source::Span where) {
        if (failed_) {
            return;
        }
        if (type.is_struct()) {
            const auto* st = type.as_struct();
            if (!inspected_.insert(st).second) {
                return;
            }
            if (st->is_extern() || st->destructor()) {
                reject(where, i18n::format("型 `{}` の初期化・複製・破棄", type.name()));
                return;
            }
            for (const auto* field : st->fields()) {
                if (!safe_default(*field)) {
                    reject(field->default_value()->span(),
                           i18n::format("フィールド `{}` の初期化", field->name()));
                }
                value_type(field->type(), where);
            }
        } else if (type.is_array() || type.is_optional() || type.is_list() || type.is_set()) {
            value_type(type.element(), where);
        } else if (type.is_map() || type.is_result()) {
            value_type(type.key(), where);
            value_type(type.element(), where);
        } else if (type.is_tuple()) {
            for (const auto element : type.elements()) {
                value_type(element, where);
            }
        } else if (type.is_class() || type.is_function() || type.is_param() ||
                   type.kind() == TypeKind::Json ||
                   (type.is_enum() && !type.as_enum()->is_simple())) {
            reject(where, i18n::format("型 `{}` の初期化・複製・破棄", type.name()));
        }
    }

    void enqueue(const Function& fn) {
        if (parents_.emplace(&fn, parents_.empty() ? nullptr : current_).second) {
            queue_.push_back(&fn);
        }
    }

    void reject(source::Span where, std::string reason) {
        if (failed_) {
            return;
        }
        failed_ = true;
        for (const auto* fn = current_; fn; fn = parents_.at(fn)) {
            reason = std::string(fn->name()) + " -> " + reason;
        }
        diagnostics_.report(
            diag::Diagnostic::error(
                diag::Code::HeapAllocation,
                i18n::format("`noalloc` 関数でヒープ確保の可能性がある: {}", reason))
                .primary(where));
    }

    void call(const Function& fn, source::Span where) {
        if (fn.is_extern()) {
            reject(where, i18n::format("外部関数 `{}`", fn.name()));
        } else if (!fn.body() || fn.is_virtual() || fn.is_override()) {
            reject(where, i18n::format("動的呼び出し `{}`", fn.name()));
        } else {
            enqueue(fn);
        }
    }

    void expr(Expr* e) {
        if (!e || failed_) {
            return;
        }
        const auto type = e->type();
        const auto span = e->span();
        switch (e->kind()) {
            case ExprKind::Call:
                call(cast<CallExpr>(e)->callee(), span);
                break;
            case ExprKind::MethodCall:
                call(cast<MethodCallExpr>(e)->method(), span);
                break;
            case ExprKind::BuiltinCall: {
                const auto* c = cast<BuiltinCallExpr>(e);
                if (!safe_builtin(*c)) {
                    reject(span, std::string(c->builtin() == Builtin::Native
                                                 ? c->native()
                                                 : builtin_name(c->builtin())));
                }
                break;
            }
            case ExprKind::Index: {
                const auto* i = cast<IndexExpr>(e);
                if (i->is_write() && !i->object()->type().is_array()) {
                    reject(span, i18n::tr("添字への書き込みによる COW"));
                }
                break;
            }
            case ExprKind::ListLiteral:
                if (!type.is_array() && !type.is_tuple() &&
                    !cast<ListLiteralExpr>(e)->elements().empty()) {
                    reject(span, i18n::tr("コレクションの生成"));
                }
                break;
            case ExprKind::Invoke:
                reject(span, i18n::tr("間接呼び出し"));
                break;
            case ExprKind::New:
                reject(span, i18n::tr("クラスの生成"));
                break;
            case ExprKind::StringConst:
            case ExprKind::Interpolate:
                reject(span, i18n::tr("文字列の生成"));
                break;
            case ExprKind::CompoundAssign:
            case ExprKind::Binary:
                if (type.is_string()) {
                    reject(span, i18n::tr("文字列の生成"));
                }
                break;
            case ExprKind::Lambda:
            case ExprKind::FunctionRef:
            case ExprKind::EnumCase:
            case ExprKind::StaticField:
            case ExprKind::Seq:
                reject(span, i18n::tr("確保の有無を検証できない式"));
                break;
            default:
                break;
        }
        value_type(type, span);
        if (failed_) {
            return;
        }
        for (const auto& slot : expr_slots(*e)) {
            expr(*slot.expr);
        }
    }

    void stmt(Stmt& s) {
        if (failed_) {
            return;
        }
        switch (s.kind()) {
            case StmtKind::Block:
                for (auto* child : cast<BlockStmt>(&s)->stmts()) {
                    stmt(*child);
                }
                break;
            case StmtKind::Expr:
                expr(cast<ExprStmt>(&s)->expr());
                break;
            case StmtKind::Let:
                expr(cast<LetStmt>(&s)->init());
                break;
            case StmtKind::If: {
                const auto* branch = cast<IfStmt>(&s);
                expr(branch->cond());
                stmt(*branch->then_branch());
                if (branch->else_branch()) {
                    stmt(*branch->else_branch());
                }
                break;
            }
            case StmtKind::Loop: {
                const auto* loop = cast<LoopStmt>(&s);
                expr(loop->cond());
                stmt(*loop->body());
                expr(loop->step());
                break;
            }
            case StmtKind::Return:
                expr(cast<ReturnStmt>(&s)->value());
                break;
            case StmtKind::Defer:
                stmt(*cast<DeferStmt>(&s)->body());
                break;
            case StmtKind::Break:
            case StmtKind::Continue:
                break;
        }
    }
};

} // namespace

void check_noalloc(const kir::Module& module, diag::DiagnosticEngine& diagnostics) {
    Check check(diagnostics);
    for (const auto* fn : module.functions()) {
        check.run(*fn);
    }
    for (const auto* st : module.structs()) {
        for (const auto* method : st->methods()) {
            check.run(*method);
        }
    }
}

} // namespace kirx::driver
