#include "kir/last_use.hpp"

#include "kir/flatten.hpp"
#include "sema/sema.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace kirx::kir {

namespace {

using sema::TypeKind;

template <typename T>
const T& nth(std::span<T> s, std::size_t i) {
    return s.subspan(i, 1).front();
}

// 型の性質を調べる（struct / enum はフィールドをたどる。再帰する型は一度だけ見る）。
class TypeInspector {
public:
    explicit TypeInspector(const Module& module) : module_(module) {}

    // 値をコピーすると、ヒープの共有・複製が起きる型なら true（移すとコピーが減る）。
    bool copy_is_costly(Type type) {
        seen_.clear();
        return costly(type);
    }

    // class のオブジェクト（の参照）を、間接的にでも持ちうる型なら true。
    bool may_own_class(Type type) {
        seen_.clear();
        return owns_class(type, false);
    }

private:
    const Module& module_; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::vector<const void*> seen_;

    // 初めて見る宣言なら true。
    bool first_visit(const void* decl) {
        if (std::ranges::find(seen_, decl) != seen_.end()) {
            return false;
        }
        seen_.push_back(decl);
        return true;
    }

    const Struct* struct_of(Type type) const {
        for (const Struct* st : module_.structs()) {
            if (st->type().as_struct() == type.as_struct()) {
                return st;
            }
        }
        return nullptr;
    }

    bool costly(Type type) {
        switch (type.kind()) {
            case TypeKind::String:
            case TypeKind::Json:
            case TypeKind::List:
            case TypeKind::Map:
            case TypeKind::Set:
            case TypeKind::Class:
            case TypeKind::Function:
            case TypeKind::Param:
            case TypeKind::Mutex:
            case TypeKind::Atomic:
            case TypeKind::Channel:
            case TypeKind::ThreadScope:
            case TypeKind::ThreadHandle:
                return true;
            case TypeKind::Optional:
            case TypeKind::Array:
                return costly(type.element());
            case TypeKind::Result:
                return costly(type.element()) || costly(type.key());
            case TypeKind::Tuple:
                return std::ranges::any_of(type.elements(), [&](Type t) { return costly(t); });
            case TypeKind::Struct: {
                if (std::ranges::any_of(type.args(), [&](Type t) { return costly(t); })) {
                    return true;
                }
                const Struct* st = struct_of(type);
                if (st == nullptr || !first_visit(st)) {
                    return false;
                }
                return std::ranges::any_of(st->fields(), [&](const Field* f) {
                    return !f->type().is_param() && costly(f->type());
                });
            }
            case TypeKind::Enum: {
                const Enum* en = module_.find_enum(type);
                if (en == nullptr || en->is_simple() || !first_visit(en)) {
                    return false;
                }
                return std::ranges::any_of(en->cases(), [&](const EnumCase& c) {
                    return std::ranges::any_of(
                        c.fields, [&](const EnumField& f) { return f.boxed || costly(f.type); });
                });
            }
            default:
                return false;
        }
    }

    // in_field なら struct のフィールドの中（型引数 T は、型引数の値の側で調べる）。
    bool owns_class(Type type, bool in_field) {
        switch (type.kind()) {
            case TypeKind::Class:
            case TypeKind::Function: // ラムダは class のオブジェクトをキャプチャしうる
            case TypeKind::ThreadScope:
            case TypeKind::ThreadHandle: // スレッドの結果は class のオブジェクトでありうる
                return true;
            case TypeKind::Mutex:
            case TypeKind::Channel:
                return owns_class(type.element(), in_field);
            case TypeKind::Param:
                return !in_field;
            case TypeKind::List:
            case TypeKind::Set:
            case TypeKind::Optional:
            case TypeKind::Array:
                return owns_class(type.element(), in_field);
            case TypeKind::Map:
            case TypeKind::Result:
                return owns_class(type.element(), in_field) || owns_class(type.key(), in_field);
            case TypeKind::Tuple:
                return std::ranges::any_of(type.elements(),
                                           [&](Type t) { return owns_class(t, in_field); });
            case TypeKind::Struct: {
                if (std::ranges::any_of(type.args(),
                                        [&](Type t) { return owns_class(t, false); })) {
                    return true;
                }
                const Struct* st = struct_of(type);
                if (st == nullptr || !first_visit(st)) {
                    return false;
                }
                return std::ranges::any_of(
                    st->fields(), [&](const Field* f) { return owns_class(f->type(), true); });
            }
            case TypeKind::Enum: {
                const Enum* en = module_.find_enum(type);
                if (en == nullptr || en->is_simple() || !first_visit(en)) {
                    return false;
                }
                return std::ranges::any_of(en->cases(), [&](const EnumCase& c) {
                    return std::ranges::any_of(
                        c.fields, [&](const EnumField& f) { return owns_class(f.type, true); });
                });
            }
            default:
                return false;
        }
    }
};

// 制御フローグラフの節点。式 1 つ（文の式・変数の初期化式・if / ループの条件など）か、何も
// しない合流点。
struct Node {
    // 式。合流点なら nullptr。
    Expr* expr = nullptr;
    // 変数の初期化（LetStmt）なら、その変数。expr は初期化式（なければ nullptr）。
    const Local* let = nullptr;
    // 式の中で使う変数（Local::index()。同じ変数が何度も現れうる）。
    std::vector<std::uint32_t> uses;
    // 式を評価した後で必ず値が入る変数（変数の初期化と、文の一番外側の代入）。
    std::vector<std::uint32_t> defs;
    std::vector<std::size_t> succ;
};

// 1 つの関数（かラムダの本体）の制御フローグラフと生存区間。
class Unit {
public:
    Unit(TypeInspector& types, std::size_t local_count, std::vector<bool>& pinned)
        : types_(types), local_count_(local_count), pinned_(pinned) {}

