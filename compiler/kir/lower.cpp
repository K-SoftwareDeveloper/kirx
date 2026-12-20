#include "kir/lower.hpp"

#include "i18n/i18n.hpp"
#include "kir/flatten.hpp"
#include "kir/last_use.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::kir {

namespace {

// 前提（意味解析がエラーなく終わっていること）が崩れていた。kirx のバグなので異常終了する。
[[noreturn]] void bug(std::string_view message) {
    const std::string text =
        i18n::tr("kirx の内部エラー（AST → KIR の変換）: ") + std::string{message} + "\n";
    std::fputs(text.c_str(), stderr);
    std::abort();
}

const ast::Expr* strip_parens(const ast::Expr* expr) {
    while (const auto* paren = ast::dyn_cast<ast::ParenExpr>(expr)) {
        expr = paren->inner();
    }
    return expr;
}

BinaryOp lower_op(ast::BinaryOp op) {
    switch (op) {
        case ast::BinaryOp::Add:
            return BinaryOp::Add;
        case ast::BinaryOp::Sub:
            return BinaryOp::Sub;
        case ast::BinaryOp::Mul:
            return BinaryOp::Mul;
        case ast::BinaryOp::Div:
            return BinaryOp::Div;
        case ast::BinaryOp::Rem:
            return BinaryOp::Rem;
        case ast::BinaryOp::Shl:
            return BinaryOp::Shl;
        case ast::BinaryOp::Shr:
            return BinaryOp::Shr;
        case ast::BinaryOp::BitAnd:
            return BinaryOp::BitAnd;
        case ast::BinaryOp::BitOr:
            return BinaryOp::BitOr;
        case ast::BinaryOp::BitXor:
            return BinaryOp::BitXor;
        case ast::BinaryOp::Eq:
            return BinaryOp::Eq;
        case ast::BinaryOp::Ne:
            return BinaryOp::Ne;
        case ast::BinaryOp::Lt:
            return BinaryOp::Lt;
        case ast::BinaryOp::Le:
            return BinaryOp::Le;
        case ast::BinaryOp::Gt:
            return BinaryOp::Gt;
        case ast::BinaryOp::Ge:
            return BinaryOp::Ge;
        case ast::BinaryOp::LogicalAnd:
            return BinaryOp::LogicalAnd;
        case ast::BinaryOp::LogicalOr:
            return BinaryOp::LogicalOr;
        case ast::BinaryOp::Coalesce:
            break; // 組み込み関数の呼び出しにする（Lowerer::lower_expr_unchecked）
    }
    std::abort();
}

class Lowerer {
public:
    Lowerer(Module& module, const sema::Analysis& analysis)
        : module_(module), analysis_(analysis) {}

    void run() {
        std::vector<ModuleInfo> modules;
        modules.reserve(analysis_.module_count());
        for (std::uint32_t i = 0; i < analysis_.module_count(); ++i) {
            modules.push_back({
                .path = analysis_.module_path(i),
                .imports = analysis_.module_imports(i),
                .cpp_includes = analysis_.module_cpp_includes(i),
            });
        }
        module_.set_modules(std::move(modules));
        // 関数どうしは互いに呼び合えるので、先にすべての Function と Struct を作る
        for (const auto& st : analysis_.structs()) {
            declare_struct(*st);
        }
        for (const auto& en : analysis_.enums()) {
            declare_enum(*en);
        }
        for (const auto& st : analysis_.structs()) {
            Struct& kst = *structs_.at(st.get());
            if (st->base() != nullptr) {
                kst.set_base(structs_.at(st->base()));
            }
            std::vector<const Struct*> interfaces;
            for (const sema::Struct* iface : st->interfaces()) {
                interfaces.push_back(structs_.at(iface));
            }
            kst.set_interfaces(arena().copy(interfaces));
        }
        for (const auto& fn : analysis_.functions()) {
            if (fn->is_duplicate()) {
                bug(i18n::tr("同じ名前の関数が 2 つある"));
            }
            module_.add_function(declare_function(*fn));
        }
        for (const auto& st : analysis_.structs()) {
            for (const sema::Field* field : st->fields()) {
                lower_default(*field);
            }
            for (const sema::Field* field : st->static_fields()) {
                lower_default(*field);
            }
        }
        for (const auto& fn : analysis_.functions()) {
            lower_function(*fn, *functions_.at(fn.get()));
        }
        for (const auto& st : analysis_.structs()) {
            for (const auto& method : st->methods()) {
                lower_function(*method, *functions_.at(method.get()));
            }
        }
    }

private:
    // Lowerer は lower() の間だけ使う短命なオブジェクトで、コピーも代入もしない
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    Module& module_;
    const sema::Analysis& analysis_;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    std::unordered_map<const sema::Function*, Function*> functions_;
    std::unordered_map<const sema::Struct*, Struct*> structs_;
    std::unordered_map<const sema::Field*, Field*> fields_;
    // 変換中の関数の Local（sema::Variable::index() の順）。
    std::vector<const Local*> locals_;
    const sema::Function* function_ = nullptr;
    // 変換中の関数の ChainExpr の数（ChainExpr::id() に使う）。
    std::uint32_t chain_count_ = 0;
    // 変換中のラムダの戻り値の型（外側から順）。
    std::vector<Type> lambda_returns_;

    ast::Arena& arena() { return module_.arena(); }

    template <typename T, typename... Args>
    T* make(Args&&... args) {
        return arena().make<T>(std::forward<Args>(args)...);
    }

    static Type checked(Type type, std::string_view what) {
        if (type.is_error()) {
            bug(std::string{what} + i18n::tr("の型が決まっていない"));
        }
        return type;
    }

    // -----------------------------------------------------------------------
    // 宣言
    // -----------------------------------------------------------------------

    Function* declare_function(const sema::Function& fn) {
        const Type ret = checked(fn.return_type(), i18n::tr("関数の戻り値"));
        // トップレベルの関数の名前には、モジュールを表す文字列を付ける（ほかのモジュールの同じ
        // 名前の関数と重ならないように。メソッドは struct の中なので付けない）
        const std::string name =
            fn.is_method() ? std::string{fn.name()}
                           : sema::Analysis::module_prefix(analysis_.module_path(fn.module())) +
                                 std::string{fn.name()};
        auto* kfn =
            arena().make<Function>(arena().copy(name), ret, fn.decl().span(), fn.overload_index());
        kfn->set_type_params(arena().copy(fn.type_params()));
        kfn->set_module(fn.module());
        kfn->set_noalloc(fn.decl().modifiers().noalloc);
        if (fn.is_extern()) {
            kfn->set_cpp_name(arena().copy(fn.is_method() ? std::string{fn.name()}
                                                          : sema::Analysis::cpp_name(fn.decl())));
            kfn->set_constant(fn.decl().is_constant());
        }
        functions_.emplace(&fn, kfn);
        return kfn;
    }

    void declare_struct(const sema::Struct& st) {
        auto* kst =
            make<Struct>(arena().copy(st.name()), st.type(), st.is_interface(), st.decl().span());
        kst->set_unique(st.is_unique());
        kst->set_shared(st.is_shared());
        if (st.is_extern()) {
            kst->set_cpp_name(arena().copy(sema::Analysis::cpp_name(st.decl())));
        }
        structs_.emplace(&st, kst);
        const auto make_fields = [&](const std::vector<const sema::Field*>& fields) {
            std::vector<Field*> result;
            result.reserve(fields.size());
            for (const sema::Field* field : fields) {
                auto* kf = make<Field>(
                    arena().copy(field->name()), checked(field->type(), i18n::tr("フィールド")),
                    field->is_static(), field->index(), field->decl().span, field->is_weak());
                kf->set_owner(*kst);
                fields_.emplace(field, kf);
                result.push_back(kf);
            }
            return arena().copy(result);
        };
        const std::span<Field*> fields = make_fields(st.fields());
        const std::span<Field*> static_fields = make_fields(st.static_fields());
        std::vector<Function*> methods;
        for (const auto& method : st.methods()) {
            Function* kfn = declare_function(*method);
            kfn->set_method(*kst, method->is_static(), method->is_const(), method->op());
            kfn->set_kind(method->kind());
            kfn->set_virtual(method->is_virtual(), method->is_override());
            methods.push_back(kfn);
        }
        kst->set_members(fields, static_fields, arena().copy(methods));
        std::vector<std::uint8_t> value_params;
        for (const bool v : st.value_params()) {
            value_params.push_back(v ? 1 : 0);
        }
        kst->set_value_params(arena().copy(value_params));
        kst->set_module(st.module());
        module_.add_struct(kst);
    }

    void declare_enum(const sema::Enum& en) {
        std::vector<EnumCase> cases;
        cases.reserve(en.cases().size());
        for (const auto& c : en.cases()) {
            std::vector<EnumField> fields;
            fields.reserve(c->fields().size());
            for (std::size_t i = 0; i < c->fields().size(); ++i) {
                fields.push_back({.type = checked(c->fields().at(i), i18n::tr("ケースの値")),
                                  .boxed = c->boxed().at(i)});
            }
            cases.push_back({.name = arena().copy(c->name()), .fields = arena().copy(fields)});
        }
        Enum* ken =
            make<Enum>(arena().copy(en.name()), en.type(), arena().copy(cases), en.decl().span());
        ken->set_module(en.module());
        module_.add_enum(ken);
    }

