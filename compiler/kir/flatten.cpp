#include "kir/flatten.hpp"

#include "i18n/i18n.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirx::kir {

namespace {

[[noreturn]] void bug(std::string_view message) {
    const std::string text =
        i18n::tr("kirx の内部エラー（SeqExpr の展開）: ") + std::string{message} + "\n";
    std::fputs(text.c_str(), stderr);
    std::abort();
}

bool is_constant(const Expr& e) {
    switch (e.kind()) {
        case ExprKind::IntConst:
        case ExprKind::FloatConst:
        case ExprKind::CharConst:
        case ExprKind::BoolConst:
        case ExprKind::StringConst:
            return true;
        default:
            return false;
    }
}

// span の i 番目（範囲外なら異常終了する）。
template <typename T>
T& nth(std::span<T> items, std::size_t i) {
    if (i >= items.size()) {
        bug(i18n::tr("範囲外の子の式を参照した"));
    }
    return items.subspan(i, 1).front();
}

// 子の式の置き場所と、その子をどう評価するか。
using Role = SlotRole;
using Slot = ExprSlot;

} // namespace

class Flattener {
public:
    explicit Flattener(Module& module) : module_(module) {}

    void run() {
        for (Function* fn : module_.functions()) {
            flatten_function(*fn);
        }
        for (const Struct* st : module_.structs()) {
            for (Function* fn : st->methods()) {
                flatten_function(*fn);
            }
        }
    }

    // 式 e の子（expr_slots() の実装）。
    static std::vector<Slot> children(Expr& e) { return slots(e); }

private:
    // Flattener は flatten() の間だけ使う短命なオブジェクトで、コピーも代入もしない
    Module& module_; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    // 展開中の関数の Local（一時変数を後ろに加える）。
    std::vector<const Local*> locals_;

    template <typename T, typename... Args>
    T* make(Args&&... args) {
        return module_.arena().make<T>(std::forward<Args>(args)...);
    }

    void flatten_function(Function& fn) {
        BlockStmt* body = fn.body();
        if (body == nullptr) {
            return;
        }
        locals_.assign(fn.locals().begin(), fn.locals().end());
        const std::size_t local_count = locals_.size();
        // ラムダの本体は、それぞれ独立に展開する（外の文に出さない）
        flatten_lambdas(*body);
        if (stmt_has_seq(*body)) {
            fn.set_body(block(*body));
        }
        if (locals_.size() != local_count) {
            fn.set_locals(module_.arena().copy(locals_), fn.params().size());
        }
    }