    // body を解析する。中のラムダの本体は lambdas に加える（後で別に解析する）。
    // uses を渡すと最後の使用に印を付ける（nullptr なら、移さない変数を集めるだけ）。
    void run(BlockStmt& body, std::vector<LambdaExpr*>& lambdas, std::vector<OwnershipUse>* uses) {
        lambdas_ = &lambdas;
        stmt(body, {});
        if (uses) {
            liveness();
            mark(*uses);
        }
    }

private:
    TypeInspector& types_; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::size_t local_count_;
    std::vector<bool>& pinned_; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::vector<LambdaExpr*>* lambdas_ = nullptr;
    std::vector<Node> nodes_;

    struct LoopEnds {
        std::vector<std::size_t> breaks;
        std::vector<std::size_t> continues;
    };

    std::vector<LoopEnds> loops_;

    // 節点を加えて、preds から辺を張る。
    std::size_t add(Node node, const std::vector<std::size_t>& preds) {
        const std::size_t id = nodes_.size();
        nodes_.push_back(std::move(node));
        for (const std::size_t p : preds) {
            nodes_.at(p).succ.push_back(id);
        }
        return id;
    }

    // 式 e の節点を加える。
    std::size_t expr_node(Expr* e, const std::vector<std::size_t>& preds,
                          const Local* let = nullptr) {
        Node node;
        node.expr = e;
        node.let = let;
        if (e != nullptr) {
            collect_uses(*e, node.uses);
            // 文の一番外側の `x = ...` は、右辺を評価した後で必ず x に値を入れる
            if (const auto* assign = dyn_cast<AssignExpr>(e)) {
                if (const auto* target = dyn_cast<LocalRefExpr>(assign->target())) {
                    node.defs.push_back(target->local().index());
                }
            }
        }
        if (let != nullptr) {
            node.defs.push_back(let->index());
        }
        return add(std::move(node), preds);
    }