    void lower_default(const sema::Field& field) {
        if (const ast::Expr* value = field.default_value()) {
            function_ = nullptr;
            locals_.clear();
            chain_count_ = 0;
            field_of(field).set_default_value(lower_expr(*value));
        }
    }

    Field& field_of(const sema::Field& field) const {
        const auto it = fields_.find(&field);
        if (it == fields_.end()) {
            bug(i18n::tr("フィールドが見つからない"));
        }
        return *it->second;
    }

    const Function& function_of(const sema::Function& fn) const {
        const auto it = functions_.find(&fn);
        if (it == functions_.end()) {
            bug(i18n::tr("呼び出す関数が見つからない"));
        }
        return *it->second;
    }

    // -----------------------------------------------------------------------
    // 関数
    // -----------------------------------------------------------------------

    void lower_function(const sema::Function& fn, Function& kfn) {
        function_ = &fn;
        locals_.clear();
        chain_count_ = 0;
        for (const sema::Variable* var : fn.variables()) {
            if (var->name().name.empty()) {
                bug(i18n::tr("名前のない変数がある"));
            }
            locals_.push_back(make<Local>(arena().copy(var->name().name),
                                          checked(var->type(), i18n::tr("変数")), var->is_param(),
                                          var->index(), var->name().span, var->is_const(),
                                          var->is_ref(), var->is_const_ref()));
        }
        kfn.set_locals(arena().copy(locals_), fn.params().size());

        const ast::BlockStmt* body = fn.decl().body();
        if (body == nullptr && fn.owner() != nullptr && fn.owner()->is_interface()) {
            return; // interface のメソッドは宣言だけ
        }
        if (fn.is_extern()) {
            return; // C++ の関数は宣言だけ（C++ 生成でラッパーを作る）
        }
        if (body == nullptr) {
            bug(i18n::tr("関数の本体がない"));
        }
        std::span<const ast::Stmt* const> stmts = body->stmts();
        if (const ast::CallExpr* super = super_call(stmts)) {
            lower_super(*super, kfn);
            stmts = stmts.subspan(1);
        }
        std::vector<Stmt*> lowered;
        lowered.reserve(stmts.size());
        for (const ast::Stmt* stmt : stmts) {
            lowered.push_back(lower_stmt(*stmt));
        }
        kfn.set_body(make<BlockStmt>(body->span(), arena().copy(lowered)));
        function_ = nullptr;
    }

    // コンストラクタの最初の文が `super(...)` なら、その呼び出し。
    const ast::CallExpr* super_call(std::span<const ast::Stmt* const> stmts) const {
        if (stmts.empty()) {
            return nullptr;
        }
        const auto* first = ast::dyn_cast<ast::ExprStmt>(stmts.front());
        const auto* call = first != nullptr ? ast::dyn_cast<ast::CallExpr>(first->expr()) : nullptr;
        if (call == nullptr || analysis_.super_call_of(*call) == nullptr) {
            return nullptr;
        }
        return call;
    }

    void lower_super(const ast::CallExpr& call, Function& kfn) {
        const sema::Analysis::Construction& c = *analysis_.super_call_of(call);
        if (c.constructor != nullptr) {
            const CallArgs args = lower_call_args(call, *c.constructor);
            kfn.set_super(&function_of(*c.constructor), args.args, {});
            return;
        }
        std::vector<FieldValue> values;
        std::size_t i = 0;
        for (const ast::Expr* arg : call.args()) {
            values.push_back({.field = &field_of(*c.fields.at(i)), .value = lower_expr(*arg)});
            ++i;
        }
        kfn.set_super(nullptr, {}, arena().copy(values));
    }

    const Local& local_of(const sema::Variable& var) const {
        if (&var.owner() != function_ || var.index() >= locals_.size()) {
            bug(i18n::tr("ほかの関数の変数を参照している"));
        }
        return *locals_.at(var.index());
    }

    // -----------------------------------------------------------------------
    // 文
    // -----------------------------------------------------------------------

    BlockStmt* lower_block(const ast::BlockStmt& block) {
        std::vector<Stmt*> stmts;
        stmts.reserve(block.stmts().size());
        for (const ast::Stmt* stmt : block.stmts()) {
            stmts.push_back(lower_stmt(*stmt));
        }
        return make<BlockStmt>(block.span(), arena().copy(stmts));
    }

    // if の枝やループの本体。ブロックでなければ、その文だけを含むブロックで包む。
    BlockStmt* lower_as_block(const ast::Stmt* stmt) {
        if (stmt == nullptr) {
            bug(i18n::tr("文がない"));
        }
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(stmt)) {
            return lower_block(*block);
        }
        const std::vector<Stmt*> stmts{lower_stmt(*stmt)};
        return make<BlockStmt>(stmt->span(), arena().copy(stmts));
    }

    Stmt* lower_stmt(const ast::Stmt& stmt) {
        switch (stmt.kind()) {
            case ast::StmtKind::Block:
                return lower_block(*ast::cast<ast::BlockStmt>(&stmt));
            case ast::StmtKind::Expr: {
                const ast::Expr& e = *ast::cast<ast::ExprStmt>(&stmt)->expr();
                if (const auto* match = ast::dyn_cast<ast::MatchExpr>(&e)) {
                    const Local* result = nullptr;
                    const std::vector<Stmt*> stmts = lower_match_stmts(*match, result);
                    return make<BlockStmt>(stmt.span(), arena().copy(stmts));
                }
                return make<ExprStmt>(stmt.span(), lower_expr(e));
            }
            case ast::StmtKind::VarDecl:
                return lower_var_decl(*ast::cast<ast::VarDeclStmt>(&stmt));
            case ast::StmtKind::If: {
                const auto& s = *ast::cast<ast::IfStmt>(&stmt);
                if (s.binding() != nullptr) {
                    return lower_if_binding(s);
                }
                Expr* cond = lower_expr(*s.cond());
                BlockStmt* then_branch = lower_as_block(s.then_branch());
                BlockStmt* else_branch =
                    s.else_branch() != nullptr ? lower_as_block(s.else_branch()) : nullptr;
                return make<IfStmt>(stmt.span(), cond, then_branch, else_branch);
            }
            case ast::StmtKind::While: {
                const auto& s = *ast::cast<ast::WhileStmt>(&stmt);
                Expr* cond = lower_expr(*s.cond());
                return make<LoopStmt>(stmt.span(), cond, lower_as_block(s.body()), nullptr);
            }
            case ast::StmtKind::For:
                return lower_for(*ast::cast<ast::ForStmt>(&stmt));
            case ast::StmtKind::ForIn:
                return lower_for_in(*ast::cast<ast::ForInStmt>(&stmt));
            case ast::StmtKind::Return: {
                const ast::Expr* value = ast::cast<ast::ReturnStmt>(&stmt)->value();
                return make<ReturnStmt>(stmt.span(),
                                        value != nullptr ? lower_expr(*value) : nullptr);
            }
            case ast::StmtKind::Break:
                return make<BreakStmt>(stmt.span());
            case ast::StmtKind::Continue:
                return make<ContinueStmt>(stmt.span());
            case ast::StmtKind::Defer:
                return make<DeferStmt>(stmt.span(),
                                       lower_as_block(ast::cast<ast::DeferStmt>(&stmt)->body()));
            case ast::StmtKind::Unsafe:
                // unsafe は意味解析の検査だけに使う（C++ では普通のブロック）
                return lower_block(*ast::cast<ast::UnsafeStmt>(&stmt)->body());
        }
        std::abort();
    }

    // -----------------------------------------------------------------------
    // match
    // -----------------------------------------------------------------------

    // 照合する値の中の位置（ケースの値を順にたどる道筋）。
    struct PathStep {
        std::uint32_t case_index;
        std::uint32_t field_index;
        Type type;
    };

    // holder から steps をたどった値の式（使う所ごとに新しく作る）。
    Expr* path_expr(source::Span span, const Local& holder, std::span<const PathStep> steps) {
        Expr* value = make<LocalRefExpr>(span, holder);
        for (const PathStep& step : steps) {
            value = make<CaseFieldExpr>(span, step.type, value, step.case_index, step.field_index);
        }
        return value;
    }

    // パターンが照合するケース（enum のケースか、Result の Ok / Err）。
    struct PatternCase {
        std::uint32_t index;
        // ケースが持つ値の型。
        std::vector<Type> fields;
    };

    // pattern がケースのパターンなら、そのケース。value は照合する値の型。
    std::optional<PatternCase> pattern_case(const ast::Pattern& pattern, Type value) const {
        if (const sema::EnumCase* c = analysis_.pattern_case_of(pattern)) {
            return PatternCase{.index = c->index(), .fields = c->fields()};
        }
        if (const std::optional<std::uint32_t> index = analysis_.result_pattern_case_of(pattern)) {
            std::vector<Type> fields;
            if (*index != 0) {
                fields.push_back(value.key());
            } else if (!value.element().is_void()) {
                fields.push_back(value.element());
            }
            return PatternCase{.index = *index, .fields = std::move(fields)};
        }
        return std::nullopt;
    }

    // holder から steps をたどった値の型。
    static Type path_type(const Local& holder, std::span<const PathStep> steps) {
        return steps.empty() ? holder.type() : steps.back().type;
    }