    // s の中のラムダ（の中のラムダも）の本体を展開する。
    void flatten_lambdas(Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block:
                for (Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                    flatten_lambdas(*child);
                }
                return;
            case StmtKind::Expr:
                flatten_lambdas(cast<ExprStmt>(&s)->expr());
                return;
            case StmtKind::Let:
                flatten_lambdas(cast<LetStmt>(&s)->init());
                return;
            case StmtKind::If: {
                const auto* i = cast<IfStmt>(&s);
                flatten_lambdas(i->cond());
                flatten_lambdas(*i->then_branch());
                if (i->else_branch() != nullptr) {
                    flatten_lambdas(*i->else_branch());
                }
                return;
            }
            case StmtKind::Loop: {
                const auto* l = cast<LoopStmt>(&s);
                flatten_lambdas(l->cond());
                flatten_lambdas(l->step());
                flatten_lambdas(*l->body());
                return;
            }
            case StmtKind::Return:
                flatten_lambdas(cast<ReturnStmt>(&s)->value());
                return;
            case StmtKind::Defer:
                flatten_lambdas(*cast<DeferStmt>(&s)->body());
                return;
            case StmtKind::Break:
            case StmtKind::Continue:
                return;
        }
    }

    void flatten_lambdas(Expr* e) {
        if (e == nullptr) {
            return;
        }
        if (auto* lambda = dyn_cast<LambdaExpr>(e)) {
            flatten_lambdas(*lambda->body_);
            if (stmt_has_seq(*lambda->body_)) {
                lambda->body_ = block(*lambda->body_);
            }
            return;
        }
        if (const auto* seq = dyn_cast<SeqExpr>(e)) {
            for (Stmt* s : seq->stmts()) {
                flatten_lambdas(*s);
            }
            flatten_lambdas(seq->result());
            return;
        }
        for (const Slot& slot : slots(*e)) {
            flatten_lambdas(*slot.expr);
        }
    }

    const Local& new_local(source::Span span, Type type) {
        const auto* local =
            make<Local>("tmp", type, false, static_cast<std::uint32_t>(locals_.size()), span);
        locals_.push_back(local);
        return *local;
    }

    Expr* ref(source::Span span, const Local& local) { return make<LocalRefExpr>(span, local); }

    Expr* builtin(source::Span span, Type type, Builtin which, std::initializer_list<Expr*> args) {
        const std::vector<Expr*> list{args};
        return make<BuiltinCallExpr>(span, type, which, module_.arena().copy(list));
    }

    Stmt* assign(source::Span span, const Local& local, Expr* value) {
        return make<ExprStmt>(span, make<AssignExpr>(span, ref(span, local), value));
    }

    BlockStmt* make_block(source::Span span, const std::vector<Stmt*>& stmts) {
        return make<BlockStmt>(span, module_.arena().copy(stmts));
    }

    // -----------------------------------------------------------------------
    // SeqExpr を含むか
    // -----------------------------------------------------------------------

    bool stmt_has_seq(const Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block:
                for (const Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                    if (stmt_has_seq(*child)) {
                        return true;
                    }
                }
                return false;
            case StmtKind::Expr:
                return has_seq(cast<ExprStmt>(&s)->expr());
            case StmtKind::Let:
                return has_seq(cast<LetStmt>(&s)->init());
            case StmtKind::If: {
                const auto* i = cast<IfStmt>(&s);
                return has_seq(i->cond()) || stmt_has_seq(*i->then_branch()) ||
                       (i->else_branch() != nullptr && stmt_has_seq(*i->else_branch()));
            }
            case StmtKind::Loop: {
                const auto* l = cast<LoopStmt>(&s);
                return has_seq(l->cond()) || has_seq(l->step()) || stmt_has_seq(*l->body());
            }
            case StmtKind::Return:
                return has_seq(cast<ReturnStmt>(&s)->value());
            case StmtKind::Defer:
                return stmt_has_seq(*cast<DeferStmt>(&s)->body());
            case StmtKind::Break:
            case StmtKind::Continue:
                return false;
        }
        return false;
    }

    bool has_seq(Expr* e) {
        if (e == nullptr) {
            return false;
        }
        // Keep suspension points outside generated C++ expression lambdas.
        if (const auto* call = dyn_cast<BuiltinCallExpr>(e);
            call && call->builtin() == Builtin::HandleAwait && !e->type().is_void()) {
            return true;
        }
        if (e->kind() == ExprKind::Seq) {
            return true;
        }
        return std::ranges::any_of(slots(*e),
                                   [&](const Slot& slot) { return has_seq(*slot.expr); });
    }

    // -----------------------------------------------------------------------
    // 子の式（評価する順）
    // -----------------------------------------------------------------------

    // order の順（空なら左から順）に args を並べる。ref 引数（params の is_ref()）は場所、
    // const ref 引数は借りる値。
    static void call_slots(std::span<Expr*> args, std::span<std::uint32_t> order,
                           std::span<const Local* const> params, std::vector<Slot>& out) {
        const auto add = [&](std::size_t i) {
            const Local* param = i < params.size() ? nth(params, i) : nullptr;
            Role role = Role::Value;
            if (param != nullptr && param->is_ref()) {
                role = Role::Place;
            } else if (param != nullptr && param->is_const_ref()) {
                role = Role::Borrow;
            }
            out.push_back({.expr = &nth(args, i), .role = role});
        };
        if (order.empty()) {
            for (std::size_t i = 0; i < args.size(); ++i) {
                add(i);
            }
        } else {
            for (const std::uint32_t i : order) {
                add(i);
            }
        }
    }

    // e の子の式の置き場所を、評価する順に並べたもの（SeqExpr の中は含まない）。
    static std::vector<Slot> slots(Expr& e) {
        std::vector<Slot> out;
        switch (e.kind()) {
            case ExprKind::IntConst:
            case ExprKind::FloatConst:
            case ExprKind::CharConst:
            case ExprKind::BoolConst:
            case ExprKind::StringConst:
            case ExprKind::LocalRef:
            case ExprKind::StaticField:
            case ExprKind::This:
            case ExprKind::ChainValue:
            case ExprKind::Seq:
            case ExprKind::Lambda: // 本体は flatten_lambdas() で別に展開する
            case ExprKind::FunctionRef:
                break;
            case ExprKind::Invoke: {
                auto* c = cast<InvokeExpr>(&e);
                out.push_back({.expr = &c->callee_, .role = Role::Value});
                for (Expr*& arg : c->args_) {
                    out.push_back({.expr = &arg, .role = Role::Value});
                }
                break;
            }
            case ExprKind::Unary:
                out.push_back({.expr = &cast<UnaryExpr>(&e)->operand_, .role = Role::Value});
                break;
            case ExprKind::Binary: {
                auto* b = cast<BinaryExpr>(&e);
                out.push_back({.expr = &b->lhs_, .role = Role::Value});
                out.push_back(
                    {.expr = &b->rhs_, .role = is_logical(b->op()) ? Role::Lazy : Role::Value});
                break;
            }
            case ExprKind::IncDec:
                out.push_back({.expr = &cast<IncDecExpr>(&e)->target_, .role = Role::Place});
                break;
            case ExprKind::Assign: {
                // 右辺を先に評価する（C++17 と同じ）
                auto* a = cast<AssignExpr>(&e);
                out.push_back({.expr = &a->value_, .role = Role::Value});
                out.push_back({.expr = &a->target_, .role = Role::Place});
                break;
            }
            case ExprKind::CompoundAssign: {
                auto* a = cast<CompoundAssignExpr>(&e);
                out.push_back({.expr = &a->target_, .role = Role::Place});
                out.push_back({.expr = &a->value_, .role = Role::Value});
                break;
            }
            case ExprKind::Call: {
                const auto* c = cast<CallExpr>(&e);
                call_slots(c->args_, c->order_, c->callee().params(), out);
                break;
            }
            case ExprKind::MethodCall: {
                auto* c = cast<MethodCallExpr>(&e);
                if (c->object_ != nullptr) {
                    out.push_back({.expr = &c->object_, .role = Role::Place});
                }
                call_slots(c->args_, c->order_, c->method().params(), out);
                break;
            }
            case ExprKind::BuiltinCall: {
                const auto* c = cast<BuiltinCallExpr>(&e);
                const std::span<Expr*> args = c->args_;
                if (c->builtin() == Builtin::MapSet) {
                    // 値・辞書・キーの順
                    out.push_back({.expr = &nth(args, 2), .role = Role::Value});
                    out.push_back({.expr = &nth(args, 0), .role = Role::Place});
                    out.push_back({.expr = &nth(args, 1), .role = Role::Value});
                    break;
                }
                for (std::size_t i = 0; i < args.size(); ++i) {
                    Role role = Role::Value;
                    if (i == 0 &&
                        (builtin_mutates(c->builtin()) || c->builtin() == Builtin::WeakLock)) {
                        role = Role::Place;
                    } else if (i == 1 && c->builtin() == Builtin::OptionalCoalesce) {
                        role = Role::Lazy;
                    }
                    out.push_back({.expr = &nth(args, i), .role = role});
                }
                break;
            }
            case ExprKind::Convert:
                out.push_back({.expr = &cast<ConvertExpr>(&e)->operand_, .role = Role::Value});
                break;
            case ExprKind::Field:
                out.push_back({.expr = &cast<FieldExpr>(&e)->object_, .role = Role::Place});
                break;
            case ExprKind::StructLiteral:
                for (FieldValue& v : cast<StructLiteralExpr>(&e)->values_) {
                    out.push_back({.expr = &v.value, .role = Role::Value});
                }
                break;
            case ExprKind::New: {
                auto* n = cast<NewExpr>(&e);
                if (n->constructor() != nullptr) {
                    call_slots(n->args_, n->order_, n->constructor()->params(), out);
                }
                for (FieldValue& v : n->values_) {
                    out.push_back({.expr = &v.value, .role = Role::Value});
                }
                break;
            }
            case ExprKind::Chain: {
                auto* c = cast<ChainExpr>(&e);
                out.push_back({.expr = &c->object_, .role = Role::Value});
                out.push_back({.expr = &c->inner_, .role = Role::Lazy});
                break;
            }
            case ExprKind::Interpolate:
                for (InterpolatedValue& v : cast<InterpolateExpr>(&e)->values_) {
                    out.push_back({.expr = &v.value, .role = Role::Value});
                }
                break;
            case ExprKind::ListLiteral:
                for (Expr*& element : cast<ListLiteralExpr>(&e)->elements_) {
                    out.push_back({.expr = &element, .role = Role::Value});
                }
                break;
            case ExprKind::Index: {
                auto* i = cast<IndexExpr>(&e);
                out.push_back({.expr = &i->object_, .role = Role::Place});
                out.push_back({.expr = &i->index_, .role = Role::Value});
                break;
            }
            case ExprKind::EnumCase:
                for (Expr*& arg : cast<EnumCaseExpr>(&e)->args_) {
                    out.push_back({.expr = &arg, .role = Role::Value});
                }
                break;
            case ExprKind::CaseTest:
                out.push_back({.expr = &cast<CaseTestExpr>(&e)->value_, .role = Role::Value});
                break;
            case ExprKind::CaseField:
                out.push_back({.expr = &cast<CaseFieldExpr>(&e)->value_, .role = Role::Value});
                break;
            case ExprKind::TupleField:
                out.push_back({.expr = &cast<TupleFieldExpr>(&e)->object_, .role = Role::Value});
                break;
            case ExprKind::AddrOf:
                out.push_back({.expr = &cast<AddrOfExpr>(&e)->place_, .role = Role::Place});
                break;
            case ExprKind::Deref:
                out.push_back({.expr = &cast<DerefExpr>(&e)->pointer_, .role = Role::Value});
                break;
        }
        return out;
    }

    // -----------------------------------------------------------------------
    // 文
    // -----------------------------------------------------------------------

    BlockStmt* block(const BlockStmt& b) {
        std::vector<Stmt*> out;
        for (Stmt* s : b.stmts()) {
            stmt(*s, out);
        }
        return make_block(b.span(), out);
    }

    // s を展開して out に加える。
    void stmt(Stmt& s, std::vector<Stmt*>& out) {
        if (!stmt_has_seq(s)) {
            out.push_back(&s);
            return;
        }
        const source::Span span = s.span();
        switch (s.kind()) {
            case StmtKind::Block:
                out.push_back(block(*cast<BlockStmt>(&s)));
                return;
            case StmtKind::Expr:
                if (Expr* e = flat(cast<ExprStmt>(&s)->expr(), out)) {
                    out.push_back(make<ExprStmt>(span, e));
                }
                return;
            case StmtKind::Let: {
                const auto* l = cast<LetStmt>(&s);
                Expr* init = flat(l->init(), out);
                out.push_back(make<LetStmt>(span, l->local(), init));
                return;
            }
            case StmtKind::If: {
                const auto* i = cast<IfStmt>(&s);
                Expr* cond = flat(i->cond(), out);
                out.push_back(
                    make<IfStmt>(span, cond, block(*i->then_branch()),
                                 i->else_branch() != nullptr ? block(*i->else_branch()) : nullptr));
                return;
            }
            case StmtKind::Loop: {
                const auto* l = cast<LoopStmt>(&s);
                if (has_seq(l->step())) {
                    bug(i18n::tr("for の更新式に SeqExpr がある"));
                }
                BlockStmt* body = block(*l->body());
                if (!has_seq(l->cond())) {
                    out.push_back(make<LoopStmt>(span, l->cond(), body, l->step()));
                    return;
                }
                // `while (c) B` → `loop { 条件の前の文; if (!c) break; B }`
                std::vector<Stmt*> stmts;
                Expr* cond = flat(l->cond(), stmts);
                const std::vector<Stmt*> exit{make<BreakStmt>(span)};
                stmts.push_back(make<IfStmt>(span, make<UnaryExpr>(span, UnaryOp::Not, cond),
                                             make_block(span, exit), nullptr));
                stmts.insert(stmts.end(), body->stmts().begin(), body->stmts().end());
                out.push_back(
                    make<LoopStmt>(span, nullptr, make_block(body->span(), stmts), l->step()));
                return;
            }
            case StmtKind::Return: {
                Expr* value = flat(cast<ReturnStmt>(&s)->value(), out);
                out.push_back(make<ReturnStmt>(span, value));
                return;
            }
            case StmtKind::Defer:
                out.push_back(make<DeferStmt>(span, block(*cast<DeferStmt>(&s)->body())));
                return;
            case StmtKind::Break:
            case StmtKind::Continue:
                out.push_back(&s);
                return;
        }
    }

    // -----------------------------------------------------------------------
    // 式
    // -----------------------------------------------------------------------

    // pre の文を実行した後に評価すると e と同じになる、SeqExpr を含まない式。値のない（void
    // の）式で、評価することが残っていなければ nullptr。
    Expr* flat(Expr* e, std::vector<Stmt*>& pre) {
        if (!has_seq(e)) {
            return e;
        }
        switch (e->kind()) {
            case ExprKind::Seq: {
                const auto* seq = cast<SeqExpr>(e);
                for (Stmt* s : seq->stmts()) {
                    stmt(*s, pre);
                }
                return seq->result() != nullptr ? flat(seq->result(), pre) : nullptr;
            }
            case ExprKind::Binary: {
                auto* b = cast<BinaryExpr>(e);
                if (is_logical(b->op()) && has_seq(b->rhs())) {
                    return logical(*b, pre);
                }
                break;
            }
            case ExprKind::BuiltinCall: {
                auto* c = cast<BuiltinCallExpr>(e);
                if (c->builtin() == Builtin::HandleAwait && !c->type().is_void()) {
                    if (has_seq(c->args().front())) {
                        flatten_children(*e, pre);
                    }
                    return spill(e, pre);
                }
                if (c->builtin() == Builtin::OptionalCoalesce && has_seq(nth(c->args(), 1))) {
                    return coalesce(*c, pre);
                }
                break;
            }
            case ExprKind::Chain: {
                auto* c = cast<ChainExpr>(e);
                if (has_seq(c->inner())) {
                    return chain(*c, pre);
                }
                break;
            }
            default:
                break;
        }
        flatten_children(*e, pre);
        return e;
    }

    // e の子のうち、最後に SeqExpr を含む子までを展開する。それより前の子は、SeqExpr の文
    // より先に評価するように一時変数に入れる。
    void flatten_children(Expr& e, std::vector<Stmt*>& pre) {
        const std::vector<Slot> all = slots(e);
        std::size_t last = all.size();
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (has_seq(*all.at(i).expr)) {
                last = i;
            }
        }
        for (std::size_t i = 0; i < last; ++i) {
            const Slot& slot = all.at(i);
            *slot.expr = slot.role == Role::Place ? place(*slot.expr, pre, true)
                                                  : spill(flat(*slot.expr, pre), pre);
        }
        if (last < all.size()) {
            const Slot& slot = all.at(last);
            if (slot.role == Role::Lazy) {
                bug(i18n::tr("条件付きで評価する子の SeqExpr を展開していない"));
            }
            *slot.expr =
                slot.role == Role::Place ? place(*slot.expr, pre, false) : flat(*slot.expr, pre);
        }
    }

    // 値を一時変数に入れ、その変数を返す（定数はそのまま）。
    Expr* spill(Expr* value, std::vector<Stmt*>& pre) {
        if (value == nullptr) {
            bug(i18n::tr("値のない式を一時変数に入れようとした"));
        }
        if (is_constant(*value)) {
            return value;
        }
        const Local& temp = new_local(value->span(), value->type());
        pre.push_back(make<LetStmt>(value->span(), temp, value));
        return ref(value->span(), temp);
    }

    // 場所の式 e を展開する。later が true なら、後で SeqExpr の文を実行するので、添字などの
    // 値の部分を一時変数に入れておく（変数などの場所そのものは残す）。
    Expr* place(Expr* e, std::vector<Stmt*>& pre, bool later) {
        switch (e->kind()) {
            case ExprKind::LocalRef:
            case ExprKind::This:
            case ExprKind::StaticField:
                return e;
            case ExprKind::Field: {
                auto* f = cast<FieldExpr>(e);
                f->object_ = place(f->object_, pre, later);
                return e;
            }
            case ExprKind::Index: {
                auto* i = cast<IndexExpr>(e);
                const bool index_has_seq = has_seq(i->index_);
                i->object_ = place(i->object_, pre, later || index_has_seq);
                i->index_ = later ? spill(flat(i->index_, pre), pre) : flat(i->index_, pre);
                return e;
            }
            default: {
                Expr* value = flat(e, pre);
                return later ? spill(value, pre) : value;
            }
        }
    }

    // `a && b` / `a || b`（b に SeqExpr がある）
    //   → `let t = a; if (t) { b の前の文; t = b; }`（|| なら `if (!t)`）
    Expr* logical(BinaryExpr& b, std::vector<Stmt*>& pre) {
        const source::Span span = b.span();
        Expr* lhs = flat(b.lhs(), pre);
        const Local& t = new_local(span, Type{TypeKind::Bool});
        pre.push_back(make<LetStmt>(span, t, lhs));
        std::vector<Stmt*> then_stmts;
        Expr* rhs = flat(b.rhs(), then_stmts);
        then_stmts.push_back(assign(span, t, rhs));
        Expr* cond = ref(span, t);
        if (b.op() == BinaryOp::LogicalOr) {
            cond = make<UnaryExpr>(span, UnaryOp::Not, cond);
        }
        pre.push_back(make<IfStmt>(span, cond, make_block(span, then_stmts), nullptr));
        return ref(span, t);
    }

    // `a ?? b`（b に SeqExpr がある）
    //   → `let h = a; let r; if (has_value(h)) { r = value(h); } else { b の前の文; r = b; }`
    Expr* coalesce(BuiltinCallExpr& c, std::vector<Stmt*>& pre) {
        const source::Span span = c.span();
        Expr* lhs = flat(nth(c.args(), 0), pre);
        const Local& h = new_local(span, lhs->type());
        pre.push_back(make<LetStmt>(span, h, lhs));
        const Local& r = new_local(span, c.type());
        pre.push_back(make<LetStmt>(span, r, nullptr));
        // 結果が `T?` なら（b が `T?` のとき）h をそのまま使う
        Expr* value = c.type() == lhs->type() ? ref(span, h)
                                              : builtin(span, lhs->type().element(),
                                                        Builtin::OptionalValue, {ref(span, h)});
        const std::vector<Stmt*> then_stmts{assign(span, r, value)};
        std::vector<Stmt*> else_stmts;
        Expr* rhs = flat(nth(c.args(), 1), else_stmts);
        else_stmts.push_back(assign(span, r, rhs));
        pre.push_back(make<IfStmt>(
            span, builtin(span, Type{TypeKind::Bool}, Builtin::OptionalHasValue, {ref(span, h)}),
            make_block(span, then_stmts), make_block(span, else_stmts)));
        return ref(span, r);
    }

    // `a?.b`（b に SeqExpr がある）
    //   → `let h = a; let r; if (has_value(h)) { b の前の文; r = b; }`
    //   b の中の取り出した値（ChainValueExpr）は `value(h)` に置き換える。
    Expr* chain(ChainExpr& c, std::vector<Stmt*>& pre) {
        const source::Span span = c.span();
        Expr* object = flat(c.object(), pre);
        const Local& h = new_local(span, object->type());
        pre.push_back(make<LetStmt>(span, h, object));
        Expr* inner = c.inner();
        substitute_chain_value(inner, c.id(), h);
        std::vector<Stmt*> then_stmts;
        Expr* value = flat(inner, then_stmts);
        const Local* r = nullptr;
        if (!c.type().is_void()) {
            r = &new_local(span, c.type());
            pre.push_back(make<LetStmt>(span, *r, nullptr));
            if (value->type() != c.type()) {
                value = builtin(span, c.type(), Builtin::OptionalWrap, {value});
            }
            then_stmts.push_back(assign(span, *r, value));
        } else if (value != nullptr) {
            then_stmts.push_back(make<ExprStmt>(span, value));
        }
        pre.push_back(make<IfStmt>(
            span, builtin(span, Type{TypeKind::Bool}, Builtin::OptionalHasValue, {ref(span, h)}),
            make_block(span, then_stmts), nullptr));
        return r != nullptr ? ref(span, *r) : nullptr;
    }

    // e の中の、id の ChainValueExpr を `value(h)` に置き換える。
    void substitute_chain_value(Expr*& e, std::uint32_t id, const Local& h) {
        if (const auto* v = dyn_cast<ChainValueExpr>(e); v != nullptr && v->id() == id) {
            e = builtin(e->span(), e->type(), Builtin::OptionalValue, {ref(e->span(), h)});
            return;
        }
        for (const Slot& slot : slots(*e)) {
            substitute_chain_value(*slot.expr, id, h);
        }
    }
};

std::vector<ExprSlot> expr_slots(Expr& e) {
    return Flattener::children(e);
}

void flatten(Module& module) {
    Flattener flattener{module};
    flattener.run();
}

} // namespace kirx::kir