    // 文 s を加える。preds は s の前の節点。s の後に続く節点（s の終わりから抜ける所）を返す。
    std::vector<std::size_t> stmt(Stmt& s, std::vector<std::size_t> preds) {
        switch (s.kind()) {
            case StmtKind::Block:
                for (Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                    preds = stmt(*child, std::move(preds));
                }
                return preds;
            case StmtKind::Expr:
                return {expr_node(cast<ExprStmt>(&s)->expr(), preds)};
            case StmtKind::Let: {
                const auto* let = cast<LetStmt>(&s);
                return {expr_node(let->init(), preds, &let->local())};
            }
            case StmtKind::If: {
                const auto* i = cast<IfStmt>(&s);
                const std::size_t cond = expr_node(i->cond(), preds);
                std::vector<std::size_t> out = stmt(*i->then_branch(), {cond});
                if (i->else_branch() != nullptr) {
                    const std::vector<std::size_t> e = stmt(*i->else_branch(), {cond});
                    out.insert(out.end(), e.begin(), e.end());
                } else {
                    out.push_back(cond);
                }
                return out;
            }
            case StmtKind::Loop: {
                const auto* loop = cast<LoopStmt>(&s);
                const std::size_t head = expr_node(loop->cond(), preds);
                loops_.emplace_back();
                std::vector<std::size_t> body_end = stmt(*loop->body(), {head});
                LoopEnds ends = std::move(loops_.back());
                loops_.pop_back();
                body_end.insert(body_end.end(), ends.continues.begin(), ends.continues.end());
                const std::size_t step = expr_node(loop->step(), body_end);
                nodes_.at(step).succ.push_back(head);
                std::vector<std::size_t> out = std::move(ends.breaks);
                // 条件のないループ（`for (;;)`）からは break でしか抜けない
                if (loop->cond() != nullptr) {
                    out.push_back(head);
                }
                return out;
            }
            case StmtKind::Return:
                expr_node(cast<ReturnStmt>(&s)->value(), preds);
                return {};
            case StmtKind::Break:
                if (!loops_.empty()) {
                    auto& b = loops_.back().breaks;
                    b.insert(b.end(), preds.begin(), preds.end());
                }
                return {};
            case StmtKind::Continue:
                if (!loops_.empty()) {
                    auto& c = loops_.back().continues;
                    c.insert(c.end(), preds.begin(), preds.end());
                }
                return {};
            case StmtKind::Defer:
                // 本体はスコープを抜けるときに走るので、中で使う変数は移さない
                pin_all(*cast<DeferStmt>(&s)->body());
                return preds;
        }
        return preds;
    }

    // e の中で使う変数を uses に加える。ラムダはキャプチャした変数を使う（本体は後で別に
    // 解析する）。`[ref x]` でキャプチャした変数は移さない。
    void collect_uses(Expr& e, std::vector<std::uint32_t>& uses) {
        if (const auto* ref = dyn_cast<LocalRefExpr>(&e)) {
            uses.push_back(ref->local().index());
            return;
        }
        if (const auto* addr = dyn_cast<AddrOfExpr>(&e)) {
            // アドレスを取った変数は、後でポインタから使われうるので移さない
            pin_all(addr->place());
            collect_uses(*addr->place(), uses);
            return;
        }
        if (auto* lambda = dyn_cast<LambdaExpr>(&e)) {
            for (const Capture& c : lambda->captures()) {
                uses.push_back(c.local->index());
                if (c.by_ref) {
                    pin(*c.local);
                }
            }
            lambdas_->push_back(lambda);
            return;
        }
        // 文の一番外側の代入先の変数は、使うのではなく値を入れる（expr_node で defs にする）
        const auto* assign = dyn_cast<AssignExpr>(&e);
        for (const ExprSlot& slot : expr_slots(e)) {
            if (assign != nullptr && *slot.expr == assign->target() &&
                isa<LocalRefExpr>(*assign->target())) {
                continue;
            }
            collect_uses(**slot.expr, uses);
        }
    }

    void pin(const Local& local) {
        if (local.index() < pinned_.size()) {
            pinned_.at(local.index()) = true;
        }
    }

    // 文 s の中で使う変数をすべて、移さないものにする。
    void pin_all(Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block:
                for (Stmt* child : cast<BlockStmt>(&s)->stmts()) {
                    pin_all(*child);
                }
                return;
            case StmtKind::Expr:
                pin_all(cast<ExprStmt>(&s)->expr());
                return;
            case StmtKind::Let:
                pin_all(cast<LetStmt>(&s)->init());
                return;
            case StmtKind::If: {
                const auto* i = cast<IfStmt>(&s);
                pin_all(i->cond());
                pin_all(*i->then_branch());
                if (i->else_branch() != nullptr) {
                    pin_all(*i->else_branch());
                }
                return;
            }
            case StmtKind::Loop: {
                const auto* loop = cast<LoopStmt>(&s);
                pin_all(loop->cond());
                pin_all(*loop->body());
                pin_all(loop->step());
                return;
            }
            case StmtKind::Return:
                pin_all(cast<ReturnStmt>(&s)->value());
                return;
            case StmtKind::Defer:
                pin_all(*cast<DeferStmt>(&s)->body());
                return;
            case StmtKind::Break:
            case StmtKind::Continue:
                return;
        }
    }