    // パターンに当てはまるかを調べる式。何にでも当てはまるなら nullptr。
    Expr* pattern_test(const ast::Pattern& pattern, const Local& holder,
                       std::vector<PathStep>& steps) {
        const source::Span span = pattern.span();
        if (const auto* literal = ast::dyn_cast<ast::LiteralPattern>(&pattern)) {
            return make<BinaryExpr>(span, Type{TypeKind::Bool}, BinaryOp::Eq,
                                    path_expr(span, holder, steps), lower_expr(*literal->value()));
        }
        const std::optional<PatternCase> c = pattern_case(pattern, path_type(holder, steps));
        if (!c) {
            return nullptr; // `_` と変数
        }
        Expr* test = make<CaseTestExpr>(span, path_expr(span, holder, steps), c->index);
        if (const auto* case_pattern = ast::dyn_cast<ast::CasePattern>(&pattern)) {
            std::uint32_t i = 0;
            for (const ast::Pattern* arg : case_pattern->args()) {
                steps.push_back({
                    .case_index = c->index,
                    .field_index = i,
                    .type = checked(c->fields.at(i), i18n::tr("ケースの値")),
                });
                if (Expr* inner = pattern_test(*arg, holder, steps)) {
                    test = make<BinaryExpr>(span, Type{TypeKind::Bool}, BinaryOp::LogicalAnd, test,
                                            inner);
                }
                steps.pop_back();
                ++i;
            }
        }
        return test;
    }

    // パターンが取り出す変数を宣言する文を stmts に加える。
    void pattern_bindings(const ast::Pattern& pattern, const Local& holder,
                          std::vector<PathStep>& steps, std::vector<Stmt*>& stmts) {
        const source::Span span = pattern.span();
        if (const sema::Variable* var = analysis_.pattern_var_of(pattern)) {
            stmts.push_back(make<LetStmt>(span, local_of(*var), path_expr(span, holder, steps)));
            return;
        }
        const auto* case_pattern = ast::dyn_cast<ast::CasePattern>(&pattern);
        const std::optional<PatternCase> c = pattern_case(pattern, path_type(holder, steps));
        if (case_pattern == nullptr || !c) {
            return;
        }
        std::uint32_t i = 0;
        for (const ast::Pattern* arg : case_pattern->args()) {
            steps.push_back({
                .case_index = c->index,
                .field_index = i,
                .type = checked(c->fields.at(i), i18n::tr("ケースの値")),
            });
            pattern_bindings(*arg, holder, steps, stmts);
            steps.pop_back();
            ++i;
        }
    }

    // `match (v) { p1 => a, p2 => b, _ => c }`
    //   → `{ let holder = v; let result; if (p1 に当てはまる) { result = a } else if (...) ... }`
    // 最後の腕は調べない（意味解析で、どれかの腕に当てはまることを確かめている）。
    // 文として書いた match は文の並び、式として書いた match は SeqExpr にする。
    std::vector<Stmt*> lower_match_stmts(const ast::MatchExpr& expr, const Local*& result) {
        const sema::Analysis::Match* match = analysis_.match_of(expr);
        if (match == nullptr) {
            bug(i18n::tr("match に変数が対応していない"));
        }
        const source::Span span = expr.span();
        const Local& holder = local_of(*match->holder);
        result = match->result != nullptr ? &local_of(*match->result) : nullptr;
        std::vector<Stmt*> stmts{make<LetStmt>(span, holder, lower_expr(*expr.subject()))};
        if (result != nullptr) {
            stmts.push_back(make<LetStmt>(span, *result, nullptr));
        }
        BlockStmt* rest = nullptr;
        bool last = true;
        for (const ast::MatchArm& arm : expr.arms() | std::views::reverse) {
            std::vector<PathStep> steps;
            std::vector<Stmt*> body;
            pattern_bindings(*arm.pattern, holder, steps, body);
            if (arm.block != nullptr) {
                const BlockStmt* block = lower_block(*arm.block);
                body.insert(body.end(), block->stmts().begin(), block->stmts().end());
            } else if (result != nullptr) {
                body.push_back(
                    make<ExprStmt>(arm.value->span(),
                                   make<AssignExpr>(arm.value->span(),
                                                    make<LocalRefExpr>(arm.value->span(), *result),
                                                    lower_expr(*arm.value))));
            } else {
                body.push_back(make<ExprStmt>(arm.value->span(), lower_expr(*arm.value)));
            }
            auto* block = make<BlockStmt>(arm.span, arena().copy(body));
            Expr* test = last ? nullptr : pattern_test(*arm.pattern, holder, steps);
            last = false;
            if (test == nullptr) {
                rest = block;
                continue;
            }
            const std::vector<Stmt*> chain{make<IfStmt>(arm.span, test, block, rest)};
            rest = make<BlockStmt>(arm.span, arena().copy(chain));
        }
        if (rest != nullptr) {
            stmts.insert(stmts.end(), rest->stmts().begin(), rest->stmts().end());
        }
        return stmts;
    }

    // `x?`（x が Result）
    //   → `{ let h = x; if (!is_ok(h)) { return Err(error(h)); } }` の後の `value(h)`
    // `x?`（x が `T?`）
    //   → `{ let h = x; if (!has_value(h)) { return null; } }` の後の `value(h)`
    Expr* lower_try(const ast::TryExpr& expr) {
        const sema::Variable* var = analysis_.try_holder_of(expr);
        if (var == nullptr || function_ == nullptr) {
            bug(i18n::tr("`?` に変数が対応していない"));
        }
        const source::Span span = expr.span();
        const Local& holder = local_of(*var);
        const Type type = holder.type();
        const Type ret = lambda_returns_.empty()
                             ? checked(function_->return_type(), i18n::tr("関数の戻り値"))
                             : lambda_returns_.back();
        const auto ref = [&] { return make<LocalRefExpr>(span, holder); };
        Expr* ok = nullptr;
        Expr* returned = nullptr;
        Expr* value = nullptr;
        if (type.is_result()) {
            ok = make<CaseTestExpr>(span, ref(), 0U);
            const std::vector<Expr*> err{make<CaseFieldExpr>(span, type.key(), ref(), 1U, 0U)};
            returned = make<EnumCaseExpr>(span, ret, 1U, arena().copy(err));
            if (!type.element().is_void()) {
                value = make<CaseFieldExpr>(span, type.element(), ref(), 0U, 0U);
            }
        } else {
            ok = builtin(span, Type{TypeKind::Bool}, Builtin::OptionalHasValue, {ref()});
            returned = builtin(span, ret, Builtin::OptionalNone, {});
            value = builtin(span, type.element(), Builtin::OptionalValue, {ref()});
        }
        const std::vector<Stmt*> early{make<ReturnStmt>(span, returned)};
        const std::vector<Stmt*> stmts{
            make<LetStmt>(span, holder, lower_expr(*expr.operand())),
            make<IfStmt>(span, make<UnaryExpr>(span, UnaryOp::Not, ok),
                         make<BlockStmt>(span, arena().copy(early)), nullptr),
        };
        return make<SeqExpr>(span, type_of(expr), arena().copy(stmts), value);
    }

    Expr* lower_match(const ast::MatchExpr& expr) {
        const Local* result = nullptr;
        const std::vector<Stmt*> stmts = lower_match_stmts(expr, result);
        return make<SeqExpr>(expr.span(), type_of(expr), arena().copy(stmts),
                             result != nullptr ? make<LocalRefExpr>(expr.span(), *result)
                                               : nullptr);
    }

    Stmt* lower_var_decl(const ast::VarDeclStmt& stmt) {
        const sema::Variable* var = analysis_.variable_of(stmt);
        if (var == nullptr) {
            bug(i18n::tr("変数の宣言に変数が対応していない"));
        }
        // 初期化式は変数の宣言より前に変換する（`int x = x;` の右辺は外側の x）
        Expr* init = stmt.init() != nullptr ? lower_expr(*stmt.init()) : nullptr;
        return make<LetStmt>(stmt.span(), local_of(*var), init);
    }

    // `if (T x = opt) A else B`
    //   → `{ let holder = opt; if (has_value(holder)) { let x = value(holder); A } else B }`
    Stmt* lower_if_binding(const ast::IfStmt& stmt) {
        const sema::Analysis::IfBinding* binding = analysis_.if_binding_of(stmt);
        if (binding == nullptr) {
            bug(i18n::tr("`if (T x = ...)` に変数が対応していない"));
        }
        const source::Span span = stmt.span();
        const Local& holder = local_of(*binding->holder);
        const Local& var = local_of(*binding->var);
        Stmt* let_holder = make<LetStmt>(span, holder, lower_expr(*stmt.cond()));
        Expr* has_value = builtin(span, Type{TypeKind::Bool}, Builtin::OptionalHasValue,
                                  {make<LocalRefExpr>(span, holder)});
        Expr* value =
            builtin(span, var.type(), Builtin::OptionalValue, {make<LocalRefExpr>(span, holder)});

        const BlockStmt* then_block = lower_as_block(stmt.then_branch());
        std::vector<Stmt*> then_stmts{make<LetStmt>(span, var, value)};
        then_stmts.insert(then_stmts.end(), then_block->stmts().begin(), then_block->stmts().end());
        BlockStmt* else_branch =
            stmt.else_branch() != nullptr ? lower_as_block(stmt.else_branch()) : nullptr;
        auto* if_stmt = make<IfStmt>(span, has_value,
                                     make<BlockStmt>(then_block->span(), arena().copy(then_stmts)),
                                     else_branch);
        const std::vector<Stmt*> stmts{let_holder, if_stmt};
        return make<BlockStmt>(span, arena().copy(stmts));
    }

    // `for (init; cond; step) body` → `{ init; loop(cond, step) { body } }`
    Stmt* lower_for(const ast::ForStmt& stmt) {
        Stmt* init = stmt.init() != nullptr ? lower_stmt(*stmt.init()) : nullptr;
        Expr* cond = stmt.cond() != nullptr ? lower_expr(*stmt.cond()) : nullptr;
        Expr* step = stmt.step() != nullptr ? lower_expr(*stmt.step()) : nullptr;
        auto* loop = make<LoopStmt>(stmt.span(), cond, lower_as_block(stmt.body()), step);
        if (init == nullptr) {
            return loop;
        }
        const std::vector<Stmt*> stmts{init, loop};
        return make<BlockStmt>(stmt.span(), arena().copy(stmts));
    }

    // 範囲:   `for (T x in a..b) body`
    //   → `{ let r = a; let end = b; loop(r < end, ++r) { let x = r; body } }`
    // リスト: `for (T x in xs) body`
    //   → `{ let list = xs; let i = 0; loop(i < len(list), ++i) { let x = list[i]; body } }`
    Stmt* lower_for_in(const ast::ForInStmt& stmt) {
        const sema::Analysis::ForInVariables* vars = analysis_.for_in_of(stmt);
        if (vars == nullptr) {
            bug(i18n::tr("範囲 for に変数が対応していない"));
        }
        const source::Span span = stmt.span();
        const Local& var = local_of(*vars->var);
        const Local& first = local_of(*vars->first);
        const Local& second = local_of(*vars->second);
        const auto ref = [&](const Local& local) { return make<LocalRefExpr>(span, local); };

        std::vector<Stmt*> outer;
        Expr* cond = nullptr;
        Expr* step = nullptr;
        Expr* current = nullptr;
        if (stmt.range_end() != nullptr) {
            outer.push_back(make<LetStmt>(span, first, lower_expr(*stmt.iterable())));
            outer.push_back(make<LetStmt>(span, second, lower_expr(*stmt.range_end())));
            cond =
                make<BinaryExpr>(span, Type{TypeKind::Bool}, BinaryOp::Lt, ref(first), ref(second));
            step = make<IncDecExpr>(span, true, true, ref(first));
            current = ref(first);
        } else {
            const Type index_type{TypeKind::I32};
            Expr* iterable = lower_expr(*stmt.iterable());
            if (iterable->type().is_set()) {
                // 集合は要素のリストにしてから取り出す
                iterable = builtin(span, first.type(), Builtin::SetItems, {iterable});
            } else if (iterable->type().is_map()) {
                // 辞書は、キーのリストと値のリストにしてから取り出す
                if (vars->map == nullptr || vars->values == nullptr) {
                    bug(i18n::tr("辞書の範囲 for に変数が対応していない"));
                }
                const Local& map = local_of(*vars->map);
                outer.push_back(make<LetStmt>(span, map, iterable));
                outer.push_back(make<LetStmt>(
                    span, local_of(*vars->values),
                    builtin(span, local_of(*vars->values).type(), Builtin::MapValues, {ref(map)})));
                iterable = builtin(span, first.type(), Builtin::MapKeys, {ref(map)});
            }
            outer.push_back(make<LetStmt>(span, first, iterable));
            outer.push_back(make<LetStmt>(span, second, int_const(span, index_type, 0, false)));
            const std::vector<Expr*> len_args{ref(first)};
            Expr* len =
                make<BuiltinCallExpr>(span, index_type, Builtin::ListLen, arena().copy(len_args));
            cond = make<BinaryExpr>(span, Type{TypeKind::Bool}, BinaryOp::Lt, ref(second), len);
            step = make<IncDecExpr>(span, true, true, ref(second));
            current = make<IndexExpr>(span, first.type().element(), ref(first), ref(second), false);
        }

        const BlockStmt* body = lower_as_block(stmt.body());
        std::vector<Stmt*> inner;
        if (vars->tuple_pair) {
            // `auto (i, x)`: 要素のタプルの .0 と .1
            const Local& value = local_of(*vars->value_var);
            inner.push_back(
                make<LetStmt>(span, var, make<TupleFieldExpr>(span, var.type(), current, 0U)));
            Expr* again =
                make<IndexExpr>(span, first.type().element(), ref(first), ref(second), false);
            inner.push_back(
                make<LetStmt>(span, value, make<TupleFieldExpr>(span, value.type(), again, 1U)));
        } else {
            inner.push_back(make<LetStmt>(span, var, current));
        }
        if (vars->value_var != nullptr && !vars->tuple_pair) {
            const Local& values = local_of(*vars->values);
            inner.push_back(make<LetStmt>(
                span, local_of(*vars->value_var),
                make<IndexExpr>(span, values.type().element(), ref(values), ref(second), false)));
        }
        inner.insert(inner.end(), body->stmts().begin(), body->stmts().end());
        auto* loop =
            make<LoopStmt>(span, cond, make<BlockStmt>(body->span(), arena().copy(inner)), step);
        outer.push_back(loop);
        return make<BlockStmt>(span, arena().copy(outer));
    }

    // -----------------------------------------------------------------------
    // 式
    // -----------------------------------------------------------------------

    Type type_of(const ast::Expr& expr) const {
        const std::optional<Type> type = analysis_.type_of(expr);
        if (!type) {
            bug(i18n::tr("式の型が記録されていない"));
        }
        return checked(*type, i18n::tr("式"));
    }

    // expr を変換する。変換した式の型が、意味解析で決めた型と同じであることも確かめる。
    // `T?` の値が要る所に置いた T の式は、`T?` の値にする。
    Expr* lower_expr(const ast::Expr& expr) {
        Expr* result = lower_expr_unchecked(expr);
        if (result->type() != type_of(expr)) {
            bug(i18n::tr("変換した式の型が意味解析の結果と違う"));
        }
        if (const std::optional<sema::Type> callback = analysis_.c_callback_of(expr)) {
            // トップレベルの関数を C の関数ポインタとして使う
            result = make<FunctionRefExpr>(expr.span(), checked(*callback, i18n::tr("式")),
                                           kir::cast<FunctionRefExpr>(result)->function());
        }
        if (const std::optional<sema::Type> box = analysis_.box_of(expr)) {
            result = builtin(expr.span(), checked(*box, i18n::tr("式")), Builtin::Box, {result});
        }
        if (const std::optional<sema::Type> wrap = analysis_.optional_wrap_of(expr)) {
            return builtin(expr.span(), checked(*wrap, i18n::tr("式")), Builtin::OptionalWrap,
                           {result});
        }
        return result;
    }

    // `x == null` → `!has_value(x)`、`x != null` → `has_value(x)`。null との比較でなければ
    // nullptr。
    Expr* lower_null_comparison(const ast::BinaryExpr& expr) {
        const bool eq = expr.op() == ast::BinaryOp::Eq;
        if (!eq && expr.op() != ast::BinaryOp::Ne) {
            return nullptr;
        }
        const bool null_lhs = ast::isa<ast::NullLiteralExpr>(*strip_parens(expr.lhs()));
        const bool null_rhs = ast::isa<ast::NullLiteralExpr>(*strip_parens(expr.rhs()));
        if (null_lhs == null_rhs) {
            return nullptr; // `null == null` は意味解析でエラーになる
        }
        Expr* value = lower_expr(null_lhs ? *expr.rhs() : *expr.lhs());
        if (value->type().is_pointer() || value->type().is_c_function()) {
            // 生ポインタは C++ の nullptr と比べる
            Expr* null = builtin(expr.span(), value->type(), Builtin::OptionalNone, {});
            return make<BinaryExpr>(expr.span(), Type{TypeKind::Bool},
                                    eq ? BinaryOp::Eq : BinaryOp::Ne, value, null);
        }
        Expr* has_value =
            builtin(expr.span(), Type{TypeKind::Bool}, Builtin::OptionalHasValue, {value});
        return eq ? make<UnaryExpr>(expr.span(), UnaryOp::Not, has_value) : has_value;
    }

    Expr* builtin(source::Span span, Type type, Builtin which, std::initializer_list<Expr*> args) {
        const std::vector<Expr*> list{args};
        return make<BuiltinCallExpr>(span, type, which, arena().copy(list));
    }