    void pin_all(Expr* e) {
        if (e == nullptr) {
            return;
        }
        if (const auto* ref = dyn_cast<LocalRefExpr>(e)) {
            pin(ref->local());
            return;
        }
        if (const auto* lambda = dyn_cast<LambdaExpr>(e)) {
            for (const Capture& c : lambda->captures()) {
                pin(*c.local);
            }
            return;
        }
        for (const ExprSlot& slot : expr_slots(*e)) {
            pin_all(*slot.expr);
        }
    }

    // 生存区間。live_out_[n][i] は、節点 n の後で変数 i の今の値を使いうるなら true。
    std::vector<std::vector<bool>> live_out_;

    void liveness() {
        std::vector<std::vector<bool>> live_in(nodes_.size(), std::vector<bool>(local_count_));
        live_out_.assign(nodes_.size(), std::vector<bool>(local_count_));
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t n = nodes_.size(); n-- > 0;) {
                const Node& node = nodes_.at(n);
                std::vector<bool> out(local_count_);
                for (const std::size_t s : node.succ) {
                    for (std::size_t i = 0; i < local_count_; ++i) {
                        if (live_in.at(s).at(i)) {
                            out.at(i) = true;
                        }
                    }
                }
                std::vector<bool> in = out;
                for (const std::uint32_t d : node.defs) {
                    if (d < local_count_) {
                        in.at(d) = false;
                    }
                }
                for (const std::uint32_t u : node.uses) {
                    if (u < local_count_) {
                        in.at(u) = true;
                    }
                }
                if (out != live_out_.at(n) || in != live_in.at(n)) {
                    live_out_.at(n) = std::move(out);
                    live_in.at(n) = std::move(in);
                    changed = true;
                }
            }
        }
    }

    void mark(std::vector<OwnershipUse>& uses) {
        for (std::size_t n = 0; n < nodes_.size(); ++n) {
            Node& node = nodes_.at(n);
            if (node.expr == nullptr) {
                continue;
            }
            std::vector<LocalRefExpr*> candidates;
            if (node.let != nullptr) {
                consider(node.expr, candidates); // 変数の初期化式
            }
            find_candidates(*node.expr, candidates, uses);
            for (LocalRefExpr* ref : candidates) {
                const Local& local = ref->local();
                const auto type = local.type();
                if (type.is_struct() || type.is_array() || type.is_list() || type.is_map() ||
                    type.is_set()) {
                    uses.push_back({ref, false});
                }
                const std::uint32_t i = local.index();
                if (!sema::Analysis::is_copyable(local.type())) {
                    // コピーできない値は必ず移す（移した後に使わないことは意味解析で確かめて
                    // ある。flatten() が作った一時変数も、一度しか使わない）
                    ref->set_move();
                    continue;
                }
                if (i >= local_count_ || pinned_.at(i) || local.is_ref() || local.is_const()) {
                    continue;
                }
                if (std::ranges::count(node.uses, i) != 1) {
                    continue; // 同じ式の中でほかにも使う
                }
                const bool redefined = std::ranges::find(node.defs, i) != node.defs.end();
                if (live_out_.at(n).at(i) && !redefined) {
                    continue; // 後で使う
                }
                if (!types_.copy_is_costly(local.type()) || types_.may_own_class(local.type())) {
                    continue;
                }
                ref->set_move();
            }
        }
    }

    // e が変数の参照なら、値を受け取る位置の候補にする。
    static void consider(Expr* e, std::vector<LocalRefExpr*>& out) {
        if (auto* ref = dyn_cast<LocalRefExpr>(e)) {
            out.push_back(ref);
        }
    }

    // e の中で、値を受け取る位置（その値をコピーして持つ所）にある変数の参照を集める。
    static void find_candidates(Expr& e, std::vector<LocalRefExpr*>& out,
                                std::vector<OwnershipUse>& uses) {
        if (isa<LambdaExpr>(e)) {
            return;
        }
        switch (e.kind()) {
            case ExprKind::Assign:
                consider(cast<AssignExpr>(&e)->value(), out);
                break;
            case ExprKind::Call:
            case ExprKind::MethodCall:
            case ExprKind::New:
            case ExprKind::StructLiteral:
            case ExprKind::ListLiteral:
            case ExprKind::EnumCase: {
                // 値として評価する子（ref 引数・メソッドを呼ぶ値は場所なので除く）
                for (const ExprSlot& slot : expr_slots(e)) {
                    if (slot.role == SlotRole::Value) {
                        consider(*slot.expr, out);
                    }
                }
                break;
            }
            case ExprKind::Invoke: {
                for (Expr* arg : cast<InvokeExpr>(&e)->args()) {
                    consider(arg, out);
                }
                break;
            }
            case ExprKind::BuiltinCall: {
                const auto* c = cast<BuiltinCallExpr>(&e);
                const auto args = c->args();
                switch (c->builtin()) {
                    case Builtin::ListPush:
                    case Builtin::SetInsert:
                    case Builtin::ListReduce:
                        consider(nth(args, 1), out);
                        break;
                    case Builtin::MapSet:
                        consider(nth(args, 1), out);
                        consider(nth(args, 2), out);
                        break;
                    case Builtin::ResultUnwrap:
                    case Builtin::ResultUnwrapErr:
                    case Builtin::ResultExpect:
                    case Builtin::ResultUnwrapOr:
                    case Builtin::OptionalUnwrap:
                    case Builtin::OptionalExpect: {
                        // 取り出し元の最後の使用なら、中身をコピーせずに移せる。
                        // 非コピー型の消費は意味解析の扱いを変えないように除外する。
                        // 既定値やメッセージの評価順も変えない。
                        Expr* const receiver = nth(args, 0);
                        if (receiver != nullptr && sema::Analysis::is_copyable(receiver->type()) &&
                            sema::Analysis::is_copyable(e.type())) {
                            consider(receiver, out);
                        }
                        break;
                    }
                    case Builtin::OptionalWrap:
                    case Builtin::Box:
                        consider(nth(args, 0), out);
                        break;
                    default:
                        break;
                }
                break;
            }
            default:
                break;
        }
        for (const ExprSlot& slot : expr_slots(e)) {
            if (slot.role == SlotRole::Borrow) {
                if (auto* ref = dyn_cast<LocalRefExpr>(*slot.expr)) {
                    uses.push_back({ref, true});
                }
            }
            find_candidates(**slot.expr, out, uses);
        }
    }
};