    Expr* lower_expr_unchecked(const ast::Expr& expr) {
        switch (expr.kind()) {
            case ast::ExprKind::IntegerLiteral:
                return int_const(expr.span(), type_of(expr),
                                 ast::cast<ast::IntegerLiteralExpr>(&expr)->value(), false);
            case ast::ExprKind::FloatLiteral:
                return float_const(expr.span(), type_of(expr),
                                   ast::cast<ast::FloatLiteralExpr>(&expr)->value());
            case ast::ExprKind::CharLiteral:
                return make<CharConstExpr>(expr.span(),
                                           ast::cast<ast::CharLiteralExpr>(&expr)->value());
            case ast::ExprKind::BoolLiteral:
                return make<BoolConstExpr>(expr.span(),
                                           ast::cast<ast::BoolLiteralExpr>(&expr)->value());
            case ast::ExprKind::NullLiteral:
                return builtin(expr.span(), type_of(expr), Builtin::OptionalNone, {});
            case ast::ExprKind::StringLiteral:
                return make<StringConstExpr>(
                    expr.span(), arena().copy(ast::cast<ast::StringLiteralExpr>(&expr)->value()));
            case ast::ExprKind::Name:
                return lower_name(*ast::cast<ast::NameExpr>(&expr));
            case ast::ExprKind::Paren:
                return lower_expr(*ast::cast<ast::ParenExpr>(&expr)->inner());
            case ast::ExprKind::Unary:
                return lower_unary(*ast::cast<ast::UnaryExpr>(&expr));
            case ast::ExprKind::Binary: {
                const auto& b = *ast::cast<ast::BinaryExpr>(&expr);
                if (Expr* compared = lower_null_comparison(b)) {
                    return compared;
                }
                Expr* lhs = lower_expr(*b.lhs());
                Expr* rhs = lower_expr(*b.rhs());
                if (const sema::Function* method = analysis_.operator_of(expr)) {
                    return method_call(expr.span(), lhs, *method, {rhs});
                }
                if (b.op() == ast::BinaryOp::Coalesce) {
                    return builtin(expr.span(), type_of(expr), Builtin::OptionalCoalesce,
                                   {lhs, rhs});
                }
                return make<BinaryExpr>(expr.span(), type_of(expr), lower_op(b.op()), lhs, rhs);
            }
            case ast::ExprKind::Member:
                return lower_member(*ast::cast<ast::MemberExpr>(&expr));
            case ast::ExprKind::This:
                return make<ThisExpr>(expr.span(), type_of(expr));
            case ast::ExprKind::Super:
                bug(i18n::tr("super(...) がコンストラクタの最初の文の外にある"));
            case ast::ExprKind::StructLiteral:
                return lower_struct_literal(*ast::cast<ast::StructLiteralExpr>(&expr));
            case ast::ExprKind::InterpolatedString: {
                const auto& str = *ast::cast<ast::InterpolatedStringExpr>(&expr);
                std::vector<std::string_view> texts;
                for (const std::string_view text : str.texts()) {
                    texts.push_back(arena().copy(text));
                }
                std::vector<InterpolatedValue> values;
                for (const ast::Interpolation& hole : str.holes()) {
                    values.push_back(
                        {.value = lower_expr(*hole.value), .spec = arena().copy(hole.spec)});
                }
                return make<InterpolateExpr>(expr.span(), type_of(expr), arena().copy(texts),
                                             arena().copy(values));
            }
            case ast::ExprKind::ListLiteral: {
                std::vector<Expr*> elements;
                for (const ast::Expr* element :
                     ast::cast<ast::ListLiteralExpr>(&expr)->elements()) {
                    elements.push_back(lower_expr(*element));
                }
                return make<ListLiteralExpr>(expr.span(), type_of(expr), arena().copy(elements));
            }
            case ast::ExprKind::TupleLiteral: {
                std::vector<Expr*> elements;
                for (const ast::Expr* element :
                     ast::cast<ast::TupleLiteralExpr>(&expr)->elements()) {
                    elements.push_back(lower_expr(*element));
                }
                return make<ListLiteralExpr>(expr.span(), type_of(expr), arena().copy(elements));
            }
            case ast::ExprKind::MapLiteral: {
                std::vector<Expr*> elements;
                for (const ast::MapEntry& entry :
                     ast::cast<ast::MapLiteralExpr>(&expr)->entries()) {
                    elements.push_back(lower_expr(*entry.key));
                    elements.push_back(lower_expr(*entry.value));
                }
                return make<ListLiteralExpr>(expr.span(), type_of(expr), arena().copy(elements));
            }
            case ast::ExprKind::Match:
                return lower_match(*ast::cast<ast::MatchExpr>(&expr));
            case ast::ExprKind::Try:
                return lower_try(*ast::cast<ast::TryExpr>(&expr));
            case ast::ExprKind::Index: {
                const auto& index = *ast::cast<ast::IndexExpr>(&expr);
                return make<IndexExpr>(expr.span(), type_of(expr), lower_expr(*index.object()),
                                       lower_expr(*index.index()), false);
            }
            case ast::ExprKind::Ref:
                // ref 引数に渡す変数・フィールド。C++ の参照引数がそのまま指す
                return lower_place(*ast::cast<ast::RefExpr>(&expr)->inner());
            case ast::ExprKind::Assign:
                return lower_assign(*ast::cast<ast::AssignExpr>(&expr));
            case ast::ExprKind::Call:
                return lower_call(*ast::cast<ast::CallExpr>(&expr));
            case ast::ExprKind::Lambda:
                return lower_lambda(*ast::cast<ast::LambdaExpr>(&expr));
            case ast::ExprKind::Error:
                bug(i18n::tr("構文エラーの跡が残っている"));
        }
        std::abort();
    }

    // 整数リテラルの定数。型が浮動小数なら（`f64 x = 1;`）浮動小数の定数にする。
    Expr* int_const(source::Span span, Type type, std::uint64_t value, bool negated) {
        if (type.is_float()) {
            const auto magnitude = static_cast<double>(value);
            return float_const(span, type, negated ? -magnitude : magnitude);
        }
        return make<IntConstExpr>(span, type, negated ? std::uint64_t{0} - value : value);
    }

    // 浮動小数の定数。f32 なら f32 に丸めた値にする（範囲に収まることは意味解析で確認済み）。
    Expr* float_const(source::Span span, Type type, double value) {
        if (type.kind() == TypeKind::F32) {
            value = static_cast<double>(static_cast<float>(value));
        }
        return make<FloatConstExpr>(span, type, value);
    }

    const sema::Variable& variable_of(const ast::NameExpr& expr) const {
        const std::optional<sema::Symbol> symbol = analysis_.symbol_of(expr);
        if (!symbol) {
            bug(i18n::tr("名前が解決されていない"));
        }
        const auto* const* var = std::get_if<const sema::Variable*>(&*symbol);
        if (var == nullptr) {
            bug(i18n::tr("変数ではない名前を値として使っている"));
        }
        return **var;
    }

    Expr* lower_name(const ast::NameExpr& expr) {
        const std::optional<sema::Symbol> symbol = analysis_.symbol_of(expr);
        if (symbol) {
            if (const auto* const* field = std::get_if<const sema::Field*>(&*symbol)) {
                return read_field(field_access(expr.span(), nullptr, **field));
            }
            if (const auto* const* fn = std::get_if<const sema::Function*>(&*symbol)) {
                if ((*fn)->decl().is_constant()) {
                    // `extern cpp` の定数は、引数のない呼び出しとして表す
                    return make<CallExpr>(expr.span(), function_of(**fn), std::span<Expr*>{});
                }
                return make<FunctionRefExpr>(expr.span(), type_of(expr), function_of(**fn));
            }
        }
        auto* ref = make<LocalRefExpr>(expr.span(), local_of(variable_of(expr)));
        if (analysis_.is_move(expr)) {
            ref->set_move(); // コピーできない値の所有権を移す
        }
        return ref;
    }

    // フィールドの参照。object が nullptr なら、メソッドの中で名前だけで書いたフィールド
    // （static フィールドなら object は使わない）。
    Expr* field_access(source::Span span, Expr* object, const sema::Field& field,
                       std::optional<Type> qualifier = std::nullopt) {
        const Field& kf = field_of(field);
        if (field.is_static()) {
            // 基底 class の static フィールドは、派生 class の型引数によらず共有する。
            const Type owner = kf.owner().type();
            const Type receiver = kf.owner().is_generic() ? qualifier.value_or(owner) : owner;
            return make<StaticFieldExpr>(span, kf, receiver,
                                         analysis_.member_type(kf.type(), receiver));
        }
        if (object == nullptr) {
            object = this_expr(span);
        }
        return make<FieldExpr>(span, object, kf, analysis_.member_type(kf.type(), object->type()));
    }

    // 値として読むフィールド。weak のフィールドは対象を取り出す（壊れていれば null）。
    Expr* read_field(Expr* access) {
        const Field* field = nullptr;
        if (const auto* f = dyn_cast<FieldExpr>(access)) {
            field = &f->field();
        } else if (const auto* sf = dyn_cast<StaticFieldExpr>(access)) {
            field = &sf->field();
        }
        if (field == nullptr || !field->is_weak()) {
            return access;
        }
        const std::vector<Expr*> args{access};
        return make<BuiltinCallExpr>(access->span(), access->type(), Builtin::WeakLock,
                                     arena().copy(args));
    }

    Expr* this_expr(source::Span span) {
        if (function_ == nullptr || !function_->has_this()) {
            bug(i18n::tr("`this` のないところで `this` を使っている"));
        }
        return make<ThisExpr>(span, function_->owner()->type());
    }

    sema::Member member_of(const ast::MemberExpr& expr) const {
        const std::optional<sema::Member> member = analysis_.member_of(expr);
        if (!member) {
            bug(i18n::tr("メンバが解決されていない"));
        }
        return *member;
    }

    // `a?.b` の a を評価する ChainExpr の、まだ中身のない状態。
    struct PendingChain {
        std::uint32_t id = 0;
        Expr* object = nullptr;
        Type value = TypeKind::Error;
    };

    // member が `a?.b` なら a を変換して PendingChain を返す。
    std::optional<PendingChain> begin_chain(const ast::MemberExpr& member) {
        if (!member.is_optional()) {
            return std::nullopt;
        }
        Expr* object = lower_expr(*member.object());
        return PendingChain{
            .id = chain_count_++,
            .object = object,
            .value = object->type().element(),
        };
    }

    // `a?.b` の b の左に置く値（取り出した a の値）。
    Expr* chain_value(const ast::MemberExpr& member, const PendingChain& chain) {
        return make<ChainValueExpr>(member.object()->span(), chain.value, chain.id);
    }

    // inner（取り出した値を使う式）を ChainExpr で包む。chain がなければ inner のまま。
    Expr* finish_chain(source::Span span, Type type, const std::optional<PendingChain>& chain,
                       Expr* inner) {
        if (!chain) {
            return inner;
        }
        return make<ChainExpr>(span, type, chain->id, chain->object, inner);
    }

    Expr* lower_member(const ast::MemberExpr& expr) {
        if (const std::optional<std::uint32_t> index = analysis_.tuple_field_of(expr)) {
            return make<TupleFieldExpr>(expr.span(), type_of(expr), lower_expr(*expr.object()),
                                        *index);
        }
        if (const sema::EnumCase* c = analysis_.enum_case_of(expr)) {
            return make<EnumCaseExpr>(expr.span(), type_of(expr), c->index(), std::span<Expr*>{});
        }
        const std::optional<PendingChain> chain = begin_chain(expr);
        if (const std::optional<sema::BuiltinMember> builtin = analysis_.builtin_member_of(expr)) {
            Expr* object = chain ? chain_value(expr, *chain) : nullptr;
            const Type inner_type = chain ? type_of(expr).element() : type_of(expr);
            return finish_chain(expr.span(), type_of(expr), chain,
                                make<BuiltinCallExpr>(expr.span(), inner_type,
                                                      kir_builtin(*builtin),
                                                      builtin_args(expr, *builtin, {}, object)));
        }
        const sema::Member member = member_of(expr);
        const auto* const* field = std::get_if<const sema::Field*>(&member);
        if (field == nullptr) {
            bug(i18n::tr("メソッドを値として使っている"));
        }
        if (chain) {
            return finish_chain(
                expr.span(), type_of(expr), chain,
                read_field(field_access(expr.span(), chain_value(expr, *chain), **field)));
        }
        if ((*field)->is_static()) {
            return read_field(field_access(expr.span(), nullptr, **field, type_of(*expr.object())));
        }
        return read_field(field_access(expr.span(), lower_expr(*expr.object()), **field));
    }

    static Builtin kir_builtin(sema::BuiltinMember member) {
        switch (member) {
            case sema::BuiltinMember::StringLen:
                return Builtin::StringLen;
            case sema::BuiltinMember::StringSplit:
                return Builtin::StringSplit;
            case sema::BuiltinMember::StringChars:
                return Builtin::StringChars;
            case sema::BuiltinMember::StringContains:
                return Builtin::StringContains;
            case sema::BuiltinMember::ListLen:
                return Builtin::ListLen;
            case sema::BuiltinMember::ListCapacity:
                return Builtin::ListCapacity;
            case sema::BuiltinMember::ListPush:
                return Builtin::ListPush;
            case sema::BuiltinMember::ListPop:
                return Builtin::ListPop;
            case sema::BuiltinMember::WithSlice:
                return Builtin::WithSlice;
            case sema::BuiltinMember::WithSpan:
                return Builtin::WithSpan;
            case sema::BuiltinMember::ListReserve:
                return Builtin::ListReserve;
            case sema::BuiltinMember::ListSetAllocator:
                return Builtin::ListSetAllocator;
            case sema::BuiltinMember::ListClear:
                return Builtin::ListClear;
            case sema::BuiltinMember::ListClearKeepCapacity:
                return Builtin::ListClearKeepCapacity;
            case sema::BuiltinMember::ListContains:
                return Builtin::ListContains;
            case sema::BuiltinMember::ListMap:
                return Builtin::ListMap;
            case sema::BuiltinMember::ListFilter:
                return Builtin::ListFilter;
            case sema::BuiltinMember::ListReduce:
                return Builtin::ListReduce;
            case sema::BuiltinMember::ListSort:
                return Builtin::ListSort;
            case sema::BuiltinMember::ListFind:
                return Builtin::ListFind;
            case sema::BuiltinMember::ListAny:
                return Builtin::ListAny;
            case sema::BuiltinMember::ListAll:
                return Builtin::ListAll;
            case sema::BuiltinMember::ListZip:
                return Builtin::ListZip;
            case sema::BuiltinMember::ListEnumerate:
                return Builtin::ListEnumerate;
            case sema::BuiltinMember::ListForEach:
                return Builtin::ListForEach;
            case sema::BuiltinMember::MapLen:
                return Builtin::MapLen;
            case sema::BuiltinMember::MapGet:
                return Builtin::MapGet;
            case sema::BuiltinMember::MapContains:
                return Builtin::MapContains;
            case sema::BuiltinMember::MapRemove:
                return Builtin::MapRemove;
            case sema::BuiltinMember::MapClear:
                return Builtin::MapClear;
            case sema::BuiltinMember::MapKeys:
                return Builtin::MapKeys;
            case sema::BuiltinMember::MapValues:
                return Builtin::MapValues;
            case sema::BuiltinMember::SetLen:
                return Builtin::SetLen;
            case sema::BuiltinMember::SetContains:
                return Builtin::SetContains;
            case sema::BuiltinMember::SetInsert:
                return Builtin::SetInsert;
            case sema::BuiltinMember::SetRemove:
                return Builtin::SetRemove;
            case sema::BuiltinMember::SetClear:
                return Builtin::SetClear;
            case sema::BuiltinMember::SetItems:
                return Builtin::SetItems;
            case sema::BuiltinMember::ResultIsOk:
                return Builtin::ResultIsOk;
            case sema::BuiltinMember::ResultIsErr:
                return Builtin::ResultIsErr;
            case sema::BuiltinMember::ResultUnwrap:
                return Builtin::ResultUnwrap;
            case sema::BuiltinMember::ResultUnwrapErr:
                return Builtin::ResultUnwrapErr;
            case sema::BuiltinMember::ResultExpect:
                return Builtin::ResultExpect;
            case sema::BuiltinMember::ResultUnwrapOr:
                return Builtin::ResultUnwrapOr;
            case sema::BuiltinMember::OptionalUnwrap:
                return Builtin::OptionalUnwrap;
            case sema::BuiltinMember::OptionalExpect:
                return Builtin::OptionalExpect;
            case sema::BuiltinMember::ArrayLen:
                return Builtin::ListLen;
            case sema::BuiltinMember::ListAsPtr:
                return Builtin::ListAsPtr;
            case sema::BuiltinMember::ListAsMutPtr:
                return Builtin::ListAsMutPtr;
            case sema::BuiltinMember::PointerReadCString:
                return Builtin::PointerReadCString;
            case sema::BuiltinMember::MutexGet:
                return Builtin::MutexGet;
            case sema::BuiltinMember::MutexSet:
                return Builtin::MutexSet;
            case sema::BuiltinMember::MutexUpdate:
                return Builtin::MutexUpdate;
            case sema::BuiltinMember::AtomicLoad:
                return Builtin::AtomicLoad;
            case sema::BuiltinMember::AtomicStore:
                return Builtin::AtomicStore;
            case sema::BuiltinMember::AtomicFetchAdd:
                return Builtin::AtomicFetchAdd;
            case sema::BuiltinMember::AtomicFetchSub:
                return Builtin::AtomicFetchSub;
            case sema::BuiltinMember::AtomicExchange:
                return Builtin::AtomicExchange;
            case sema::BuiltinMember::AtomicCompareExchange:
                return Builtin::AtomicCompareExchange;
            case sema::BuiltinMember::ChannelSend:
                return Builtin::ChannelSend;
            case sema::BuiltinMember::ChannelReceive:
                return Builtin::ChannelReceive;
            case sema::BuiltinMember::ChannelClose:
                return Builtin::ChannelClose;
            case sema::BuiltinMember::ScopeSpawn:
                return Builtin::ScopeSpawn;
            case sema::BuiltinMember::HandleThen:
                return Builtin::HandleThen;
            case sema::BuiltinMember::HandleJoin:
                return Builtin::HandleJoin;
            case sema::BuiltinMember::HandleReady:
                return Builtin::HandleReady;
            case sema::BuiltinMember::ListParMap:
                return Builtin::ListParMap;
            case sema::BuiltinMember::ListParFilter:
                return Builtin::ListParFilter;
            case sema::BuiltinMember::ListParForEach:
                return Builtin::ListParForEach;
            case sema::BuiltinMember::ListParReduce:
                return Builtin::ListParReduce;
        }
        std::abort();
    }

    // 組み込みの型のメンバ（`s.len`、`xs.push(v)`）の KIR の引数。最初が左辺の値（書き換える
    // メソッドなら代入先として使う式）、その後にメソッドの引数が続く。
    // object が nullptr でなければ、左辺の値の代わりに使う（`s?.len` の取り出した値）。
    std::span<Expr*> builtin_args(const ast::MemberExpr& member, sema::BuiltinMember builtin,
                                  std::span<const ast::Expr* const> args, Expr* object = nullptr) {
        if (object == nullptr) {
            object = builtin_mutates(kir_builtin(builtin)) ? lower_lvalue(*member.object())
                                                           : lower_expr(*member.object());
        }
        std::vector<Expr*> lowered{object};
        for (const ast::Expr* arg : args) {
            lowered.push_back(lower_expr(*arg));
        }
        return arena().copy(lowered);
    }