void mark_function(TypeInspector& types, const Function& fn, std::vector<OwnershipUse>& uses) {
    BlockStmt* body = fn.body();
    if (body == nullptr) {
        return;
    }
    const std::size_t count = fn.locals().size();
    std::vector<bool> pinned(count, false);
    for (const Local* param : fn.params()) {
        if (param->is_ref() || param->is_const_ref()) {
            pinned.at(param->index()) = true;
        }
    }
    // 先に関数全体（ラムダの本体も）から、`[ref x]` でキャプチャした変数と defer で使う変数を
    // 集める（ラムダが後ろにあっても、その前の使用を移さないように）。
    {
        std::vector<LambdaExpr*> lambdas;
        Unit probe{types, count, pinned};
        probe.run(*body, lambdas, nullptr);
        for (std::size_t i = 0; i < lambdas.size(); ++i) {
            Unit inner{types, count, pinned};
            inner.run(*lambdas.at(i)->body(), lambdas, nullptr);
        }
    }
    std::vector<LambdaExpr*> lambdas;
    Unit unit{types, count, pinned};
    unit.run(*body, lambdas, &uses);
    for (std::size_t i = 0; i < lambdas.size(); ++i) {
        const LambdaExpr* lambda = lambdas.at(i);
        // ラムダの中では、キャプチャした変数はラムダが持つコピー（const）なので移さない
        std::vector<bool> inner_pinned = pinned;
        for (const Capture& c : lambda->captures()) {
            if (c.local->index() < count) {
                inner_pinned.at(c.local->index()) = true;
            }
        }
        Unit inner{types, count, inner_pinned};
        inner.run(*lambda->body(), lambdas, &uses);
    }
}

} // namespace

bool is_copyable(Type type) {
    return sema::Analysis::is_copyable(type);
}

bool is_movable_type(const Module& module, Type type) {
    if (!sema::Analysis::is_copyable(type)) {
        return true; // コピーできない値は、移すしかない
    }
    TypeInspector types{module};
    return types.copy_is_costly(type) && !types.may_own_class(type);
}

void mark_last_uses(Module& module) { // NOLINT(misc-const-correctness): 式に印を付ける
    TypeInspector types{module};
    module.ownership_uses.clear();
    for (const Function* fn : module.functions()) {
        mark_function(types, *fn, module.ownership_uses);
    }
    for (const Struct* st : module.structs()) {
        for (const Function* fn : st->methods()) {
            mark_function(types, *fn, module.ownership_uses);
        }
    }
}

} // namespace kirx::kir