    Expr* lower_struct_literal(const ast::StructLiteralExpr& expr) {
        const std::vector<const sema::Field*>* fields = analysis_.literal_fields_of(expr);
        if (fields == nullptr || fields->size() != expr.inits().size()) {
            bug(i18n::tr("struct のリテラルのフィールドが解決されていない"));
        }
        std::vector<FieldValue> values;
        values.reserve(fields->size());
        std::size_t i = 0;
        for (const ast::FieldInit& init : expr.inits()) {
            values.push_back(
                {.field = &field_of(*fields->at(i)), .value = lower_expr(*init.value)});
            ++i;
        }
        return make<StructLiteralExpr>(expr.span(), type_of(expr), arena().copy(values));
    }

    Expr* method_call(source::Span span, Expr* object, const sema::Function& method,
                      const std::vector<Expr*>& args) {
        return make<MethodCallExpr>(span, method.is_static() ? nullptr : object,
                                    function_of(method), arena().copy(args));
    }

    // 代入先（変数・フィールド・リストの要素）。
    Expr* lower_place(const ast::Expr& expr) {
        const ast::Expr* inner = strip_parens(&expr);
        const auto* unary = ast::dyn_cast<ast::UnaryExpr>(inner);
        if (!ast::isa<ast::NameExpr>(*inner) && !ast::isa<ast::MemberExpr>(*inner) &&
            !ast::isa<ast::IndexExpr>(*inner) &&
            (unary == nullptr || unary->op() != ast::UnaryOp::Deref)) {
            bug(i18n::tr("変数でもフィールドでもリストの要素でもないものに代入している"));
        }
        return lower_lvalue(expr);
    }

    // 書き換える対象として使う式。リストの要素は書き換えるための添字アクセスにする
    // （`xs[0].x = 1`、`xss[0].push(1)` の `xs[0]` / `xss[0]`）。
    Expr* lower_lvalue(const ast::Expr& expr) {
        const ast::Expr* inner = strip_parens(&expr);
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(inner)) {
            // メソッドの中で名前だけで書いたフィールド（weak でも取り出さずに代入する）
            const std::optional<sema::Symbol> symbol = analysis_.symbol_of(*name);
            const auto* const* field = symbol ? std::get_if<const sema::Field*>(&*symbol) : nullptr;
            if (field != nullptr) {
                return field_access(name->span(), nullptr, **field);
            }
        }
        if (const auto* index = ast::dyn_cast<ast::IndexExpr>(inner)) {
            return make<IndexExpr>(index->span(), type_of(*index), lower_lvalue(*index->object()),
                                   lower_expr(*index->index()), true);
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(inner)) {
            if (!analysis_.builtin_member_of(*member)) {
                const sema::Member m = member_of(*member);
                const auto* const* field = std::get_if<const sema::Field*>(&m);
                if (field != nullptr && !(*field)->is_static()) {
                    return field_access(member->span(), lower_receiver(*member->object()), **field);
                }
            }
        }
        return lower_expr(expr);
    }

    // 書き換えるフィールドやメソッドを持つ値。class のオブジェクトは参照なので、変数そのものを
    // 書き換えるわけではない（リストの要素なら、リストを書き換えるための添字アクセスにしない）。
    Expr* lower_receiver(const ast::Expr& expr) {
        if (type_of(expr).is_class()) {
            return lower_expr(expr);
        }
        return lower_lvalue(expr);
    }

    Expr* lower_unary(const ast::UnaryExpr& expr) {
        switch (expr.op()) {
            case ast::UnaryOp::Neg: {
                // `-128` は 1 つの定数にする（128 そのものは i8 に収まらないことがあるため）
                const ast::Expr* stripped = strip_parens(expr.operand());
                if (const auto* lit = ast::dyn_cast<ast::IntegerLiteralExpr>(stripped)) {
                    return int_const(expr.span(), type_of(expr), lit->value(), true);
                }
                if (const auto* lit = ast::dyn_cast<ast::FloatLiteralExpr>(stripped)) {
                    return float_const(expr.span(), type_of(expr), -lit->value());
                }
                if (const sema::Function* method = analysis_.operator_of(expr)) {
                    return method_call(expr.span(), lower_expr(*expr.operand()), *method, {});
                }
                return make<UnaryExpr>(expr.span(), UnaryOp::Neg, lower_expr(*expr.operand()));
            }
            case ast::UnaryOp::Not:
                return make<UnaryExpr>(expr.span(), UnaryOp::Not, lower_expr(*expr.operand()));
            case ast::UnaryOp::BitNot:
                return make<UnaryExpr>(expr.span(), UnaryOp::BitNot, lower_expr(*expr.operand()));
            case ast::UnaryOp::PreInc:
                return make<IncDecExpr>(expr.span(), true, true, lower_place(*expr.operand()));
            case ast::UnaryOp::PreDec:
                return make<IncDecExpr>(expr.span(), false, true, lower_place(*expr.operand()));
            case ast::UnaryOp::PostInc:
                return make<IncDecExpr>(expr.span(), true, false, lower_place(*expr.operand()));
            case ast::UnaryOp::PostDec:
                return make<IncDecExpr>(expr.span(), false, false, lower_place(*expr.operand()));
            case ast::UnaryOp::AddrOf:
                return make<AddrOfExpr>(expr.span(), type_of(expr), lower_lvalue(*expr.operand()));
            case ast::UnaryOp::Deref:
                return make<DerefExpr>(expr.span(), type_of(expr), lower_expr(*expr.operand()));
        }
        std::abort();
    }

    Expr* lower_assign(const ast::AssignExpr& expr) {
        if (expr.op() == ast::AssignOp::Assign) {
            // 右辺を先に評価する（意味解析と同じ順）
            Expr* value = lower_expr(*expr.value());
            const auto* index = ast::dyn_cast<ast::IndexExpr>(strip_parens(expr.target()));
            if (index != nullptr && type_of(*index->object()).is_map()) {
                // `m[k] = v` はキーがなくても加える
                return builtin(
                    expr.span(), type_of(*index), Builtin::MapSet,
                    {lower_lvalue(*index->object()), lower_expr(*index->index()), value});
            }
            Expr* target = lower_place(*expr.target());
            return make<AssignExpr>(expr.span(), target, value);
        }
        Expr* target = lower_place(*expr.target());
        Expr* value = lower_expr(*expr.value());
        if (const sema::Function* method = analysis_.operator_of(expr)) {
            // `v += w` → `v = v.operator+(w)`。代入先は関数を呼ばないので、2 回評価してよい
            Expr* current = lower_place(*expr.target());
            return make<AssignExpr>(expr.span(), target,
                                    method_call(expr.span(), current, *method, {value}));
        }
        return make<CompoundAssignExpr>(expr.span(), lower_op(ast::compound_binary_op(expr.op())),
                                        target, value);
    }

    std::span<Expr*> lower_args(const ast::CallExpr& expr) {
        std::vector<Expr*> args;
        args.reserve(expr.args().size());
        for (const ast::Expr* arg : expr.args()) {
            args.push_back(lower_expr(*arg));
        }
        return arena().copy(args);
    }

    // 関数・メソッドに渡す引数（引数の順。デフォルト引数を補う）と、評価する順。
    struct CallArgs {
        std::span<Expr*> args;
        std::span<std::uint32_t> order;
    };

    CallArgs lower_call_args(const ast::CallExpr& expr, const sema::Function& fn) {
        const auto binding = analysis_.call_args_of(expr);
        const std::span<const ast::Param> params = fn.decl().params();
        if (binding.size() != params.size()) {
            bug(i18n::tr("引数の割り当てが記録されていない"));
        }
        std::vector<Expr*> args;
        args.reserve(params.size());
        // 書いた引数を書いた順に評価し、その後でデフォルト引数を引数の順に評価する
        std::vector<std::uint32_t> order;
        order.reserve(params.size());
        for (std::uint32_t i = 0; i < expr.args().size(); ++i) {
            const auto it = std::ranges::find(binding, std::optional<std::uint32_t>{i});
            if (it == binding.end()) {
                bug(i18n::tr("割り当てられていない引数がある"));
            }
            order.push_back(static_cast<std::uint32_t>(it - binding.begin()));
        }
        std::uint32_t j = 0;
        for (const ast::Param& param : params) {
            if (const auto slot = binding.subspan(j, 1).front()) {
                args.push_back(lower_expr(*expr.arg(*slot)));
            } else {
                args.push_back(lower_expr(*param.default_value));
                order.push_back(j);
            }
            ++j;
        }
        if (std::ranges::is_sorted(order)) {
            return {.args = arena().copy(args), .order = {}};
        }
        return {.args = arena().copy(args), .order = arena().copy(order)};
    }

    Expr* lower_construction(const ast::CallExpr& expr, const sema::Analysis::Construction& c) {
        if (c.constructor != nullptr) {
            const CallArgs args = lower_call_args(expr, *c.constructor);
            return make<NewExpr>(expr.span(), type_of(expr), &function_of(*c.constructor),
                                 args.args, args.order, std::span<FieldValue>{});
        }
        if (c.fields.size() != expr.args().size()) {
            bug(i18n::tr("暗黙のコンストラクタの引数のフィールドが解決されていない"));
        }
        std::vector<FieldValue> values;
        values.reserve(c.fields.size());
        std::size_t i = 0;
        for (const ast::Expr* arg : expr.args()) {
            values.push_back({.field = &field_of(*c.fields.at(i)), .value = lower_expr(*arg)});
            ++i;
        }
        return make<NewExpr>(expr.span(), type_of(expr), nullptr, std::span<Expr*>{},
                             std::span<std::uint32_t>{}, arena().copy(values));
    }

    // ラムダ。式の本体は `{ return 式; }`（戻り値が void なら `{ 式; }`）にする。
    Expr* lower_lambda(const ast::LambdaExpr& expr) {
        const sema::Analysis::Lambda* info = analysis_.lambda_of(expr);
        if (info == nullptr) {
            bug(i18n::tr("ラムダが意味解析されていない"));
        }
        const Type type = type_of(expr);
        std::vector<const Local*> params;
        params.reserve(info->params.size());
        for (const sema::Variable* var : info->params) {
            params.push_back(&local_of(*var));
        }
        std::vector<Capture> captures;
        captures.reserve(info->captures.size());
        for (const sema::Analysis::Lambda::Capture& c : info->captures) {
            captures.push_back({.local = &local_of(*c.var), .by_ref = c.by_ref, .owns = c.owns});
        }
        lambda_returns_.push_back(type.return_type());
        BlockStmt* body = nullptr;
        if (const ast::Expr* value = expr.body_expr()) {
            Stmt* stmt = nullptr;
            if (type.return_type().is_void()) {
                stmt = make<ExprStmt>(value->span(), lower_expr(*value));
            } else {
                stmt = make<ReturnStmt>(value->span(), lower_expr(*value));
            }
            const std::vector<Stmt*> stmts{stmt};
            body = make<BlockStmt>(value->span(), arena().copy(stmts));
        } else {
            body = lower_block(*expr.body_block());
        }
        lambda_returns_.pop_back();
        return make<LambdaExpr>(expr.span(), type, arena().copy(params), arena().copy(captures),
                                info->captures_this, body);
    }

    // 関数型の値を呼ぶ `f(1)`。
    Expr* lower_invoke(const ast::CallExpr& expr) {
        Expr* callee = lower_expr(*expr.callee());
        return make<InvokeExpr>(expr.span(), callee, lower_args(expr));
    }

    // 標準ライブラリの関数・メソッドの呼び出し（メソッドなら受け手が最初の引数）。
    Expr* lower_native_call(const ast::CallExpr& expr, const sema::NativeFunction& native) {
        const auto* member = ast::dyn_cast<ast::MemberExpr>(strip_parens(expr.callee()));
        if (member == nullptr || !native.module.empty()) {
            return make<BuiltinCallExpr>(expr.span(), type_of(expr), native.runtime,
                                         lower_args(expr));
        }
        const std::optional<PendingChain> chain = begin_chain(*member);
        const Type inner_type = chain ? type_of(expr).element() : type_of(expr);
        std::vector<Expr*> args;
        args.push_back(chain ? chain_value(*member, *chain) : lower_expr(*member->object()));
        for (const ast::Expr* arg : expr.args()) {
            args.push_back(lower_expr(*arg));
        }
        return finish_chain(
            expr.span(), type_of(expr), chain,
            make<BuiltinCallExpr>(expr.span(), inner_type, native.runtime, arena().copy(args)));
    }

    Expr* lower_call(const ast::CallExpr& expr) {
        if (const sema::NativeFunction* native = analysis_.native_call_of(expr)) {
            return lower_native_call(expr, *native);
        }
        if (analysis_.is_value_call(expr)) {
            return lower_invoke(expr);
        }
        if (const std::optional<sema::ThreadCall> call = analysis_.thread_call_of(expr)) {
            Builtin builtin = Builtin::ThreadScope;
            switch (*call) {
                case sema::ThreadCall::MutexNew:
                    builtin = Builtin::MutexNew;
                    break;
                case sema::ThreadCall::AtomicNew:
                    builtin = Builtin::AtomicNew;
                    break;
                case sema::ThreadCall::ChannelNew:
                    builtin = Builtin::ChannelNew;
                    break;
                case sema::ThreadCall::Scope:
                    builtin = Builtin::ThreadScope;
                    break;
            }
            return make<BuiltinCallExpr>(expr.span(), type_of(expr), builtin, lower_args(expr));
        }
        if (const std::optional<Type> target = analysis_.conversion_of(expr)) {
            if (expr.args().size() != 1) {
                bug(i18n::tr("型変換の引数が 1 つではない"));
            }
            return make<ConvertExpr>(expr.span(), checked(*target, i18n::tr("型変換")),
                                     lower_expr(*expr.args().front()));
        }
        if (const sema::Analysis::Construction* c = analysis_.construction_of(expr)) {
            return lower_construction(expr, *c);
        }
        if (const sema::EnumCase* c = analysis_.enum_case_of(expr)) {
            return make<EnumCaseExpr>(expr.span(), type_of(expr), c->index(), lower_args(expr));
        }
        if (const std::optional<std::uint32_t> index = analysis_.result_case_of(expr)) {
            return make<EnumCaseExpr>(expr.span(), type_of(expr), *index, lower_args(expr));
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(strip_parens(expr.callee()))) {
            const std::optional<PendingChain> chain = begin_chain(*member);
            const Type inner_type = chain ? type_of(expr).element() : type_of(expr);
            if (const std::optional<sema::BuiltinMember> builtin =
                    analysis_.builtin_member_of(*member)) {
                const auto args = expr.args();
                Expr* object = chain ? chain_value(*member, *chain) : nullptr;
                auto operation = kir_builtin(*builtin);
                if (operation == Builtin::ListSort && !args.empty()) {
                    operation = Builtin::ListSortBy;
                } else if (operation == Builtin::ScopeSpawn && member->member().name == "async") {
                    operation = Builtin::ScopeAsync;
                } else if (operation == Builtin::HandleJoin && member->member().name == "await") {
                    operation = Builtin::HandleAwait;
                }
                return finish_chain(
                    expr.span(), type_of(expr), chain,
                    make<BuiltinCallExpr>(expr.span(), inner_type, operation,
                                          builtin_args(*member, *builtin,
                                                       std::span<const ast::Expr* const>{args},
                                                       object)));
            }
            const sema::Member resolved = member_of(*member);
            const auto* const* method = std::get_if<const sema::Function*>(&resolved);
            if (method == nullptr) {
                bug(i18n::tr("フィールドを呼び出している"));
            }
            Expr* object = nullptr;
            if (chain) {
                object = chain_value(*member, *chain);
            } else if (!(*method)->is_static()) {
                object = (*method)->is_const() ? lower_expr(*member->object())
                                               : lower_receiver(*member->object());
            }
            const CallArgs args = lower_call_args(expr, **method);
            auto* call = make<MethodCallExpr>(expr.span(), object, function_of(**method), args.args,
                                              args.order, inner_type);
            call->set_type_args(arena().copy(analysis_.type_args_of(expr)));
            return finish_chain(expr.span(), type_of(expr), chain, call);
        }
        const auto* callee = ast::dyn_cast<ast::NameExpr>(strip_parens(expr.callee()));
        if (callee == nullptr) {
            bug(i18n::tr("名前でないものを呼び出している"));
        }
        const std::optional<sema::Symbol> symbol = analysis_.symbol_of(*callee);
        if (!symbol) {
            bug(i18n::tr("呼び出す関数の名前が解決されていない"));
        }
        if (const auto* builtin = std::get_if<sema::BuiltinFunction>(&*symbol)) {
            // BuiltinFunction が増えたときに書き漏れを警告させるため、switch で書く
            switch (*builtin) {
                case sema::BuiltinFunction::Println:
                    return make<BuiltinCallExpr>(expr.span(), type_of(expr), Builtin::Println,
                                                 lower_args(expr));
                case sema::BuiltinFunction::Print:
                    return make<BuiltinCallExpr>(expr.span(), type_of(expr), Builtin::Print,
                                                 lower_args(expr));
                case sema::BuiltinFunction::Native:
                    bug(i18n::tr("標準ライブラリの関数の呼び出しが記録されていない"));
            }
            std::abort();
        }
        const auto* const* fn = std::get_if<const sema::Function*>(&*symbol);
        if (fn == nullptr) {
            bug(i18n::tr("変数を呼び出している"));
        }
        if ((*fn)->is_method()) {
            // メソッドの中で名前だけで呼んだメソッド
            Expr* object = (*fn)->is_static() ? nullptr : this_expr(callee->span());
            const CallArgs args = lower_call_args(expr, **fn);
            auto* call = make<MethodCallExpr>(expr.span(), object, function_of(**fn), args.args,
                                              args.order, type_of(expr));
            call->set_type_args(arena().copy(analysis_.type_args_of(expr)));
            return call;
        }
        const auto it = functions_.find(*fn);
        if (it == functions_.end()) {
            bug(i18n::tr("呼び出す関数が見つからない"));
        }
        const CallArgs args = lower_call_args(expr, **fn);
        auto* call = make<CallExpr>(expr.span(), *it->second, args.args, args.order, type_of(expr));
        call->set_type_args(arena().copy(analysis_.type_args_of(expr)));
        return call;
    }
};

} // namespace

Module lower(const sema::Analysis& analysis) {
    Module module;
    Lowerer{module, analysis}.run();
    flatten(module);
    mark_last_uses(module);
    return module;
}

} // namespace kirx::kir
