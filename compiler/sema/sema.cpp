#include "sema/sema.hpp"

#include "diag/code.hpp"
#include "i18n/i18n.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::sema {

namespace {

using diag::Code;
using diag::Diagnostic;
using source::Span;

// 括弧を外した中身。
// items の i 番目。範囲外なら異常終了する（std::span::at() は C++26 から）。
template <typename T>
const T& nth(std::span<T> items, std::size_t i) {
    if (i >= items.size()) {
        std::abort(); // 前提条件の違反
    }
    return items.subspan(i, 1).front();
}

const ast::Expr* strip_parens(const ast::Expr* expr) {
    while (const auto* paren = ast::dyn_cast<ast::ParenExpr>(expr)) {
        expr = paren->inner();
    }
    return expr;
}

// サフィックスのない数値リテラルだけでできた式（`1`, `-(2)`, `1 + 2`, `1.5`）なら true。
// こうした式の型は、置かれた場所から決まる。
bool is_untyped_integer(const ast::Expr* expr) {
    expr = strip_parens(expr);
    if (expr == nullptr) {
        return false;
    }
    switch (expr->kind()) {
        case ast::ExprKind::IntegerLiteral:
            return ast::cast<ast::IntegerLiteralExpr>(expr)->suffix() == lexer::NumericSuffix::None;
        case ast::ExprKind::FloatLiteral:
            return ast::cast<ast::FloatLiteralExpr>(expr)->suffix() == lexer::NumericSuffix::None;
        case ast::ExprKind::Unary: {
            const auto* unary = ast::cast<ast::UnaryExpr>(expr);
            return (unary->op() == ast::UnaryOp::Neg || unary->op() == ast::UnaryOp::BitNot) &&
                   is_untyped_integer(unary->operand());
        }
        case ast::ExprKind::Binary: {
            const auto* binary = ast::cast<ast::BinaryExpr>(expr);
            switch (binary->op()) {
                case ast::BinaryOp::Add:
                case ast::BinaryOp::Sub:
                case ast::BinaryOp::Mul:
                case ast::BinaryOp::Div:
                case ast::BinaryOp::Rem:
                case ast::BinaryOp::BitAnd:
                case ast::BinaryOp::BitOr:
                case ast::BinaryOp::BitXor:
                    return is_untyped_integer(binary->lhs()) && is_untyped_integer(binary->rhs());
                case ast::BinaryOp::Shl:
                case ast::BinaryOp::Shr:
                    return is_untyped_integer(binary->lhs());
                default:
                    return false;
            }
        }
        default:
            return false;
    }
}

// 浮動小数リテラルを含む式なら true（is_untyped_integer() の式に使う）。
bool has_float_literal(const ast::Expr* expr) {
    expr = strip_parens(expr);
    if (expr == nullptr) {
        return false;
    }
    switch (expr->kind()) {
        case ast::ExprKind::FloatLiteral:
            return true;
        case ast::ExprKind::Unary:
            return has_float_literal(ast::cast<ast::UnaryExpr>(expr)->operand());
        case ast::ExprKind::Binary: {
            const auto* binary = ast::cast<ast::BinaryExpr>(expr);
            return has_float_literal(binary->lhs()) || has_float_literal(binary->rhs());
        }
        default:
            return false;
    }
}

// 括弧を外すとリテラルの `true` なら true（`while (true)` を無限ループとして扱うため）。
bool is_true_literal(const ast::Expr* expr) {
    const auto* lit = ast::dyn_cast<ast::BoolLiteralExpr>(strip_parens(expr));
    return lit != nullptr && lit->value();
}

std::string quoted(Type type) {
    return std::format("`{}`", type.name());
}

// 「{}{}は〜」のように説明の後ろに続けるときの区切り。日本語では `x` のように ` で終わる
// 説明の後ろにだけ空白を入れる。英語では語の間なので必ず空白を入れる。
std::string_view spaced_after(std::string_view what) {
    if (i18n::language() == i18n::Language::English) {
        return " ";
    }
    return what.ends_with('`') ? " " : "";
}

// 変数が「必ず代入済み」かの状態。制御の流れの 1 点での状態を表す。
struct FlowState {
    // Variable::index() ごとに、代入済みなら true。範囲外は未代入として扱う。
    std::vector<bool> assigned;
    // コンストラクタの中で、Field::index() ごとに、this のフィールドが代入済みなら true。
    std::vector<bool> fields;
    // Variable::index() ごとに、値を移した（後で使えない）なら true。
    std::vector<bool> moved;
    // false なら、ここには到達できない（return などの後ろ）。
    bool reachable = true;

    [[nodiscard]] bool is_moved(std::uint32_t index) const {
        return reachable && index < moved.size() && moved.at(index);
    }

    void set_moved(std::uint32_t index, bool value) {
        if (index >= moved.size()) {
            moved.resize(index + 1, false);
        }
        moved.at(index) = value;
    }

    [[nodiscard]] bool is_assigned(std::uint32_t index) const {
        if (!reachable) {
            return true;
        }
        return index < assigned.size() && assigned.at(index);
    }

    void set_assigned(std::uint32_t index, bool value) {
        if (index >= assigned.size()) {
            assigned.resize(index + 1, false);
        }
        assigned.at(index) = value;
        if (value && index < moved.size()) {
            moved.at(index) = false; // 値を入れ直した
        }
    }

    [[nodiscard]] bool is_field_assigned(std::uint32_t index) const {
        if (!reachable) {
            return true;
        }
        return index < fields.size() && fields.at(index);
    }

    void set_field_assigned(std::uint32_t index) {
        if (index >= fields.size()) {
            fields.resize(index + 1, false);
        }
        fields.at(index) = true;
    }

    // 2 つの流れが合流した後の状態（どちらから来ても代入済みのものだけが代入済み）。
    [[nodiscard]] static FlowState join(const FlowState& a, const FlowState& b) {
        if (!a.reachable) {
            return b;
        }
        if (!b.reachable) {
            return a;
        }
        FlowState result;
        result.assigned.resize(std::min(a.assigned.size(), b.assigned.size()));
        for (std::size_t i = 0; i < result.assigned.size(); ++i) {
            result.assigned.at(i) = a.assigned.at(i) && b.assigned.at(i);
        }
        result.fields.resize(std::min(a.fields.size(), b.fields.size()));
        for (std::size_t i = 0; i < result.fields.size(); ++i) {
            result.fields.at(i) = a.fields.at(i) && b.fields.at(i);
        }
        // どちらかの流れで移していれば、移したことにする
        result.moved.resize(std::max(a.moved.size(), b.moved.size()), false);
        for (std::size_t i = 0; i < result.moved.size(); ++i) {
            result.moved.at(i) = a.is_moved(static_cast<std::uint32_t>(i)) ||
                                 b.is_moved(static_cast<std::uint32_t>(i));
        }
        return result;
    }

    [[nodiscard]] static FlowState unreachable() {
        FlowState s;
        s.reachable = false;
        return s;
    }
};

// 合流する状態を集める（break / continue の行き先）。まだ何も来ていなければ到達できない。
struct FlowJoin {
    FlowState state = FlowState::unreachable();

    void add(const FlowState& s) { state = FlowState::join(state, s); }
};

// ---------------------------------------------------------------------------
// match の網羅性
// ---------------------------------------------------------------------------

// 網羅性を調べるためのパターン。ctor が負なら何にでも当てはまる（`_` と変数）。そうでなければ
// 構築子の番号（enum ではケースの位置、bool では 0 = false / 1 = true、そのほかの型ではリテラル
// ごとに振った番号）で、args はケースの値のパターン。
struct Space {
    int ctor = -1;
    std::vector<Space> args;
};

using SpaceRow = std::vector<Space>;

// `Result<T, E>` のケース（0 が Ok、1 が Err）が持つ値の型。T が void なら Ok は値を持たない。
std::vector<Type> result_fields(Type type, std::uint32_t index) {
    if (index != 0) {
        return {type.key()};
    }
    if (type.element().is_void()) {
        return {};
    }
    return {type.element()};
}

// 型の構築子の数。リテラルで照合する整数・文字・文字列のように数えきれなければ -1。
int ctor_count(Type type) {
    if (type.is_bool() || type.is_result()) {
        return 2;
    }
    if (type.is_enum()) {
        return static_cast<int>(type.as_enum()->cases().size());
    }
    return -1;
}

// 構築子 ctor が持つ値の型。
std::vector<Type> ctor_fields(Type type, int ctor) {
    if (type.is_result()) {
        return result_fields(type, static_cast<std::uint32_t>(ctor));
    }
    if (type.is_enum()) {
        return type.as_enum()->cases().at(static_cast<std::size_t>(ctor))->fields();
    }
    return {};
}

// types の先頭を ctor の値の型に置き換えたもの。
std::vector<Type> specialize_types(std::span<const Type> types, int ctor) {
    std::vector<Type> result = ctor_fields(types.front(), ctor);
    result.insert(result.end(), types.begin() + 1, types.end());
    return result;
}

// 先頭が ctor に当てはまる行だけを残し、先頭をその値のパターンに置き換える。
std::vector<SpaceRow> specialize(const std::vector<SpaceRow>& rows, int ctor, std::size_t arity) {
    std::vector<SpaceRow> result;
    for (const SpaceRow& row : rows) {
        const Space& head = row.front();
        if (head.ctor >= 0 && head.ctor != ctor) {
            continue;
        }
        SpaceRow next = head.ctor < 0 ? SpaceRow(arity) : head.args;
        next.insert(next.end(), row.begin() + 1, row.end());
        result.push_back(std::move(next));
    }
    return result;
}

// 先頭が何にでも当てはまる行だけを残し、先頭を除く。
std::vector<SpaceRow> default_rows(const std::vector<SpaceRow>& rows) {
    std::vector<SpaceRow> result;
    for (const SpaceRow& row : rows) {
        if (row.front().ctor < 0) {
            result.emplace_back(row.begin() + 1, row.end());
        }
    }
    return result;
}

// 行の先頭に現れる構築子（構築子の番号ごとに、現れたら true）。
std::vector<bool> used_ctors(const std::vector<SpaceRow>& rows, int count) {
    std::vector<bool> used(static_cast<std::size_t>(std::max(count, 0)), false);
    for (const SpaceRow& row : rows) {
        const int ctor = row.front().ctor;
        if (ctor >= 0 && ctor < count) {
            used.at(static_cast<std::size_t>(ctor)) = true;
        }
    }
    return used;
}

bool is_complete(const std::vector<bool>& used, int count) {
    return count >= 0 && std::ranges::all_of(used, [](bool u) { return u; });
}

// rows のどれにも当てはまらない値のうち、q に当てはまるものがあれば true（q の腕に意味がある）。
bool is_useful(const std::vector<SpaceRow>& rows, const SpaceRow& q, std::span<const Type> types) {
    if (q.empty()) {
        return rows.empty();
    }
    const Space& head = q.front();
    const auto with_head = [&](std::vector<Space> args) {
        args.insert(args.end(), q.begin() + 1, q.end());
        return args;
    };
    if (head.ctor >= 0) {
        return is_useful(specialize(rows, head.ctor, head.args.size()), with_head(head.args),
                         specialize_types(types, head.ctor));
    }
    const int count = ctor_count(types.front());
    if (is_complete(used_ctors(rows, count), count)) {
        for (int ctor = 0; ctor < count; ++ctor) {
            const std::size_t arity = ctor_fields(types.front(), ctor).size();
            if (is_useful(specialize(rows, ctor, arity), with_head(SpaceRow(arity)),
                          specialize_types(types, ctor))) {
                return true;
            }
        }
        return false;
    }
    return is_useful(default_rows(rows), SpaceRow(q.begin() + 1, q.end()), types.subspan(1));
}

// rows のどれにも当てはまらない値があれば、その例（types と同じ長さ）。
std::optional<SpaceRow> missing_space(const std::vector<SpaceRow>& rows,
                                      std::span<const Type> types) {
    if (types.empty()) {
        return rows.empty() ? std::optional<SpaceRow>{SpaceRow{}} : std::nullopt;
    }
    const int count = ctor_count(types.front());
    const std::vector<bool> used = used_ctors(rows, count);
    if (is_complete(used, count)) {
        for (int ctor = 0; ctor < count; ++ctor) {
            const std::size_t arity = ctor_fields(types.front(), ctor).size();
            std::optional<SpaceRow> sub =
                missing_space(specialize(rows, ctor, arity), specialize_types(types, ctor));
            if (sub) {
                const auto split = sub->begin() + static_cast<std::ptrdiff_t>(arity);
                SpaceRow result{Space{.ctor = ctor, .args = {sub->begin(), split}}};
                result.insert(result.end(), split, sub->end());
                return result;
            }
        }
        return std::nullopt;
    }
    std::optional<SpaceRow> sub = missing_space(default_rows(rows), types.subspan(1));
    if (!sub) {
        return std::nullopt;
    }
    // 現れていない構築子があればそれを、どの構築子も現れていなければ `_` を例にする
    Space head;
    if (count > 0 && std::ranges::any_of(used, [](bool u) { return u; })) {
        const auto it = std::ranges::find(used, false);
        head.ctor = static_cast<int>(it - used.begin());
        head.args.resize(ctor_fields(types.front(), head.ctor).size());
    }
    sub->insert(sub->begin(), std::move(head));
    return sub;
}

// パターンの例をソースの書き方で表す（`Shape.Circle(_)` など）。
std::string space_text(const Space& space, Type type) {
    if (space.ctor < 0) {
        return "_";
    }
    if (type.is_bool()) {
        return space.ctor != 0 ? "true" : "false";
    }
    if (type.is_result()) {
        const std::vector<Type> fields =
            result_fields(type, static_cast<std::uint32_t>(space.ctor));
        const std::string_view name = space.ctor == 0 ? "Ok" : "Err";
        if (fields.empty()) {
            return std::string{name};
        }
        return std::format("{}({})", name, space_text(space.args.front(), fields.front()));
    }
    if (!type.is_enum()) {
        return "_";
    }
    const Enum& en = *type.as_enum();
    const EnumCase& c = *en.cases().at(static_cast<std::size_t>(space.ctor));
    std::string text = std::format("{}.{}", en.name(), c.name());
    if (!c.fields().empty()) {
        text += '(';
        for (std::size_t i = 0; i < space.args.size(); ++i) {
            if (i > 0) {
                text += ", ";
            }
            text += space_text(space.args.at(i), c.fields().at(i));
        }
        text += ')';
    }
    return text;
}

} // namespace

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------

std::uint32_t Function::module() const {
    return owner_ != nullptr ? owner_->module() : module_;
}

std::string Analysis::module_prefix(const std::vector<std::string>& path) {
    if (path.empty()) {
        return {};
    }
    std::string prefix;
    for (const std::string& part : path) {
        prefix += std::format("{}{}", part.size(), part);
    }
    return prefix + '_';
}

const Function* Analysis::find_function(std::string_view name) const {
    const auto it = functions_by_name_.find(name);
    return it == functions_by_name_.end() ? nullptr : it->second;
}

const EnumCase* Analysis::enum_case_of(const ast::Expr& expr) const {
    const auto it = enum_cases_.find(&expr);
    return it == enum_cases_.end() ? nullptr : it->second;
}

const Function* Analysis::function_of(const ast::FunctionDecl& decl) const {
    const auto it = function_decls_.find(&decl);
    return it == function_decls_.end() ? nullptr : it->second;
}

std::optional<Type> Analysis::type_of(const ast::Expr& expr) const {
    const auto it = expr_types_.find(&expr);
    if (it == expr_types_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<Symbol> Analysis::symbol_of(const ast::NameExpr& expr) const {
    const auto it = symbols_.find(&expr);
    if (it == symbols_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const Variable* Analysis::variable_of(const ast::VarDeclStmt& stmt) const {
    const auto it = var_decls_.find(&stmt);
    return it == var_decls_.end() ? nullptr : it->second;
}

std::optional<Member> Struct::find_member(std::string_view name) const {
    for (const Struct* s = this; s != nullptr; s = s->base_) {
        if (const auto it = s->members_.find(name); it != s->members_.end()) {
            return it->second;
        }
    }
    return std::nullopt;
}

const Function* Struct::find_operator(ast::OverloadableOp op, std::size_t arity) const {
    for (const auto& method : methods_) {
        if (method->op() == op && method->params().size() == arity && !method->is_static()) {
            return method.get();
        }
    }
    return nullptr;
}

std::optional<Member> Analysis::member_of(const ast::MemberExpr& expr) const {
    const auto it = members_.find(&expr);
    if (it == members_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const Function* Analysis::operator_of(const ast::Expr& expr) const {
    const auto it = operators_.find(&expr);
    return it == operators_.end() ? nullptr : it->second;
}

const std::vector<const Field*>*
Analysis::literal_fields_of(const ast::StructLiteralExpr& expr) const {
    const auto it = literal_fields_.find(&expr);
    return it == literal_fields_.end() ? nullptr : &it->second;
}

std::span<const std::optional<std::uint32_t>>
Analysis::call_args_of(const ast::CallExpr& expr) const {
    const auto it = call_args_.find(&expr);
    if (it == call_args_.end()) {
        return {};
    }
    return it->second;
}

const Analysis::ForInVariables* Analysis::for_in_of(const ast::ForInStmt& stmt) const {
    const auto it = for_ins_.find(&stmt);
    return it == for_ins_.end() ? nullptr : &it->second;
}

Type Analysis::list_type(Type element) const {
    return compound_type(TypeKind::List, element);
}

Type Analysis::optional_type(Type inner) const {
    return compound_type(TypeKind::Optional, inner);
}

Type Analysis::set_type(Type element) const {
    return compound_type(TypeKind::Set, element);
}

Type Analysis::map_type(Type key, Type value) const {
    const auto id = std::tuple{key.kind(), key.node(), value.kind(), value.node()};
    if (const auto it = map_types_.find(id); it != map_types_.end()) {
        return {TypeKind::Map, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = std::format("Map<{}, {}>", key.name(), value.name());
    node->key = key;
    node->element = value;
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    map_types_.emplace(id, p);
    return {TypeKind::Map, p};
}

Type Analysis::array_type(Type element, std::uint64_t size) const {
    const auto id = std::tuple{element.kind(), element.node(), size};
    if (const auto it = array_types_.find(id); it != array_types_.end()) {
        return {TypeKind::Array, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = std::format("{}[{}]", element.name(), size);
    node->element = element;
    node->array_size = size;
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    array_types_.emplace(id, p);
    return {TypeKind::Array, p};
}

std::string Analysis::cpp_name(const ast::Decl& decl) {
    std::string_view name;
    if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(&decl)) {
        name = fn->name().name;
    } else if (const auto* st = ast::dyn_cast<ast::StructDecl>(&decl)) {
        name = st->name().name;
    }
    const ast::ExternCpp* info = decl.extern_cpp();
    if (info && !info->specialization.empty()) {
        name = info->specialization;
    }
    const auto* fn = ast::dyn_cast<ast::FunctionDecl>(&decl);
    if (fn != nullptr && fn->is_constant() && (info == nullptr || info->ns.empty())) {
        return std::string{name}; // C のマクロのこともあるので、`::` を付けない
    }
    if (info == nullptr || info->ns.empty()) {
        return std::format("::{}", name);
    }
    return std::format("::{}::{}", info->ns, name);
}

Type Analysis::pointer_type(Type pointee, bool is_const) const {
    return compound_type(TypeKind::Pointer, pointee, is_const);
}

Type Analysis::compound_type(TypeKind kind, Type element, bool flag) const {
    auto& by_kind = list_types_[element.node()];
    // 種類（7 ビット）・flag（1 ビット）・中の型の種類（8 ビット）
    const auto key =
        static_cast<std::uint16_t>((static_cast<unsigned>(kind) << 9U) | (flag ? 0x100U : 0U) |
                                   static_cast<unsigned>(element.kind()));
    if (const auto it = by_kind.find(key); it != by_kind.end()) {
        return {kind, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    if (kind == TypeKind::List) {
        node->name = std::format("List<{}>", element.name());
    } else if (kind == TypeKind::Slice || kind == TypeKind::SpanView) {
        node->name =
            std::format("{}<{}>", kind == TypeKind::Slice ? "Slice" : "Span", element.name());
    } else if (kind == TypeKind::Pointer) {
        node->name = std::format("*{}{}", flag ? "const " : "", element.name());
        node->const_pointee = flag;
    } else if (kind == TypeKind::Mutex) {
        node->name = std::format("Mutex<{}>", element.name());
    } else if (kind == TypeKind::Atomic) {
        node->name = std::format("Atomic<{}>", element.name());
    } else if (kind == TypeKind::Channel) {
        node->name = std::format("Channel<{}>", element.name());
    } else if (kind == TypeKind::ThreadHandle) {
        node->name = std::format("thread.Handle<{}>", element.name());
    } else if (kind == TypeKind::Set) {
        node->name = std::format("Set<{}>", element.name());
    } else {
        node->name = std::format("{}?", element.name());
    }
    node->element = element;
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    by_kind.emplace(key, p);
    return {kind, p};
}

std::optional<Type> Analysis::optional_wrap_of(const ast::Expr& expr) const {
    const auto it = optional_wraps_.find(&expr);
    if (it == optional_wraps_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const Analysis::IfBinding* Analysis::if_binding_of(const ast::IfStmt& stmt) const {
    const auto it = if_bindings_.find(&stmt);
    return it == if_bindings_.end() ? nullptr : &it->second;
}

Type Analysis::result_type(Type ok, Type err) const {
    const auto id = std::tuple{ok.kind(), ok.node(), err.kind(), err.node()};
    if (const auto it = result_types_.find(id); it != result_types_.end()) {
        return {TypeKind::Result, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = std::format("Result<{}, {}>", ok.name(), err.name());
    node->element = ok;
    node->key = err;
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    result_types_.emplace(id, p);
    return {TypeKind::Result, p};
}

Type Analysis::function_type(std::span<const Type> params, Type ret, bool is_c) const {
    std::vector<std::pair<TypeKind, const TypeNode*>> id;
    id.reserve(params.size() + 2);
    id.emplace_back(is_c ? TypeKind::CFunction : TypeKind::Function, nullptr);
    id.emplace_back(ret.kind(), ret.node());
    for (const Type param : params) {
        id.emplace_back(param.kind(), param.node());
    }
    const TypeKind kind = is_c ? TypeKind::CFunction : TypeKind::Function;
    if (const auto it = function_types_.find(id); it != function_types_.end()) {
        return {kind, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = is_c ? "extern fn(" : "fn(";
    bool first = true;
    for (const Type param : params) {
        node->name += first ? "" : ", ";
        node->name += param.name();
        first = false;
    }
    node->name += ')';
    if (!ret.is_void()) {
        node->name += std::format(" -> {}", ret.name());
    }
    node->args.assign(params.begin(), params.end());
    node->element = ret;
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    function_types_.emplace(std::move(id), p);
    return {kind, p};
}

bool Analysis::is_copyable(Type type) {
    if (type.is_list() || type.is_array()) {
        return is_copyable(type.element());
    }
    const Struct* st = type.as_struct();
    return st == nullptr || st->is_class() || !st->is_unique();
}

Type Analysis::tuple_type(std::span<const Type> elements) const {
    std::vector<std::pair<TypeKind, const TypeNode*>> id;
    id.reserve(elements.size());
    for (const Type element : elements) {
        id.emplace_back(element.kind(), element.node());
    }
    if (const auto it = tuple_types_.find(id); it != tuple_types_.end()) {
        return {TypeKind::Tuple, it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = "(";
    bool first = true;
    for (const Type element : elements) {
        node->name += first ? "" : ", ";
        node->name += element.name();
        first = false;
    }
    node->name += ')';
    node->args.assign(elements.begin(), elements.end());
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    tuple_types_.emplace(std::move(id), p);
    return {TypeKind::Tuple, p};
}

const Analysis::Lambda* Analysis::lambda_of(const ast::LambdaExpr& expr) const {
    const auto it = lambdas_.find(&expr);
    return it == lambdas_.end() ? nullptr : &it->second;
}

Type Analysis::instance_type(const Struct& st, std::span<const Type> args) const {
    if (std::ranges::equal(args, st.type_params())) {
        return st.type();
    }
    std::vector<std::pair<TypeKind, const TypeNode*>> key_args;
    key_args.reserve(args.size());
    for (const Type arg : args) {
        key_args.emplace_back(arg.kind(), arg.node());
    }
    auto id = std::pair{&st, std::move(key_args)};
    if (const auto it = instance_types_.find(id); it != instance_types_.end()) {
        return Type{st.kind(), it->second};
    }
    auto node = std::make_unique<TypeNode>();
    node->name = std::format("{}<", st.name());
    bool first = true;
    for (const Type arg : args) {
        node->name += first ? "" : ", ";
        node->name += arg.name();
        first = false;
    }
    node->name += '>';
    node->struct_decl = &st;
    node->cpp_prefix = st.type().node()->cpp_prefix;
    node->args.assign(args.begin(), args.end());
    const TypeNode* p = list_nodes_.emplace_back(std::move(node)).get();
    instance_types_.emplace(std::move(id), p);
    return Type{st.kind(), p};
}

std::span<const Type> Analysis::receiver_params(Type receiver) {
    const Struct* st = receiver.as_struct();
    if (st == nullptr || st->type_params().size() != receiver.args().size()) {
        return {};
    }
    return st->type_params();
}

Type Analysis::substitute(Type type, std::span<const Type> params,
                          std::span<const Type> args) const {
    if (params.empty()) {
        return type;
    }
    const auto sub = [&](Type t) { return substitute(t, params, args); };
    switch (type.kind()) {
        case TypeKind::Param:
            for (std::size_t i = 0; i < params.size() && i < args.size(); ++i) {
                if (nth(params, i) == type) {
                    return nth(args, i);
                }
            }
            return type;
        case TypeKind::List:
        case TypeKind::Set:
        case TypeKind::Optional: {
            const Type element = sub(type.element());
            if (element.is_error()) {
                return TypeKind::Error;
            }
            if (type.is_list()) {
                return list_type(element);
            }
            return type.is_set() ? set_type(element) : optional_type(element);
        }
        case TypeKind::Pointer: {
            const Type element = sub(type.element());
            return element.is_error() ? Type{TypeKind::Error}
                                      : pointer_type(element, type.is_const_pointer());
        }
        case TypeKind::Mutex:
        case TypeKind::Atomic:
        case TypeKind::Channel:
        case TypeKind::ThreadHandle: {
            const Type element = sub(type.element());
            return element.is_error() ? Type{TypeKind::Error} : sync_type(type.kind(), element);
        }
        case TypeKind::Slice:
        case TypeKind::SpanView:
            return view_type(sub(type.element()), type.kind() == TypeKind::SpanView);
        case TypeKind::Array: {
            const Type element = sub(type.element());
            return element.is_error() ? Type{TypeKind::Error}
                                      : array_type(element, type.array_size());
        }
        case TypeKind::Map:
        case TypeKind::Result: {
            const Type key = sub(type.key());
            const Type element = sub(type.element());
            if (key.is_error() || element.is_error()) {
                return TypeKind::Error;
            }
            return type.is_map() ? map_type(key, element) : result_type(element, key);
        }
        case TypeKind::Struct:
        case TypeKind::Class: {
            if (type.args().empty()) {
                return type;
            }
            std::vector<Type> new_args;
            for (const Type arg : type.args()) {
                new_args.push_back(sub(arg));
                if (new_args.back().is_error()) {
                    return TypeKind::Error;
                }
            }
            return instance_type(*type.as_struct(), new_args);
        }
        case TypeKind::Function: {
            std::vector<Type> new_params;
            for (const Type param : type.params()) {
                new_params.push_back(sub(param));
                if (new_params.back().is_error()) {
                    return TypeKind::Error;
                }
            }
            const Type ret = sub(type.return_type());
            if (ret.is_error()) {
                return TypeKind::Error;
            }
            return function_type(new_params, ret);
        }
        case TypeKind::Tuple: {
            std::vector<Type> new_elements;
            for (const Type element : type.elements()) {
                new_elements.push_back(sub(element));
                if (new_elements.back().is_error()) {
                    return TypeKind::Error;
                }
            }
            return tuple_type(new_elements);
        }
        default:
            return type;
    }
}

std::span<const Type> Analysis::type_args_of(const ast::CallExpr& expr) const {
    const auto it = call_type_args_.find(&expr);
    if (it == call_type_args_.end()) {
        return {};
    }
    return it->second;
}

std::optional<std::uint32_t> Analysis::result_case_of(const ast::CallExpr& expr) const {
    const auto it = result_cases_.find(&expr);
    return it == result_cases_.end() ? std::nullopt : std::optional{it->second};
}

std::optional<std::uint32_t> Analysis::result_pattern_case_of(const ast::Pattern& pattern) const {
    const auto it = result_pattern_cases_.find(&pattern);
    return it == result_pattern_cases_.end() ? std::nullopt : std::optional{it->second};
}

const Variable* Analysis::try_holder_of(const ast::TryExpr& expr) const {
    const auto it = try_holders_.find(&expr);
    return it == try_holders_.end() ? nullptr : it->second;
}

const Analysis::Match* Analysis::match_of(const ast::MatchExpr& expr) const {
    const auto it = matches_.find(&expr);
    return it == matches_.end() ? nullptr : &it->second;
}

const Variable* Analysis::pattern_var_of(const ast::Pattern& pattern) const {
    const auto it = pattern_vars_.find(&pattern);
    return it == pattern_vars_.end() ? nullptr : it->second;
}

const EnumCase* Analysis::pattern_case_of(const ast::Pattern& pattern) const {
    const auto it = pattern_cases_.find(&pattern);
    return it == pattern_cases_.end() ? nullptr : it->second;
}

std::optional<BuiltinMember> Analysis::builtin_member_of(const ast::MemberExpr& expr) const {
    const auto it = builtin_members_.find(&expr);
    if (it == builtin_members_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<Type> Analysis::conversion_of(const ast::CallExpr& expr) const {
    const auto it = conversions_.find(&expr);
    if (it == conversions_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const Analysis::Construction* Analysis::construction_of(const ast::CallExpr& expr) const {
    const auto it = constructions_.find(&expr);
    return it == constructions_.end() ? nullptr : &it->second;
}

std::optional<Type> Analysis::box_of(const ast::Expr& expr) const {
    const auto it = boxes_.find(&expr);
    if (it == boxes_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const Analysis::Construction* Analysis::super_call_of(const ast::CallExpr& expr) const {
    const auto it = super_calls_.find(&expr);
    return it == super_calls_.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------
// Analyzer
// ---------------------------------------------------------------------------

class Analyzer {
public:
    Analyzer(Analysis& result, diag::DiagnosticEngine& diagnostics)
        : result_(result), diagnostics_(diagnostics) {}

    // builtin_member_names() の中身（メンバの表は private なので、ここから引く）。
    static std::vector<BuiltinMemberName> member_names(Type object) {
        std::vector<BuiltinMemberName> names;
        for (const BuiltinMemberInfo& info : kBuiltinMembers) {
            if (info.object == object.kind() && find_builtin_member(object, info.name)) {
                names.push_back({.name = info.name, .is_method = info.is_method});
            }
        }
        return names;
    }

    void run(std::span<const ModuleInput> modules) {
        scopes_.emplace_back(); // 組み込み関数
        scopes_.back().emplace("println", Entry{.symbol = BuiltinFunction::Println, .span = {}});
        scopes_.back().emplace("print", Entry{.symbol = BuiltinFunction::Print, .span = {}});
        scopes_.emplace_back(); // トップレベル（検査中のモジュールのもの。enter_module）
        module_scopes_.resize(modules.size());
        modules_.resize(modules.size());
        for (const ModuleInput& m : modules) {
            result_.module_paths_.push_back(m.path);
        }
        result_.module_imports_.resize(modules.size());
        for (const ModuleInput& m : modules) {
            auto& headers = result_.module_cpp_includes_.emplace_back();
            for (const ast::CppInclude& include : m.file->cpp_includes) {
                if (std::ranges::find(headers, include.header) == headers.end()) {
                    headers.emplace_back(include.header);
                }
            }
        }
        resolve_imports(modules);
        check_import_cycles();

        // struct の名前を先に登録する（関数の引数やフィールドの型に使えるように）
        for (std::uint32_t m = 0; m < modules.size(); ++m) {
            enter_module(m);
            for (const ast::Decl* decl : modules.subspan(m, 1).front().file->decls) {
                if (const auto* st = ast::dyn_cast<ast::StructDecl>(decl)) {
                    declare_struct(*st);
                } else if (const auto* en = ast::dyn_cast<ast::EnumDecl>(decl)) {
                    declare_enum(*en);
                }
            }
        }
        import_names(/*functions=*/false);
        for (const auto& st : result_.structs_) {
            enter_module(st->module());
            resolve_constraints(st->decl().type_params(), st->type_params());
        }
        for (std::uint32_t m = 0; m < modules.size(); ++m) {
            enter_module(m);
            for (const ast::Decl* decl : modules.subspan(m, 1).front().file->decls) {
                if (const auto* fn = ast::dyn_cast<ast::FunctionDecl>(decl)) {
                    declare_function(*fn);
                }
            }
        }
        import_names(/*functions=*/true);
        import_native_names();
        for (const auto& st : result_.structs_) {
            enter_module(st->module());
            resolve_bases(*st);
        }
        check_inheritance_cycles();
        // 基底 class のメンバを先に登録する（派生 class のメンバと名前を比べるため）
        for (Struct* st : structs_by_depth()) {
            enter_module(st->module());
            declare_members(*st);
        }
        for (const auto& en : result_.enums_) {
            enter_module(en->module());
            declare_enum_cases(*en);
        }
        members_declared_ = true;
        for (const PendingSendable& p : pending_sendable_) {
            if (!is_sendable(p.type)) {
                report_not_sendable(p.type, p.at, p.message);
            }
        }
        for (const auto& st : result_.structs_) {
            enter_module(st->module());
            check_inheritance(*st);
        }
        for (const auto& st : result_.structs_) {
            if (st->is_extern()) {
                check_extern_struct(*st);
            }
            if (st->is_class()) {
                enter_module(st->module());
                check_shared_class(*st);
            }
        }
        for (const auto& fn : result_.functions_) {
            if (fn->is_extern()) {
                check_extern_function(*fn);
            }
        }
        decide_value_params();
        check_recursive_structs();
        decide_enum_boxes();
        for (const auto& st : result_.structs_) {
            enter_module(st->module());
            check_field_defaults(*st);
        }
        for (const auto& fn : result_.functions_) {
            enter_module(fn->module());
            check_param_defaults(*fn);
        }
        for (const auto& st : result_.structs_) {
            enter_module(st->module());
            for (const auto& method : st->methods_) {
                check_param_defaults(*method);
            }
        }
        for (const auto& fn : result_.functions_) {
            enter_module(fn->module());
            check_function(*fn);
        }
        for (const auto& st : result_.structs_) {
            if (st->is_interface()) {
                continue; // interface のメソッドは宣言だけ（本体は check_interface_decl
                          // で報告する）
            }
            enter_module(st->module());
            for (const auto& method : st->methods_) {
                check_function(*method);
            }
        }
        enter_module(0);
    }

private:
    struct Entry {
        Symbol symbol;
        // 宣言したところの名前（組み込み関数は空）。
        Span span;
        // symbol が BuiltinFunction::Native のとき、その名前の標準ライブラリの関数（同じ名前の
        // ほかの行は native_overloads で探す）。
        const NativeFunction* native = nullptr;
    };

    using Scope = std::unordered_map<std::string_view, Entry>;

    // ループの中にいる間の、break / continue の行き先の状態。
    struct Loop {
        FlowJoin breaks;
        FlowJoin continues;
    };

    // Analyzer は analyze() の間だけ使う短命なオブジェクトで、コピーも代入もしない
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    Analysis& result_;
    diag::DiagnosticEngine& diagnostics_;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    std::vector<Scope> scopes_;
    // モジュールごとのトップレベルのスコープ。検査中のモジュールのものは scopes_[1] に入れて
    // あり、ここの同じ位置は空（enter_module）。
    std::vector<Scope> module_scopes_;
    // 検査中のモジュール。
    std::uint32_t current_module_ = 0;

    // モジュールの import。
    struct ModuleImports {
        // `import a.b;` の b → モジュール
        std::unordered_map<std::string_view, std::uint32_t> aliases;

        // `import a.b { X };` の X と、そのモジュール
        struct Named {
            ast::Identifier name;
            std::uint32_t module;
            source::Span path_span;
        };

        std::vector<Named> names;
        // `import std.math;` の math → 標準ライブラリのモジュールの名前
        std::unordered_map<std::string_view, std::string_view> native_aliases;
        // `import std.math { sqrt };` の sqrt と、そのモジュールの名前
        std::vector<std::pair<ast::Identifier, std::string_view>> native_names;
        // import したモジュールと、パスを書いた所（書いた順。循環の検出に使う）
        std::vector<std::pair<std::uint32_t, source::Span>> edges;
    };

    std::vector<ModuleImports> modules_;
    // `math.sqrt` を引いたときの Entry（標準ライブラリのモジュールと名前 → Entry）。
    std::map<std::pair<std::string_view, std::string_view>, Entry> native_entries_;

    // 標準ライブラリの関数の型（signature を読んだもの）。
    struct NativeSignature {
        Type ret = TypeKind::Error;
        std::vector<Type> params;
    };

    std::unordered_map<const NativeFunction*, NativeSignature> native_signatures_;
    // public でない名前を使ったと報告した `vec.Name`（名前の文字列の先頭）。
    std::set<const char*> reported_private_;
    // 引いている名前を書いた所（lookup_qualified の報告に使う）。
    std::optional<Span> qualified_use_span_;
    // 検査中の関数。
    Function* function_ = nullptr;
    FlowState flow_;
    std::vector<Loop> loops_;
    // 検査している defer の本体の深さ（0 なら defer の外）。
    int defer_depth_ = 0;
    // 検査している unsafe ブロックの深さ（unsafe 関数の本体なら 1 から。0 なら unsafe の外）。
    int unsafe_depth_ = 0;
    // struct のフィールドと enum のケースをすべて登録したら true（それまでは、別のスレッドに
    // 渡せる型かどうかを決められない）。
    bool members_declared_ = false;

    // 後で調べる「別のスレッドに渡せる型か」（members_declared_ の前に書いた Mutex<T> など）。
    struct PendingSendable {
        Type type;
        Span at;
        std::string message;
    };

    std::vector<PendingSendable> pending_sendable_;
    // 検査中のコンストラクタの最初の文の `super(...)`（なければ nullptr）。
    const ast::CallExpr* allowed_super_call_ = nullptr;
    const ast::CallExpr* super_call_ = nullptr;
    // match を書けない所（フィールドのデフォルト値など）を検査している間、その所の名前。
    std::string_view no_match_context_;
    // 未初期化のエラーを報告済みの変数（同じ変数について何度も報告しない）。
    std::vector<const Variable*> reported_uninitialized_;
    // 検査中の文の中で、変数（Variable::index()）を使った回数（同じ文の中で使った後に移すのを
    // 見つけるため）。
    std::unordered_map<std::uint32_t, std::uint32_t> stmt_uses_;
    // 変数（Variable::index()）の値を最後に移した所。
    std::unordered_map<std::uint32_t, Span> moved_at_;
    // オーバーロードした関数・メソッド。最初に宣言したもの → 同じ名前のすべて（宣言順）。
    std::unordered_map<const Function*, std::vector<const Function*>> overloads_;
    // 今の宣言の中で使える型引数（struct の型引数、メソッド自身の型引数の順）。
    std::vector<Type> type_params_in_scope_;
    // 型引数の TypeNode（制約を後から書き込むため、書き換えられるものを持っておく）。
    std::unordered_map<const TypeNode*, TypeNode*> param_nodes_;

    // 検査中のラムダ 1 つ分の状態。
    struct LambdaContext {
        Analysis::Lambda* info = nullptr;
        // ラムダの中で作った変数は、この位置から後ろ（Variable::index()）。
        std::uint32_t first_var = 0;
        // 戻り値の型。nullopt ならまだ決まっていない（最初の return の値から決める）。
        std::optional<Type> return_type;
        // 戻り値の型を決めたところ（置かれた場所の関数型から決めたときは nullopt）。
        std::optional<Span> return_declared;
        // 関数の外に持ち出せない（`[ref x]` でキャプチャした・escaping でない関数型の引数を
        // キャプチャした）なら、その理由と場所。
        std::optional<std::string> scoped_reason;
        Span scoped_at;

        // 所有権をラムダに移してキャプチャした（コピーできない値の）変数と、最初に使った所。
        struct OwnedCapture {
            const Variable* var;
            Span at;
        };

        std::vector<OwnedCapture> owned_captures;
    };

    // 関数の外に持ち出せないラムダ・関数型の引数を置いてよい式（escaping でない関数型の引数に
    // 渡す式、呼び出す式）。
    const ast::Expr* scoped_ok_ = nullptr;

    // 検査中のラムダ（外側から順）。中のラムダを検査している間も外側の要素への参照が
    // 無効にならないよう、deque にする。
    std::deque<LambdaContext> lambda_stack_;

    void report(Diagnostic diagnostic) { diagnostics_.report(std::move(diagnostic)); }

    // -----------------------------------------------------------------------
    // スコープ
    // -----------------------------------------------------------------------

    // -----------------------------------------------------------------------
    // モジュール
    // -----------------------------------------------------------------------

    // モジュール m を検査する（トップレベルのスコープを m のものにする）。
    void enter_module(std::uint32_t m) {
        if (m == current_module_) {
            return;
        }
        std::swap(scopes_.at(1), module_scopes_.at(current_module_));
        std::swap(scopes_.at(1), module_scopes_.at(m));
        current_module_ = m;
    }

    static std::string join_path(std::span<const ast::Identifier> path) {
        std::string s;
        for (const ast::Identifier& part : path) {
            s += s.empty() ? "" : ".";
            s += part.name;
        }
        return s;
    }

    static std::string join_path(const std::vector<std::string>& path) {
        std::string s;
        for (const std::string& part : path) {
            s += s.empty() ? "" : ".";
            s += part;
        }
        return s;
    }

    // 各モジュールの import を、modules の中のモジュールに結び付ける。
    void resolve_imports(std::span<const ModuleInput> modules) {
        std::unordered_map<std::string, std::uint32_t> by_path;
        for (std::uint32_t i = 0; i < modules.size(); ++i) {
            if (const ModuleInput& input = modules.subspan(i, 1).front(); !input.path.empty()) {
                by_path.emplace(join_path(input.path), i);
            }
        }
        for (std::uint32_t m = 0; m < modules.size(); ++m) {
            ModuleImports& imports = modules_.at(m);
            const ModuleInput& input = modules.subspan(m, 1).front();
            for (std::size_t i = 0; i < input.file->imports.size(); ++i) {
                const ast::ImportDecl& import = input.file->imports.subspan(i, 1).front();
                if (import.path.empty()) {
                    continue; // 構文エラー（報告済み）
                }
                const std::string path = join_path(import.path);
                if (import.path.front().name == "std" &&
                    !(import.path.size() == 2 && is_source_module(import.path.back().name))) {
                    resolve_native_import(import, imports);
                    continue;
                }
                std::optional<std::uint32_t> resolved;
                std::string expected_file;
                if (input.imports.empty()) {
                    if (const auto it = by_path.find(path); it != by_path.end()) {
                        resolved = it->second;
                    }
                    expected_file = "src/";
                    for (std::size_t k = 0; k < import.path.size(); ++k) {
                        expected_file += k == 0 ? "" : "/";
                        expected_file += import.path.subspan(k, 1).front().name;
                    }
                    expected_file += kirx::source::kExtension;
                } else {
                    resolved = input.imports.at(i).module;
                    expected_file = input.imports.at(i).expected_file;
                }
                if (!resolved) {
                    report(Diagnostic::error(Code::ModuleNotFound,
                                             i18n::format("モジュール `{}` が見つからない", path))
                               .primary(import.path_span)
                               .note(i18n::format("モジュール `{}` は {} に書く", path,
                                                  expected_file)));
                    continue;
                }
                const std::uint32_t target = *resolved;
                if (target != m) {
                    imports.edges.emplace_back(target, import.path_span);
                    auto& list = result_.module_imports_.at(m);
                    if (std::ranges::find(list, target) == list.end()) {
                        list.push_back(target);
                    }
                }
                if (target == m) {
                    report(Diagnostic::error(Code::ImportCycle,
                                             i18n::format("モジュール `{}` が自分自身を import "
                                                          "している",
                                                          path))
                               .primary(import.path_span));
                    continue;
                }
                if (import.has_names) {
                    for (const ast::Identifier& name : import.names) {
                        imports.names.push_back(
                            {.name = name, .module = target, .path_span = import.path_span});
                    }
                    continue;
                }
                const ast::Identifier& alias = import.path.back();
                const auto [found, inserted] = imports.aliases.emplace(alias.name, target);
                if (!inserted && found->second != target) {
                    report(
                        Diagnostic::error(
                            Code::DuplicateDefinition,
                            i18n::format("`{}` という名前のモジュールを 2 つ import している",
                                         alias.name))
                            .primary(import.path_span)
                            .help(i18n::format("片方を `import {} {{ ... }};` のように、使う名前を"
                                               "書く形にする",
                                               path)));
                }
            }
        }
    }

    // モジュールの表示用の名前（入口のモジュールは `main`）。
    std::string module_display_name(std::uint32_t m) const {
        const std::vector<std::string>& path = result_.module_paths_.at(m);
        return path.empty() ? std::string{"main"} : join_path(path);
    }

    // import の循環を探して報告する（docs/spec.md §10。循環 import は許可しない）。
    void check_import_cycles() {
        enum class Mark : std::uint8_t { Unvisited, Active, Done };
        std::vector<Mark> marks(modules_.size(), Mark::Unvisited);
        std::vector<std::uint32_t> stack;
        // 再帰するので std::function にする（GCC 14 は明示的なオブジェクト引数のラムダの中で
        // メンバを使えない）
        std::function<void(std::uint32_t)> visit = [&](std::uint32_t m) {
            marks.at(m) = Mark::Active;
            stack.push_back(m);
            for (const auto& [target, at] : modules_.at(m).edges) {
                if (marks.at(target) == Mark::Active) {
                    // stack の target から m までと、m → target が循環
                    const auto from = std::ranges::find(stack, target);
                    std::string chain;
                    for (auto it = from; it != stack.end(); ++it) {
                        chain += module_display_name(*it) + " → ";
                    }
                    chain += module_display_name(target);
                    report(
                        Diagnostic::error(
                            Code::ImportCycle,
                            i18n::format("モジュールの import が循環している: {}", chain))
                            .primary(at, i18n::format("ここで `{}` を import して循環になる",
                                                      module_display_name(target)))
                            .help(i18n::tr("共通に使う宣言を別のモジュールに移して、両方からそれを "
                                           "import する")));
                } else if (marks.at(target) == Mark::Unvisited) {
                    visit(target);
                }
            }
            stack.pop_back();
            marks.at(m) = Mark::Done;
        };
        for (std::uint32_t m = 0; m < modules_.size(); ++m) {
            if (marks.at(m) == Mark::Unvisited) {
                visit(m);
            }
        }
    }

    // 名前の記号を宣言したモジュール（トップレベルの struct / enum / 関数でなければ nullopt）と、
    // それが公開されているか。
    struct SymbolOwner {
        std::uint32_t module;
        bool is_public;
    };

    static std::optional<SymbolOwner> owner_of(const Symbol& symbol) {
        if (const auto* const* st = std::get_if<const Struct*>(&symbol)) {
            return SymbolOwner{.module = (*st)->module(), .is_public = (*st)->is_public()};
        }
        if (const auto* const* en = std::get_if<const Enum*>(&symbol)) {
            return SymbolOwner{.module = (*en)->module(), .is_public = (*en)->is_public()};
        }
        if (const auto* const* fn = std::get_if<const Function*>(&symbol);
            fn != nullptr && !(*fn)->is_method()) {
            return SymbolOwner{.module = (*fn)->module(), .is_public = (*fn)->is_public()};
        }
        return std::nullopt;
    }

    // `import a.b { X, Y };` の名前を、import したモジュールのスコープに入れる。functions が
    // false なら struct / enum の名前だけ、true なら関数の名前（と、見つからない名前の報告）。
    void import_names(bool functions) {
        for (std::uint32_t m = 0; m < modules_.size(); ++m) {
            enter_module(m);
            for (const ModuleImports::Named& named : modules_.at(m).names) {
                const Scope& scope = module_scopes_.at(named.module);
                const auto it = scope.find(named.name.name);
                const std::optional<SymbolOwner> owner =
                    it == scope.end() ? std::nullopt : owner_of(it->second.symbol);
                const std::string path = join_path(result_.module_paths_.at(named.module));
                if (!owner || owner->module != named.module) {
                    if (functions) {
                        report(Diagnostic::error(Code::UndefinedName,
                                                 i18n::format("モジュール `{}` に `{}` がない",
                                                              path, named.name.name))
                                   .primary(named.name.span));
                    }
                    continue;
                }
                const bool is_function = std::holds_alternative<const Function*>(it->second.symbol);
                if (is_function != functions) {
                    continue;
                }
                if (!owner->is_public) {
                    report(not_public(named.name.span, path, named.name.name, it->second.span));
                    continue;
                }
                declare(named.name, it->second.symbol, i18n::tr("名前"));
            }
        }
    }

    static Diagnostic not_public(Span at, std::string_view module, std::string_view name,
                                 Span declared) {
        return Diagnostic::error(Code::NotPublic,
                                 i18n::format("モジュール `{}` の `{}` は public でないので、ほかの"
                                              "モジュールからは使えない",
                                              module, name))
            .primary(at)
            .secondary(declared, i18n::tr("ここで宣言している"))
            .help(i18n::tr("ほかのモジュールから使うなら、宣言に `public` を付ける"));
    }

    // ---- 標準ライブラリ（stdlib.hpp） --------------------------------------------------

    // `import std.x;` / `import std.x { a, b };` を読む。
    void resolve_native_import(const ast::ImportDecl& import, ModuleImports& imports) {
        const std::string path = join_path(import.path);
        if (import.path.size() != 2 || !is_native_module(import.path.back().name)) {
            report(Diagnostic::error(Code::ModuleNotFound,
                                     i18n::format("標準ライブラリにモジュール `{}` はない", path))
                       .primary(import.path_span)
                       .note(i18n::tr(
                           "標準ライブラリのモジュールは `std.math`・`std.io`・`std.string`")));
            return;
        }
        const std::string_view module = import.path.back().name;
        if (module == "string") {
            // 文字列のメソッドは import しなくても使える
            if (import.has_names) {
                report(Diagnostic::error(
                           Code::UndefinedName,
                           i18n::tr("`std.string` から名前は取り込めない（文字列のメソッド"
                                    "はいつでも使える）"))
                           .primary(import.path_span));
            }
            return;
        }
        if (import.has_names && module == "thread") {
            report(Diagnostic::error(Code::UndefinedName,
                                     i18n::tr("`std.thread` から名前は取り込めない"))
                       .primary(import.path_span)
                       .help(i18n::tr(
                           "`import std.thread;` と書いて `thread.scope(...)` のように使う")));
            return;
        }
        if (import.has_names) {
            for (const ast::Identifier& name : import.names) {
                imports.native_names.emplace_back(name, module);
            }
            return;
        }
        imports.native_aliases.emplace(import.path.back().name, module);
    }

    // `import std.math { sqrt };` の名前を、モジュールのスコープに登録する（関数の宣言の後）。
    void import_native_names() {
        for (std::uint32_t m = 0; m < modules_.size(); ++m) {
            enter_module(m);
            for (const auto& [name, module] : modules_.at(m).native_names) {
                const Entry* entry = native_entry(module, name.name);
                if (entry == nullptr) {
                    report(Diagnostic::error(Code::UndefinedName,
                                             i18n::format("モジュール `std.{}` に `{}` がない",
                                                          module, name.name))
                               .primary(name.span));
                    continue;
                }
                if (declare(name, BuiltinFunction::Native, i18n::tr("名前"))) {
                    scopes_.back().at(name.name).native = entry->native;
                }
            }
        }
    }

    // 標準ライブラリのモジュール module の関数 name の Entry。なければ nullptr。
    const Entry* native_entry(std::string_view module, std::string_view name) {
        const auto key = std::pair{module, name};
        if (const auto it = native_entries_.find(key); it != native_entries_.end()) {
            return &it->second;
        }
        for (const NativeFunction& fn : native_functions()) {
            if (fn.module == module && fn.name == name) {
                Entry entry{.symbol = BuiltinFunction::Native, .span = {}};
                entry.native = &fn;
                return &native_entries_.emplace(key, entry).first->second;
            }
        }
        return nullptr;
    }

    // fn と同じモジュール（メソッドなら同じ受け手）の、同じ名前の行すべて。
    static std::vector<const NativeFunction*> native_overloads(const NativeFunction& fn) {
        std::vector<const NativeFunction*> result;
        for (const NativeFunction& other : native_functions()) {
            if (other.module == fn.module && other.receiver == fn.receiver &&
                other.name == fn.name) {
                result.push_back(&other);
            }
        }
        return result;
    }

    // 型 object の標準ライブラリのメソッド name（最初の行）。なければ nullptr。
    const NativeFunction* find_native_method(Type object, std::string_view name) {
        for (const NativeFunction& fn : native_functions()) {
            if (!fn.receiver.empty() && fn.name == name && native_type(fn.receiver) == object) {
                return &fn;
            }
        }
        return nullptr;
    }

    // 表に書いた型（`int`、`string?`、`List<string>`、`Result<void, string>`）。
    Type native_type(std::string_view text) const {
        while (!text.empty() && text.front() == ' ') {
            text.remove_prefix(1);
        }
        while (!text.empty() && text.back() == ' ') {
            text.remove_suffix(1);
        }
        if (text.ends_with('?')) {
            return result_.optional_type(native_type(text.substr(0, text.size() - 1)));
        }
        if (text.starts_with("List<") && text.ends_with('>')) {
            return result_.list_type(native_type(text.substr(5, text.size() - 6)));
        }
        if (text.starts_with("Callback<") && text.ends_with('>')) {
            return result_.function_type(native_types(text.substr(9, text.size() - 10)),
                                         TypeKind::Void);
        }
        if (text.starts_with("Tuple<") && text.ends_with('>')) {
            return result_.tuple_type(native_types(text.substr(6, text.size() - 7)));
        }
        if (text.starts_with("Result<") && text.ends_with('>')) {
            const std::string_view inner = text.substr(7, text.size() - 8);
            const std::size_t comma = top_level_comma(inner);
            return result_.result_type(native_type(inner.substr(0, comma)),
                                       native_type(inner.substr(comma + 1)));
        }
        if (const std::optional<Type> type = builtin_type(text)) {
            return *type;
        }
        if (text == "void") {
            return TypeKind::Void;
        }
        if (text == "string") {
            return TypeKind::String;
        }
        if (text == "json.Value") {
            return TypeKind::Json;
        }
        std::abort(); // 標準ライブラリの表（stdlib.cpp）の誤り
    }

    // text の、<> の中でない最初の `,` の位置（なければ npos）。
    static std::size_t top_level_comma(std::string_view text) {
        int depth = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char c = text.at(i);
            if (c == '<') {
                ++depth;
            } else if (c == '>') {
                --depth;
            } else if (c == ',' && depth == 0) {
                return i;
            }
        }
        return std::string_view::npos;
    }

    std::vector<Type> native_types(std::string_view types) const {
        std::vector<Type> result;
        while (!types.empty()) {
            const std::size_t comma = top_level_comma(types);
            result.push_back(native_type(types.substr(0, comma)));
            types = comma == std::string_view::npos ? std::string_view{} : types.substr(comma + 1);
        }
        return result;
    }

    const NativeSignature& native_signature(const NativeFunction& fn) {
        if (const auto it = native_signatures_.find(&fn); it != native_signatures_.end()) {
            return it->second;
        }
        const std::string_view sig = fn.signature;
        const std::size_t open = sig.find('(');
        NativeSignature result{
            .ret = native_type(sig.substr(0, open)),
            .params = native_types(sig.substr(open + 1, sig.size() - open - 2)),
        };
        return native_signatures_.emplace(&fn, std::move(result)).first->second;
    }

    // 標準ライブラリの関数・メソッドの呼び出し。candidates は同じ名前の行（1 つ以上）。
    // callee はメソッドの呼び出しなら `s.trim` の部分（object が受け手の型）。
    // 数のリテラル（`3`、`-1.5`。括弧で囲んでもよい）なら true。
    static bool is_number_literal(const ast::Expr* expr) {
        expr = strip_parens(expr);
        if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(expr);
            unary != nullptr && unary->op() == ast::UnaryOp::Neg) {
            expr = strip_parens(unary->operand());
        }
        return ast::isa<ast::IntegerLiteralExpr>(*expr) || ast::isa<ast::FloatLiteralExpr>(*expr);
    }

    // まだ調べていない引数（known が nullopt）を、型を決めずに調べる。
    void check_literal_args(std::span<ast::Expr* const> args,
                            std::vector<std::optional<Type>>& known) {
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (!known.at(i)) {
                known.at(i) = check_expr(args.subspan(i, 1).front(), std::nullopt);
            }
        }
    }

    Type check_native_call(const ast::CallExpr& expr,
                           const std::vector<const NativeFunction*>& candidates,
                           const ast::MemberExpr* callee, Type object) {
        const NativeFunction& first = *candidates.front();
        const std::string name = first.module.empty()
                                     ? std::string{first.name}
                                     : std::format("{}.{}", first.module, first.name);
        const std::size_t count = native_signature(first).params.size();
        if (!reject_named_args(expr, name) || !check_arg_count(expr, name, count, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const NativeFunction* chosen = &first;
        if (candidates.size() == 1) {
            std::size_t i = 0;
            for (const ast::Expr* arg : expr.args()) {
                const Type param = native_signature(first).params.at(i);
                require_type(arg, check_expr(arg, param), param, std::nullopt);
                ++i;
            }
        } else {
            // 引数の型で選ぶ（数値の変換はしない）。数のリテラル（`3`、`-1.5`）は、ほかの引数で
            // 選べたらその型にする（`math.max(n, 0)` の n が i64 なら 0 も i64）
            const auto args = expr.args();
            std::vector<std::optional<Type>> known(args.size());
            for (std::size_t i = 0; i < args.size(); ++i) {
                const ast::Expr* arg = args.subspan(i, 1).front();
                if (!is_number_literal(arg)) {
                    known.at(i) = check_expr(arg, std::nullopt);
                }
            }
            if (std::ranges::any_of(
                    known, [](const std::optional<Type>& t) { return t && t->is_error(); })) {
                check_literal_args(args, known);
                return record(&expr, TypeKind::Error);
            }
            const auto matches = [&](const NativeFunction& candidate) {
                const auto& params = native_signature(candidate).params;
                for (std::size_t i = 0; i < known.size(); ++i) {
                    if (known.at(i) && *known.at(i) != params.at(i)) {
                        return false;
                    }
                }
                return true;
            };
            const auto viable =
                std::ranges::count_if(candidates, [&](const auto* c) { return matches(*c); });
            chosen = nullptr;
            if (viable == 1) {
                chosen =
                    *std::ranges::find_if(candidates, [&](const auto* c) { return matches(*c); });
                for (std::size_t i = 0; i < known.size(); ++i) {
                    if (!known.at(i)) {
                        const Type param = native_signature(*chosen).params.at(i);
                        const ast::Expr* arg = args.subspan(i, 1).front();
                        const Type type = check_expr(arg, param);
                        require_type(arg, type, param, std::nullopt);
                        known.at(i) = type.is_error() ? type : param;
                    }
                }
            } else {
                // リテラルだけで決まらない（`math.min(1, 2)`）ときは、リテラルの既定の型で選ぶ
                check_literal_args(args, known);
                for (const NativeFunction* candidate : candidates) {
                    if (matches(*candidate)) {
                        chosen = candidate;
                        break;
                    }
                }
            }
            std::vector<Type> types;
            types.reserve(known.size());
            for (const std::optional<Type>& t : known) {
                types.push_back(t.value_or(TypeKind::Error));
            }
            if (std::ranges::any_of(types, [](Type t) { return t.is_error(); })) {
                return record(&expr, TypeKind::Error);
            }
            if (chosen == nullptr) {
                std::string given;
                for (const Type t : types) {
                    given += given.empty() ? "" : ", ";
                    given += t.name();
                }
                std::string accepted;
                for (const NativeFunction* candidate : candidates) {
                    accepted += accepted.empty() ? "" : i18n::tr("、");
                    accepted += std::format("`{}`", candidate->signature);
                }
                report(Diagnostic::error(Code::TypeMismatch,
                                         i18n::format("`{}` に ({}) は渡せない", name, given))
                           .primary(expr.span())
                           .note(i18n::format("受け取れる型: {}", accepted))
                           .help(i18n::tr("整数と小数を混ぜるときは `f64(x)` のように変換する")));
                return record(&expr, TypeKind::Error);
            }
        }
        result_.native_calls_.insert_or_assign(&expr, chosen);
        const Type ret = native_signature(*chosen).ret;
        if (callee != nullptr) {
            static_cast<void>(object);
            return record(&expr, chain_result(*callee, ret));
        }
        return record(&expr, ret);
    }

    // `vec.Name`（import したモジュール vec の公開された名前 Name）を引く。なければ nullptr。
    // public でない名前なら E0358 を報告して（同じ所では 1 回だけ）、その名前を返す。
    const Entry* lookup_qualified(std::string_view alias, std::string_view name) {
        const auto& natives = modules_.at(current_module_).native_aliases;
        if (const auto native = natives.find(alias); native != natives.end()) {
            return native_entry(native->second, name);
        }
        const auto& aliases = modules_.at(current_module_).aliases;
        const auto it = aliases.find(alias);
        if (it == aliases.end()) {
            return nullptr;
        }
        const Scope& scope = module_scopes_.at(it->second);
        const auto found = scope.find(name);
        if (found == scope.end()) {
            return nullptr;
        }
        const std::optional<SymbolOwner> owner = owner_of(found->second.symbol);
        if (!owner || owner->module != it->second) {
            return nullptr;
        }
        if (!owner->is_public && reported_private_.insert(alias.data()).second) {
            // alias は `vec.Name` の名前（Arena の文字列）の一部なので、使った所ごとに違う
            const Span at{.file = found->second.span.file, .begin = 0, .end = 0};
            report(not_public(qualified_use_span_.value_or(at),
                              join_path(result_.module_paths_.at(it->second)), name,
                              found->second.span));
        }
        return &found->second;
    }

    // name を引く（内側のスコープから順に。`vec.Name` なら import したモジュールから）。
    const Entry* lookup(const ast::Identifier& name) {
        qualified_use_span_ = name.span;
        const Entry* entry = lookup(name.name);
        qualified_use_span_.reset();
        return entry;
    }

    const Entry* lookup(std::string_view name) {
        if (const std::size_t dot = name.find('.'); dot != std::string_view::npos) {
            return lookup_qualified(name.substr(0, dot), name.substr(dot + 1));
        }
        for (const Scope& scope : scopes_ | std::views::reverse) {
            if (const auto found = scope.find(name); found != scope.end()) {
                return &found->second;
            }
        }
        return nullptr;
    }

    // 一番内側のスコープに name を登録する。同じスコープにすでにあれば報告して false。
    bool declare(const ast::Identifier& name, Symbol symbol, std::string_view what) {
        if (!modules_.empty() && modules_.at(current_module_).aliases.contains(name.name)) {
            report(Diagnostic::error(Code::DuplicateDefinition,
                                     i18n::format("`{}` は import したモジュールの名前なので、{}の"
                                                  "名前には使えない",
                                                  name.name, what))
                       .primary(name.span));
            return false;
        }
        auto& scope = scopes_.back();
        if (const auto found = scope.find(name.name); found != scope.end()) {
            report(
                Diagnostic::error(Code::DuplicateDefinition,
                                  i18n::format("{} `{}` はすでに宣言されている", what, name.name))
                    .primary(name.span, i18n::tr("同じ名前をもう一度宣言している"))
                    .secondary(found->second.span, i18n::tr("最初の宣言はここ")));
            return false;
        }
        scope.emplace(name.name, Entry{.symbol = symbol, .span = name.span});
        return true;
    }

    // -----------------------------------------------------------------------
    // 型の書き方
    // -----------------------------------------------------------------------

    Type resolve_type(const ast::TypeExpr* type) {
        if (const auto* generic = ast::dyn_cast<ast::GenericTypeExpr>(type)) {
            return resolve_generic_type(*generic);
        }
        if (const auto* optional = ast::dyn_cast<ast::OptionalTypeExpr>(type)) {
            const Type inner =
                require_copyable_part(resolve_type(optional->inner()), optional->inner()->span());
            if (inner.is_error()) {
                return TypeKind::Error;
            }
            if (inner.is_void()) {
                report(
                    Diagnostic::error(Code::InvalidVoidType, i18n::tr("`void?` という型は書けない"))
                        .primary(optional->span()));
                return TypeKind::Error;
            }
            return result_.optional_type(inner);
        }
        if (const auto* fn = ast::dyn_cast<ast::FunctionTypeExpr>(type)) {
            return resolve_function_type(*fn);
        }
        if (const auto* tuple = ast::dyn_cast<ast::TupleTypeExpr>(type)) {
            return resolve_tuple_type(*tuple);
        }
        if (const auto* array = ast::dyn_cast<ast::ArrayTypeExpr>(type)) {
            const Type element =
                require_copyable_part(resolve_type(array->element()), array->element()->span());
            if (element.is_error()) {
                return TypeKind::Error;
            }
            if (element.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("配列の要素の型に `void` は使えない"))
                           .primary(array->element()->span()));
                return TypeKind::Error;
            }
            if (array->size() == 0 || array->size() > (std::uint64_t{1} << 24U)) {
                report(Diagnostic::error(Code::UnknownType,
                                         i18n::tr("配列の要素の数は 1 から 16777216 まで"))
                           .primary(array->span()));
                return TypeKind::Error;
            }
            return result_.array_type(element, array->size());
        }
        if (const auto* pointer = ast::dyn_cast<ast::PointerTypeExpr>(type)) {
            const Type pointee = resolve_type(pointer->pointee());
            if (pointee.is_error()) {
                return TypeKind::Error;
            }
            return result_.pointer_type(pointee, pointer->is_const());
        }
        if (ast::isa<ast::AutoTypeExpr>(*type)) {
            report(Diagnostic::error(Code::CannotInferType,
                                     i18n::tr("`auto` は変数の宣言と範囲 for の変数にだけ書ける"))
                       .primary(type->span())
                       .help(i18n::tr("型を書く")));
            return TypeKind::Error;
        }
        const auto* named = ast::dyn_cast<ast::NamedTypeExpr>(type);
        if (named == nullptr) {
            return TypeKind::Error; // 構文エラー（報告済み）
        }
        const std::string_view name = named->name().name;
        for (const Type param : type_params_in_scope_ | std::views::reverse) {
            if (param.name() == name) {
                return param;
            }
        }
        if (const std::optional<Type> builtin = builtin_type(name)) {
            return *builtin;
        }
        if (is_thread_name(name, "Scope")) {
            return TypeKind::ThreadScope;
        }
        if (is_native_name(name, "json", "Value")) {
            return TypeKind::Json;
        }
        if (name == "Mutex" || name == "Atomic" || name == "Channel" ||
            is_thread_name(name, "Handle")) {
            report(Diagnostic::error(Code::UnknownType, i18n::format("`{}` には型引数を書く", name))
                       .primary(named->span())
                       .help(i18n::format("`{}<int>` のように書く", name)));
            return TypeKind::Error;
        }
        if (const Entry* entry = lookup(named->name())) {
            if (const auto* const* st = std::get_if<const Struct*>(&entry->symbol)) {
                result_.type_symbols_.insert_or_assign(type, Symbol{*st});
                if ((*st)->is_generic()) {
                    report(Diagnostic::error(Code::InvalidGeneric,
                                             i18n::format("`{}` には型引数を書く", name))
                               .primary(named->span())
                               .help(i18n::format("`{}` のように書く", (*st)->type().name())));
                    return TypeKind::Error;
                }
                return (*st)->type();
            }
            if (const auto* const* en = std::get_if<const Enum*>(&entry->symbol)) {
                result_.type_symbols_.insert_or_assign(type, Symbol{*en});
                return (*en)->type();
            }
        }
        if (is_unsupported_builtin_type_name(name)) {
            report(Diagnostic::error(Code::UnsupportedFeature,
                                     i18n::format("型 `{}` にはまだ対応していない", name))
                       .primary(named->span())
                       .note(i18n::tr(
                           "今使えるのは数値型・`bool`・`char`・`string`・`void` と struct")));
            return TypeKind::Error;
        }
        if (name == "List" || name == "Map" || name == "Set" || name == "Slice" || name == "Span") {
            report(Diagnostic::error(Code::UnknownType, i18n::format("`{}` には型引数を書く", name))
                       .primary(named->span())
                       .help(name == "Map" ? i18n::tr("`Map<string, int>` のように書く")
                                           : i18n::format("`{}<int>` のように書く", name)));
            return TypeKind::Error;
        }
        report(Diagnostic::error(Code::UnknownType, i18n::format("型 `{}` が見つからない", name))
                   .primary(named->span(), i18n::tr("この名前の型はない")));
        return TypeKind::Error;
    }

    // 関数型 `fn(int) -> bool`。
    Type resolve_function_type(const ast::FunctionTypeExpr& type) {
        std::vector<Type> params;
        bool ok = true;
        for (const ast::TypeExpr* param : type.params()) {
            const Type t = resolve_type(param);
            if (t.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("関数型の引数を `void` にできない"))
                           .primary(param->span())
                           .help(i18n::tr("引数のない関数型は `fn()` と書く")));
                ok = false;
            }
            ok = ok && !t.is_error();
            params.push_back(t);
        }
        const Type ret =
            type.return_type() != nullptr ? resolve_type(type.return_type()) : TypeKind::Void;
        if (!ok || ret.is_error()) {
            return TypeKind::Error;
        }
        if (type.is_extern()) {
            // C の関数ポインタの引数・戻り値は、C の型（数値・bool・生ポインタ・C の構造体）だけ
            const auto c_type = [](Type t) {
                return t.is_numeric() || t.is_bool() || t.is_pointer() || t.is_c_function() ||
                       (t.as_struct() != nullptr && t.as_struct()->is_extern());
            };
            std::size_t i = 0;
            for (const Type param : params) {
                if (!c_type(param)) {
                    report(Diagnostic::error(Code::InvalidExternCpp,
                                             i18n::format("C の関数ポインタの引数に {} は使えない",
                                                          quoted(param)))
                               .primary(type.params()[i]->span())
                               .note(i18n::tr(
                                   "使えるのは数値型・`bool`・生ポインタ・`extern cpp` の struct"
                                   "（文字列は `*const u8`）")));
                    ok = false;
                }
                ++i;
            }
            if (!ret.is_void() && !c_type(ret)) {
                report(Diagnostic::error(
                           Code::InvalidExternCpp,
                           i18n::format("C の関数ポインタの戻り値に {} は使えない", quoted(ret)))
                           .primary(type.return_type()->span()));
                ok = false;
            }
            return ok ? result_.function_type(params, ret, true) : Type{TypeKind::Error};
        }
        return result_.function_type(params, ret);
    }

    // 型引数・`T?` の T・タプルの要素など、ほかの型の一部にする型。コピーできない型は、
    // List の要素のほかは、まだほかの型の一部にできない。
    Type require_copyable_part(Type type, Span at) {
        if (!type.is_error() && !Analysis::is_copyable(type)) {
            report(Diagnostic::error(Code::NotCopyable,
                                     i18n::format("コピーできない型 {} は、型引数・`T?`・タプルの"
                                                  "要素にできない（今のところ。List の要素には"
                                                  "できる）",
                                                  quoted(type)))
                       .primary(at));
            return TypeKind::Error;
        }
        return type;
    }

    // タプル型 `(int, string)`。
    Type resolve_tuple_type(const ast::TupleTypeExpr& type) {
        std::vector<Type> elements;
        bool ok = true;
        for (const ast::TypeExpr* element : type.elements()) {
            const Type t = require_copyable_part(resolve_type(element), element->span());
            if (t.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("タプルの要素を `void` にできない"))
                           .primary(element->span()));
                ok = false;
            }
            ok = ok && !t.is_error();
            elements.push_back(t);
        }
        return ok ? result_.tuple_type(elements) : Type{TypeKind::Error};
    }

    // 辞書のキー・集合の要素にできる型（整数・char・bool・string）。
    static bool is_key_type(Type type) {
        return type.is_integer() || type.is_char() || type.is_bool() || type.is_string() ||
               is_simple_enum(type);
    }

    // 値を持たないケースだけの enum の型なら true（`==` で比べられ、辞書のキーにもできる）。
    static bool is_simple_enum(Type type) { return type.is_enum() && type.as_enum()->is_simple(); }

    // `Map<K, V>` / `Set<T>`。
    Type resolve_map_or_set(const ast::GenericTypeExpr& type, const std::vector<Type>& args) {
        const std::string_view name = type.name().name;
        const std::size_t count = name == "Map" ? 2 : 1;
        if (args.size() != count) {
            report(Diagnostic::error(Code::UnknownType,
                                     i18n::format("`{}` の型引数は {} つだが、{} 個ある", name,
                                                  count, args.size()))
                       .primary(type.span()));
            return TypeKind::Error;
        }
        if (std::ranges::any_of(args, [](Type t) { return t.is_error(); })) {
            return TypeKind::Error;
        }
        const Type key = args.front();
        if (!is_key_type(key)) {
            report(
                Diagnostic::error(
                    Code::InvalidKeyType,
                    i18n::format("{} は{}にできない", quoted(key),
                                 name == "Map" ? i18n::tr("辞書のキー") : i18n::tr("集合の要素")))
                    .primary(type.args().front()->span())
                    .note(i18n::tr("使えるのは整数・`char`・`bool`・`string` と、値を持たないケース"
                                   "だけの enum")));
            return TypeKind::Error;
        }
        if (name == "Set") {
            return result_.set_type(key);
        }
        const Type value = args.back();
        if (value.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType,
                                     i18n::tr("辞書の値の型に `void` は使えない"))
                       .primary(type.args().back()->span()));
            return TypeKind::Error;
        }
        return result_.map_type(key, value);
    }

    // `List<T>` / `Map<K, V>` / `Set<T>`。
    // `Result<T, E>`。T は void でもよい（成功したときに値がない）。
    Type resolve_result(const ast::GenericTypeExpr& type, const std::vector<Type>& args) {
        if (args.size() != 2) {
            report(Diagnostic::error(
                       Code::UnknownType,
                       i18n::format("`Result` の型引数は 2 つだが、{} 個ある", args.size()))
                       .primary(type.span())
                       .help(i18n::tr("`Result<成功の値の型, エラーの値の型>` と書く")));
            return TypeKind::Error;
        }
        const Type ok = args.front();
        const Type err = args.back();
        if (ok.is_error() || err.is_error()) {
            return TypeKind::Error;
        }
        if (err.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType,
                                     i18n::tr("`Result` のエラーの値の型に `void` は使えない"))
                       .primary(type.args().back()->span()));
            return TypeKind::Error;
        }
        return result_.result_type(ok, err);
    }

    // ジェネリックな struct / class に型引数を与えた型 `Stack<int>`。
    Type resolve_instance(const ast::GenericTypeExpr& type, const Struct& st,
                          const std::vector<Type>& args) {
        if (!st.is_generic()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`{}` は型引数を取らない", st.name()))
                       .primary(type.span())
                       .help(i18n::format("`{}` とだけ書く", st.name())));
            return TypeKind::Error;
        }
        return instance_of(st, args, type.span(), type.args());
    }

    // st に型引数 args を与えた型。数が合わない・制約を満たさないなら報告して TypeKind::Error。
    // arg_spans は型引数を書いた所（書いていなければ空で、at を指す）。
    Type instance_of(const Struct& st, std::span<const Type> args, Span at,
                     std::span<const ast::TypeExpr* const> arg_spans = {}) {
        if (args.size() != st.type_params().size()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`{}` の型引数は {} つだが、{} 個ある", st.name(),
                                                  st.type_params().size(), args.size()))
                       .primary(at)
                       .secondary(st.decl().name().span, i18n::tr("ここで宣言している")));
            return TypeKind::Error;
        }
        if (std::ranges::any_of(args, [](Type t) { return t.is_error(); })) {
            return TypeKind::Error;
        }
        bool ok = true;
        for (std::size_t i = 0; i < args.size(); ++i) {
            const Span arg_at = i < arg_spans.size() ? nth(arg_spans, i)->span() : at;
            ok = check_type_arg(nth(args, i), st.type_params().at(i), arg_at) && ok;
        }
        if (!ok) {
            return TypeKind::Error;
        }
        return result_.instance_type(st, args);
    }

    // 型引数 param に arg を与えてよいか（void でなく、制約を満たす）。だめなら報告して false。
    bool check_type_arg(Type arg, Type param, Span at) {
        if (arg.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType, i18n::tr("型引数に `void` は使えない"))
                       .primary(at));
            return false;
        }
        if (require_copyable_part(arg, at).is_error() && !arg.is_error()) {
            return false;
        }
        const TypeNode& node = *param.node();
        const auto unsatisfied = [&](std::string_view constraint, std::string_view why) {
            report(
                Diagnostic::error(Code::UnsatisfiedConstraint,
                                  i18n::format("{} は型引数 `{}` の制約 `{}` を満たさない",
                                               quoted(arg), param.name(), constraint))
                    .primary(at, i18n::format("型引数 `{}` の値は {}", param.name(), quoted(arg)))
                    .note(std::string{why}));
            return false;
        };
        if (node.comparable && !is_comparable(arg)) {
            return unsatisfied(
                "Comparable",
                i18n::tr("`Comparable` を満たすのは数値・`char`・`string` と、`operator<` と "
                         "`operator==` を定義した struct"));
        }
        if (node.equatable && !is_equatable(arg)) {
            return unsatisfied(
                "Equatable",
                i18n::tr("`Equatable` を満たすのは数値・`bool`・`char`・`string`、値を"
                         "持たないケースだけの enum と、`operator==` を定義した struct"));
        }
        for (const Struct* iface : node.constraints) {
            if (!satisfies_interface(arg, *iface)) {
                return unsatisfied(iface->name(),
                                   i18n::format("interface `{}` を実装した class / struct の型か、"
                                                "`{}` 自身の型でなければならない",
                                                iface->name(), iface->name()));
            }
        }
        return true;
    }

    // type が interface iface を実装しているか（iface 自身の型か、制約に iface を持つ型引数を
    // 含む）。
    static bool satisfies_interface(Type type, const Struct& iface) {
        if (type.is_param()) {
            return std::ranges::find(type.node()->constraints, &iface) !=
                   type.node()->constraints.end();
        }
        const Struct* st = type.as_struct();
        return st != nullptr && (st == &iface || st->implements(iface));
    }

    Type resolve_generic_type(const ast::GenericTypeExpr& type) {
        const std::string_view name = type.name().name;
        std::vector<Type> args;
        for (const ast::TypeExpr* arg : type.args()) {
            // List の要素はコピーできない値でもよい（ほかの型はまだ）
            const Type t = resolve_type(arg);
            args.push_back(name == "List" ? t : require_copyable_part(t, arg->span()));
        }
        if (name == "Map" || name == "Set") {
            return resolve_map_or_set(type, args);
        }
        if (name == "Result") {
            return resolve_result(type, args);
        }
        if (name == "Mutex" || name == "Atomic" || name == "Channel") {
            return resolve_sync(type,
                                name == "Mutex"    ? TypeKind::Mutex
                                : name == "Atomic" ? TypeKind::Atomic
                                                   : TypeKind::Channel,
                                args);
        }
        if (is_thread_name(name, "Handle")) {
            return resolve_sync(type, TypeKind::ThreadHandle, args);
        }
        if (const Entry* entry = name == "List" ? nullptr : lookup(type.name())) {
            if (const auto* const* st = std::get_if<const Struct*>(&entry->symbol)) {
                result_.type_symbols_.insert_or_assign(&type, Symbol{*st});
                return resolve_instance(type, **st, args);
            }
        }
        if (name != "List" && name != "Slice" && name != "Span") {
            if (is_unsupported_builtin_type_name(name)) {
                report(Diagnostic::error(Code::UnsupportedFeature,
                                         i18n::format("型 `{}` にはまだ対応していない", name))
                           .primary(type.span()));
            } else {
                report(Diagnostic::error(Code::UnknownType,
                                         i18n::format("型引数を取る型 `{}` はない", name))
                           .primary(type.name().span)
                           .note(i18n::tr(
                               "今使えるのは `List<T>`・`Map<K, V>`・`Set<T>`・`Result<T, E>` "
                               "だけ")));
            }
            return TypeKind::Error;
        }
        if (args.size() != 1) {
            report(Diagnostic::error(
                       Code::UnknownType,
                       i18n::format("`{}` の型引数は 1 つだが、{} 個ある", name, args.size()))
                       .primary(type.span()));
            return TypeKind::Error;
        }
        const Type element = args.front();
        if (element.is_error()) {
            return TypeKind::Error;
        }
        if (element.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType,
                                     i18n::format("`{}` の型引数に `void` は使えない", name))
                       .primary(type.args().front()->span()));
            return TypeKind::Error;
        }
        if (name == "Slice" || name == "Span") {
            return result_.view_type(element, name == "Span");
        }
        return result_.list_type(element);
    }

    bool is_native_name(std::string_view name, std::string_view module,
                        std::string_view member) const {
        const std::size_t dot = name.find('.');
        if (dot == std::string_view::npos || name.substr(dot + 1) != member) {
            return false;
        }
        const auto& natives = modules_.at(current_module_).native_aliases;
        const auto it = natives.find(name.substr(0, dot));
        return it != natives.end() && it->second == module;
    }

    bool is_thread_name(std::string_view name, std::string_view member) const {
        return is_native_name(name, "thread", member);
    }

    // `Mutex<T>` / `Atomic<T>` / `Channel<T>` / `thread.Handle<T>`（docs/spec.md §14）。
    Type resolve_sync(const ast::GenericTypeExpr& type, TypeKind kind,
                      const std::vector<Type>& args) {
        return make_sync_type(type.name().name, kind, args, type.span(),
                              type.args().empty() ? type.span() : type.args().front()->span());
    }

    // name（`Mutex` など）の型引数を args にした型。誤りは報告して TypeKind::Error。whole は型を
    // 書いた所、at は型引数を書いた所。
    Type make_sync_type(std::string_view name, TypeKind kind, const std::vector<Type>& args,
                        Span whole, Span at) {
        if (args.size() != 1) {
            report(Diagnostic::error(
                       Code::UnknownType,
                       i18n::format("`{}` の型引数は 1 つだが、{} 個ある", name, args.size()))
                       .primary(whole));
            return TypeKind::Error;
        }
        const Type element = args.front();
        if (element.is_error()) {
            return TypeKind::Error;
        }
        if (element.is_void() && kind != TypeKind::ThreadHandle) {
            report(Diagnostic::error(Code::InvalidVoidType,
                                     i18n::format("`{}` の型引数に `void` は使えない", name))
                       .primary(at));
            return TypeKind::Error;
        }
        if (kind == TypeKind::Atomic && !element.is_integer() && !element.is_bool()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`Atomic` の型引数は整数型か `bool` だが、{} "
                                                  "になっている",
                                                  quoted(element)))
                       .primary(at)
                       .help(i18n::tr("ほかの型の値は `Mutex<T>` に入れて共有する")));
            return TypeKind::Error;
        }
        if (kind == TypeKind::Mutex || kind == TypeKind::Channel) {
            std::string message =
                i18n::format("`{}` に入れる値は、別のスレッドに渡せる型でなければならない", name);
            if (!members_declared_) {
                // struct のフィールドがまだそろっていないので、後で調べる
                pending_sendable_.push_back(
                    {.type = element, .at = at, .message = std::move(message)});
            } else if (!is_sendable(element)) {
                report_not_sendable(element, at, std::move(message));
                return TypeKind::Error;
            }
        }
        return result_.sync_type(kind, element);
    }

    // 型 type の値を別のスレッドに渡せるなら true（docs/spec.md §14.1）。組み込みの値型・
    // string・コレクション（要素が渡せるなら）・struct / enum（中の値が渡せるなら）・
    // shared class・Mutex / Atomic / Channel は渡せる。普通の class・interface・関数型・
    // 型引数・生ポインタ・C++ の型・スレッドのスコープとハンドルは渡せない。
    bool is_sendable(Type type) const {
        std::vector<const TypeNode*> seen;
        return is_sendable(type, seen);
    }

    bool is_sendable(Type type, std::vector<const TypeNode*>& seen) const {
        switch (type.kind()) {
            case TypeKind::Error:
            case TypeKind::Void:
            case TypeKind::Bool:
            case TypeKind::I8:
            case TypeKind::I16:
            case TypeKind::I32:
            case TypeKind::I64:
            case TypeKind::ISize:
            case TypeKind::U8:
            case TypeKind::U16:
            case TypeKind::U32:
            case TypeKind::U64:
            case TypeKind::USize:
            case TypeKind::F32:
            case TypeKind::F64:
            case TypeKind::Char:
            case TypeKind::String:
            case TypeKind::Json:
            case TypeKind::Mutex:
            case TypeKind::Atomic:
            case TypeKind::Channel:
            case TypeKind::CFunction:
                return true;
            case TypeKind::List:
            case TypeKind::Set:
            case TypeKind::Optional:
            case TypeKind::Array:
                return is_sendable(type.element(), seen);
            case TypeKind::Map:
            case TypeKind::Result:
                return is_sendable(type.key(), seen) && is_sendable(type.element(), seen);
            case TypeKind::Tuple:
                return std::ranges::all_of(type.elements(),
                                           [&](Type t) { return is_sendable(t, seen); });
            case TypeKind::Class: {
                const Struct* st = type.as_struct();
                return st != nullptr && st->is_shared();
            }
            case TypeKind::Struct: {
                const Struct* st = type.as_struct();
                if (st == nullptr || st->is_extern()) {
                    return false;
                }
                if (std::ranges::find(seen, type.node()) != seen.end()) {
                    return true;
                }
                seen.push_back(type.node());
                return std::ranges::all_of(st->fields(), [&](const Field* f) {
                    return is_sendable(result_.member_type(f->type(), type), seen);
                });
            }
            case TypeKind::Enum: {
                const Enum* en = type.as_enum();
                if (en == nullptr || std::ranges::find(seen, type.node()) != seen.end()) {
                    return true;
                }
                seen.push_back(type.node());
                return std::ranges::all_of(en->cases(), [&](const auto& c) {
                    return std::ranges::all_of(c->fields(),
                                               [&](Type t) { return is_sendable(t, seen); });
                });
            }
            case TypeKind::Param:
            case TypeKind::Function:
            case TypeKind::Pointer:
            case TypeKind::Slice:
            case TypeKind::SpanView:
            case TypeKind::ThreadScope:
            case TypeKind::ThreadHandle:
                return false;
        }
        return false;
    }

    // type の値を別のスレッドに渡せないことを報告する（message は 1 行目）。
    void report_not_sendable(Type type, Span at, std::string message) {
        auto d = Diagnostic::error(Code::NotSendable, std::move(message))
                     .primary(at, i18n::format("{} の値は別のスレッドに渡せない", quoted(type)))
                     .note(i18n::tr("別のスレッドに渡せるのは、値型（中の値も渡せるもの）・string・"
                                    "コレクション・`shared class`・`Mutex<T>` / `Atomic<T>` / "
                                    "`Channel<T>`"));
        if (type.is_class() || type.is_struct()) {
            d.help(i18n::tr("スレッドの間で共有するオブジェクトは `shared class` にする"));
        }
        report(std::move(d));
    }

    // -----------------------------------------------------------------------
    // 型引数の置き換え
    // -----------------------------------------------------------------------

    // 型引数（TypeKind::Param）に割り当てた型。値のない型引数は、呼び出しの引数などから
    // 決める途中（unify() で決める）。
    struct Subst {
        std::vector<Type> params;
        std::vector<std::optional<Type>> values;

        [[nodiscard]] bool empty() const { return params.empty(); }

        void add(Type param, std::optional<Type> value) {
            params.push_back(param);
            values.push_back(value);
        }

        [[nodiscard]] std::optional<Type>* find(Type param) {
            const auto it = std::ranges::find(params, param);
            return it == params.end() ? nullptr
                                      : &values.at(static_cast<std::size_t>(it - params.begin()));
        }

        [[nodiscard]] const std::optional<Type>* find(Type param) const {
            const auto it = std::ranges::find(params, param);
            return it == params.end() ? nullptr
                                      : &values.at(static_cast<std::size_t>(it - params.begin()));
        }
    };

    // type の中の型引数を、s で値の決まったものに置き換える。
    Type substitute(Type type, const Subst& s) const {
        if (s.empty()) {
            return type;
        }
        std::vector<Type> values;
        values.reserve(s.params.size());
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            values.push_back(s.values.at(i).value_or(s.params.at(i)));
        }
        return result_.substitute(type, s.params, values);
    }

    // type が、s で値のまだ決まっていない型引数を含めば true。
    static bool has_unbound(Type type, const Subst& s) {
        switch (type.kind()) {
            case TypeKind::Param: {
                const std::optional<Type>* v = s.find(type);
                return v != nullptr && !*v;
            }
            case TypeKind::List:
            case TypeKind::Set:
            case TypeKind::Optional:
            case TypeKind::Pointer:
            case TypeKind::Mutex:
            case TypeKind::Atomic:
            case TypeKind::Channel:
            case TypeKind::ThreadHandle:
            case TypeKind::Slice:
            case TypeKind::SpanView:
            case TypeKind::Array:
                return has_unbound(type.element(), s);
            case TypeKind::Map:
            case TypeKind::Result:
                return has_unbound(type.key(), s) || has_unbound(type.element(), s);
            case TypeKind::Struct:
            case TypeKind::Class:
                return std::ranges::any_of(type.args(),
                                           [&](Type arg) { return has_unbound(arg, s); });
            case TypeKind::Function:
                return has_unbound(type.return_type(), s) ||
                       std::ranges::any_of(type.params(),
                                           [&](Type param) { return has_unbound(param, s); });
            case TypeKind::Tuple:
                return std::ranges::any_of(type.elements(),
                                           [&](Type element) { return has_unbound(element, s); });
            default:
                return false;
        }
    }

    // 型引数を含む型 pattern と、実際の値の型 actual を突き合わせて、s で値のまだ決まって
    // いない型引数の値を決める。形が合わないところは何もしない（後で型の検査が報告する）。
    static void unify(Type pattern, Type actual, Subst& s) {
        if (actual.is_error()) {
            return;
        }
        if (pattern.is_param()) {
            if (std::optional<Type>* v = s.find(pattern); v != nullptr && !*v) {
                *v = actual;
            }
            return;
        }
        if (pattern.is_optional() && !actual.is_optional()) {
            unify(pattern.element(), actual, s); // T の値を `T?` に渡す
            return;
        }
        if (pattern.kind() != actual.kind()) {
            return;
        }
        switch (pattern.kind()) {
            case TypeKind::List:
            case TypeKind::Set:
            case TypeKind::Optional:
            case TypeKind::Pointer:
            case TypeKind::Mutex:
            case TypeKind::Atomic:
            case TypeKind::Channel:
            case TypeKind::ThreadHandle:
            case TypeKind::Slice:
            case TypeKind::SpanView:
            case TypeKind::Array:
                unify(pattern.element(), actual.element(), s);
                return;
            case TypeKind::Map:
            case TypeKind::Result:
                unify(pattern.key(), actual.key(), s);
                unify(pattern.element(), actual.element(), s);
                return;
            case TypeKind::Struct:
            case TypeKind::Class:
                if (pattern.as_struct() == actual.as_struct() &&
                    pattern.args().size() == actual.args().size()) {
                    for (std::size_t i = 0; i < pattern.args().size(); ++i) {
                        unify(nth(pattern.args(), i), nth(actual.args(), i), s);
                    }
                }
                return;
            case TypeKind::Function:
                if (pattern.params().size() == actual.params().size()) {
                    for (std::size_t i = 0; i < pattern.params().size(); ++i) {
                        unify(nth(pattern.params(), i), nth(actual.params(), i), s);
                    }
                    unify(pattern.return_type(), actual.return_type(), s);
                }
                return;
            case TypeKind::Tuple:
                if (pattern.elements().size() == actual.elements().size()) {
                    for (std::size_t i = 0; i < pattern.elements().size(); ++i) {
                        unify(nth(pattern.elements(), i), nth(actual.elements(), i), s);
                    }
                }
                return;
            default:
                return;
        }
    }

    // タプルの要素の名前（`t.0` の "0"）なら true。
    static bool is_tuple_member_name(std::string_view name) {
        return !name.empty() && name.front() >= '0' && name.front() <= '9';
    }

    // タプルの要素 `t.0`。
    Type check_tuple_field(const ast::MemberExpr& expr) {
        const Type object = check_expr(expr.object(), std::nullopt);
        if (object.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        if (!object.is_tuple()) {
            report(
                Diagnostic::error(Code::NoSuchMember,
                                  i18n::format("{} の値には番号で読む要素がない", quoted(object)))
                    .primary(expr.member().span)
                    .note(i18n::tr("`.0` `.1` のように番号で読めるのはタプルの要素だけ")));
            return record(&expr, TypeKind::Error);
        }
        std::uint32_t index = 0;
        const std::string_view name = expr.member().name;
        const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), index);
        if (ec != std::errc{} || end != name.data() + name.size() ||
            index >= object.elements().size()) {
            report(Diagnostic::error(Code::NoSuchMember,
                                     i18n::format("{} には要素 `.{}` がない", quoted(object), name))
                       .primary(expr.member().span)
                       .note(i18n::format("要素は `.0` から `.{}` まで",
                                          object.elements().size() - 1)));
            return record(&expr, TypeKind::Error);
        }
        result_.tuple_fields_.insert_or_assign(&expr, index);
        return record(&expr, nth(object.elements(), index));
    }

    // ジェネリックな struct / class の値 object のメンバの型を求めるための置き換え
    // （`Stack<int>` なら T → int）。ジェネリックでなければ空。
    static Subst receiver_subst(Type object) {
        Subst s;
        const Struct* st = object.as_struct();
        if (st == nullptr || !st->is_generic() ||
            object.args().size() != st->type_params().size()) {
            return s;
        }
        for (std::size_t i = 0; i < object.args().size(); ++i) {
            s.add(st->type_params().at(i), nth(object.args(), i));
        }
        return s;
    }

    // 関数 fn 自身の型引数を、値の決まっていない型引数として s に加える。explicit_args
    // （`max<int>(...)` の型引数）があればその値にする。数が合わなければ報告して false。
    bool add_fn_type_params(Subst& s, const Function& fn,
                            std::span<const ast::TypeExpr* const> explicit_args, Span at) {
        if (!explicit_args.empty() && explicit_args.size() != fn.type_params().size()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`{}` の型引数は {} つだが、{} 個ある", fn.name(),
                                                  fn.type_params().size(), explicit_args.size()))
                       .primary(at)
                       .secondary(fn.decl().name().span, i18n::tr("ここで宣言している")));
            return false;
        }
        bool ok = true;
        for (std::size_t i = 0; i < fn.type_params().size(); ++i) {
            std::optional<Type> value;
            if (!explicit_args.empty()) {
                value = resolve_type(nth(explicit_args, i));
                ok =
                    !value->is_error() &&
                    check_type_arg(*value, fn.type_params().at(i), nth(explicit_args, i)->span()) &&
                    ok;
            }
            s.add(fn.type_params().at(i), value);
        }
        return ok;
    }

    // ジェネリックな関数の呼び出しで、関数自身の型引数の値がすべて決まったか確かめて記録する。
    // 決まらなければ報告して false。
    bool finish_type_args(const ast::CallExpr& expr, const Function& fn, const Subst& s) {
        if (!result_.call_args_.contains(&expr)) {
            return false; // 引数を割り当てられなかった（報告済み）
        }
        std::vector<Type> values;
        for (const Type param : fn.type_params()) {
            const std::optional<Type>* v = s.find(param);
            if (v == nullptr || !*v) {
                report(Diagnostic::error(Code::CannotInferType,
                                         i18n::format("`{}` の型引数 `{}` を決められない",
                                                      fn.name(), param.name()))
                           .primary(expr.span())
                           .help(i18n::format("`{}<型>(...)` のように型引数を書く", fn.name())));
                return false;
            }
            if (!check_type_arg(**v, param, expr.span())) {
                return false;
            }
            values.push_back(**v);
        }
        if (!values.empty()) {
            result_.call_type_args_.insert_or_assign(&expr, std::move(values));
        }
        return true;
    }

    Variable& new_variable(Variable::Kind kind, const ast::Identifier& name, Type type) {
        const auto index = static_cast<std::uint32_t>(function_->variables_.size());
        auto& var = *result_.variables_.emplace_back(
            std::make_unique<Variable>(kind, name, type, *function_, index));
        function_->variables_.push_back(&var);
        return var;
    }

    // 戻り値と引数の型を決めて、トップレベルのスコープに登録する。
    void declare_function(const ast::FunctionDecl& decl) {
        auto& fn = *result_.functions_.emplace_back(std::make_unique<Function>(decl));
        fn.module_ = current_module_;
        result_.function_decls_.emplace(&decl, &fn);
        if (decl.is_const() || decl.is_static()) {
            report(Diagnostic::error(Code::InvalidModifier,
                                     i18n::format("`{}` は struct のメソッドにだけ付けられる",
                                                  decl.is_const() ? "const" : "static"))
                       .primary(decl.name().span, i18n::tr("トップレベルの関数に付けている")));
        }
        resolve_signature(fn);

        if (decl.name().name.empty()) {
            return;
        }
        if (const auto found = scopes_.back().find(decl.name().name);
            found != scopes_.back().end()) {
            if (const auto* const* primary = std::get_if<const Function*>(&found->second.symbol)) {
                if (decl.name().name == "main") {
                    report(
                        Diagnostic::error(Code::DuplicateDefinition,
                                          i18n::tr("`main` はオーバーロードできない"))
                            .primary(decl.name().span, i18n::tr("同じ名前をもう一度宣言している"))
                            .secondary((*primary)->decl().name().span,
                                       i18n::tr("最初の宣言はここ")));
                    fn.is_duplicate_ = true;
                    return;
                }
                if (!add_overload(**primary, fn, i18n::tr("関数"))) {
                    fn.is_duplicate_ = true;
                }
                return;
            }
        }
        if (declare(decl.name(), &fn, i18n::tr("関数"))) {
            if (current_module_ == 0) {
                result_.functions_by_name_.emplace(decl.name().name, &fn);
            }
        } else {
            fn.is_duplicate_ = true;
        }
    }

    // primary（最初に宣言した関数）と同じ名前の fn をオーバーロードとして加える。
    // 引数の型がすべて同じ関数がすでにあれば報告して false。
    bool add_overload(const Function& primary, Function& fn, std::string_view what) {
        if (primary.is_generic() || fn.is_generic()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("ジェネリックな{}はオーバーロードできない", what))
                       .primary(fn.decl().name().span, i18n::tr("同じ名前をもう一度宣言している"))
                       .secondary(primary.decl().name().span, i18n::tr("最初の宣言はここ")));
            return false;
        }
        auto& set = overloads_[&primary];
        if (set.empty()) {
            set.push_back(&primary);
        }
        for (const Function* other : set) {
            if (std::ranges::equal(
                    other->params(), fn.params(),
                    [](const Variable* a, const Variable* b) { return a->type() == b->type(); })) {
                report(Diagnostic::error(
                           Code::DuplicateDefinition,
                           i18n::format("引数の型が同じ{} `{}` がすでにある", what, fn.name()))
                           .primary(fn.decl().name().span,
                                    i18n::tr("同じ引数の型でもう一度宣言している"))
                           .secondary(other->decl().name().span, i18n::tr("最初の宣言はここ"))
                           .note(i18n::tr("オーバーロードするには、引数の数か型を変える")));
                return false;
            }
        }
        fn.overload_index_ = static_cast<std::uint32_t>(set.size());
        set.push_back(&fn);
        return true;
    }

    // 同じ名前でオーバーロードした関数のすべて（オーバーロードしていなければ fn だけ）。
    std::vector<const Function*> overloads_of(const Function& fn) const {
        if (const auto it = overloads_.find(&fn); it != overloads_.end()) {
            return it->second;
        }
        return {&fn};
    }

    // デフォルト引数の値を検査する。デフォルト引数のある引数より後ろの引数には、すべて
    // デフォルト引数が必要。値はトップレベルのスコープで調べる（ほかの引数は使えない）。
    void check_param_defaults(const Function& fn) {
        const std::size_t saved = push_type_params(fn.owner(), &fn);
        check_param_defaults_in_scope(fn);
        pop_type_params(saved);
    }

    void check_param_defaults_in_scope(const Function& fn) {
        const std::span<const ast::Param> params = fn.decl().params();
        const ast::Param* first_default = nullptr;
        std::size_t i = 0;
        for (const ast::Param& param : params) {
            const Type type = fn.params().at(i)->type();
            ++i;
            if (param.default_value == nullptr) {
                if (first_default != nullptr && !param.name.name.empty()) {
                    report(Diagnostic::error(
                               Code::InvalidDefaultParam,
                               i18n::format("デフォルト引数のある引数より後ろの引数 `{}` "
                                            "にデフォルト引数がない",
                                            param.name.name))
                               .primary(param.span, i18n::tr("デフォルト引数が必要"))
                               .secondary(first_default->span,
                                          i18n::tr("ここからデフォルト引数がある")));
                }
                continue;
            }
            if (first_default == nullptr) {
                first_default = &param;
            }
            if (fn.op()) {
                report(Diagnostic::error(
                           Code::InvalidDefaultParam,
                           i18n::tr("演算子オーバーロードの引数にデフォルト引数は付けられない"))
                           .primary(param.default_value->span()));
            } else if (param.is_ref) {
                report(Diagnostic::error(Code::InvalidDefaultParam,
                                         i18n::tr("ref 引数にデフォルト引数は付けられない"))
                           .primary(param.default_value->span()));
            }
            flow_ = FlowState{};
            no_match_context_ = i18n::tr("デフォルト引数");
            const Type value = check_expr(param.default_value, type);
            no_match_context_ = {};
            require_type(param.default_value, value, type, param.type->span());
        }
    }

    // 戻り値と引数の型を決める。
    void resolve_signature(Function& fn) {
        const ast::FunctionDecl& decl = fn.decl();
        function_ = &fn;
        fn.type_params_ = make_type_params(decl.type_params());
        resolve_constraints(decl.type_params(), fn.type_params_);
        const std::size_t saved = push_type_params(fn.owner(), &fn);
        fn.return_type_ = resolve_type(decl.return_type());
        for (const ast::Param& param : decl.params()) {
            Type type = resolve_type(param.type);
            if (type.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("引数の型に `void` は使えない"))
                           .primary(param.type->span()));
                type = TypeKind::Error;
            }
            if (param.is_escaping && !type.is_function() && !type.is_error()) {
                report(Diagnostic::error(Code::EscapingValue,
                                         i18n::tr("`escaping` は関数型の引数にだけ付けられる"))
                           .primary(param.span));
            }
            Variable& var = new_variable(Variable::Kind::Param, param.name, type);
            var.is_ref_ = param.is_ref;
            var.is_const_ref_ = param.is_const_ref;
            var.non_escaping_ = type.is_function() && !param.is_escaping;
            fn.params_.push_back(&var);
        }
        pop_type_params(saved);
        function_ = nullptr;
    }

    // -----------------------------------------------------------------------
    // struct
    // -----------------------------------------------------------------------

    void declare_struct(const ast::StructDecl& decl) {
        auto& st = *result_.structs_.emplace_back(std::make_unique<Struct>(decl));
        st.module_ = current_module_;
        st.node_.cpp_prefix = Analysis::module_prefix(result_.module_paths_.at(current_module_));
        if (!decl.name().name.empty()) {
            declare(decl.name(), &st, "struct");
        }
        if (decl.type_params().empty()) {
            return;
        }
        st.node_.args = make_type_params(decl.type_params());
        st.node_.name = std::format("{}<", decl.name().name);
        bool first = true;
        for (const Type param : st.node_.args) {
            st.node_.name += first ? "" : ", ";
            st.node_.name += param.name();
            first = false;
        }
        st.node_.name += '>';
        if (decl.is_interface()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::tr("interface はジェネリックにできない"))
                       .primary(decl.type_params().front().name.span)
                       .note(i18n::tr(
                           "今のところ、ジェネリックにできるのは関数・struct・class だけ")));
        }
    }

    // 型引数の宣言 `<T, U>` から型引数の型（TypeKind::Param）を作る。制約は後で決める
    // （resolve_constraints）。
    std::vector<Type> make_type_params(std::span<const ast::TypeParam> decls) {
        std::vector<Type> params;
        for (const ast::TypeParam& decl : decls) {
            for (std::size_t i = 0; i < params.size(); ++i) {
                if (params.at(i).name() == decl.name.name) {
                    report(Diagnostic::error(
                               Code::DuplicateDefinition,
                               i18n::format("型引数 `{}` はすでに宣言されている", decl.name.name))
                               .primary(decl.name.span, i18n::tr("同じ名前をもう一度宣言している"))
                               .secondary(nth(decls, i).name.span, i18n::tr("最初の宣言はここ")));
                }
            }
            auto node = std::make_unique<TypeNode>();
            node->name = std::string{decl.name.name};
            node->param_index = static_cast<std::uint32_t>(params.size());
            TypeNode* p = result_.list_nodes_.emplace_back(std::move(node)).get();
            param_nodes_.emplace(p, p);
            params.emplace_back(TypeKind::Param, p);
        }
        return params;
    }

    // 型引数の制約（`T: Comparable`）を決める。組み込みの制約 `Equatable` / `Comparable` か、
    // interface を書ける。
    void resolve_constraints(std::span<const ast::TypeParam> decls, std::span<const Type> params) {
        for (std::size_t i = 0; i < decls.size() && i < params.size(); ++i) {
            TypeNode& node = *param_nodes_.at(nth(params, i).node());
            for (const ast::Identifier& name : nth(decls, i).constraints) {
                const Entry* entry = lookup(name);
                const auto* const* st =
                    entry != nullptr ? std::get_if<const Struct*>(&entry->symbol) : nullptr;
                if (st != nullptr && (*st)->is_interface()) {
                    if (std::ranges::find(node.constraints, *st) != node.constraints.end()) {
                        report(Diagnostic::error(
                                   Code::InvalidGeneric,
                                   i18n::format("制約 `{}` を 2 回書いている", name.name))
                                   .primary(name.span));
                        continue;
                    }
                    node.constraints.push_back(*st);
                } else if (st == nullptr && name.name == "Equatable") {
                    node.equatable = true;
                } else if (st == nullptr && name.name == "Comparable") {
                    node.equatable = true;
                    node.comparable = true;
                } else {
                    report(
                        Diagnostic::error(
                            Code::InvalidGeneric,
                            st != nullptr
                                ? i18n::format("`{}` は interface ではないので制約にできない",
                                               name.name)
                                : i18n::format("制約 `{}` が見つからない", name.name))
                            .primary(name.span)
                            .note(i18n::tr("制約にできるのは interface と、組み込みの `Equatable`"
                                           "（`==` で比べられる）・`Comparable`（`<` などでも比べ"
                                           "られる）")));
                }
            }
        }
    }

    // 宣言の中で使える型引数に、owner（struct）と fn の型引数を加える。戻す位置を返す
    // （pop_type_params に渡す）。
    std::size_t push_type_params(const Struct* owner, const Function* fn) {
        const std::size_t saved = type_params_in_scope_.size();
        if (owner != nullptr) {
            type_params_in_scope_.insert(type_params_in_scope_.end(), owner->type_params().begin(),
                                         owner->type_params().end());
        }
        if (fn != nullptr) {
            type_params_in_scope_.insert(type_params_in_scope_.end(), fn->type_params_.begin(),
                                         fn->type_params_.end());
        }
        return saved;
    }

    void pop_type_params(std::size_t saved) {
        type_params_in_scope_.erase(type_params_in_scope_.begin() +
                                        static_cast<std::ptrdiff_t>(saved),
                                    type_params_in_scope_.end());
    }

    // -----------------------------------------------------------------------
    // enum
    // -----------------------------------------------------------------------

    void declare_enum(const ast::EnumDecl& decl) {
        auto& en = *result_.enums_.emplace_back(std::make_unique<Enum>(decl));
        en.module_ = current_module_;
        en.node_.cpp_prefix = Analysis::module_prefix(result_.module_paths_.at(current_module_));
        if (!decl.name().name.empty()) {
            declare(decl.name(), &en, "enum");
        }
        if (decl.cases().empty()) {
            report(Diagnostic::error(Code::InvalidEnum,
                                     i18n::format("enum `{}` にケースがない", decl.name().name))
                       .primary(decl.name().span)
                       .help(i18n::tr(
                           "`enum Color { Red, Green, Blue }` のようにケースを 1 つ以上書く")));
        }
        for (const ast::EnumCaseDecl& c : decl.cases()) {
            if (const EnumCase* first = en.find_case(c.name.name)) {
                report(Diagnostic::error(Code::DuplicateDefinition,
                                         i18n::format("`{}` にケース `{}` はすでにある",
                                                      decl.name().name, c.name.name))
                           .primary(c.name.span, i18n::tr("同じ名前のケースをもう一度宣言している"))
                           .secondary(first->decl().name.span, i18n::tr("最初の宣言はここ")));
                continue;
            }
            const auto index = static_cast<std::uint32_t>(en.cases_.size());
            en.cases_.push_back(std::make_unique<EnumCase>(c, en, index));
        }
    }

    // ケースが持つ値の型を決める。
    void declare_enum_cases(Enum& en) {
        for (const auto& c : en.cases_) {
            for (const ast::EnumFieldDecl& field : c->decl().fields) {
                Type type = resolve_type(field.type);
                if (type.is_void()) {
                    report(Diagnostic::error(Code::InvalidVoidType,
                                             i18n::tr("ケースが持つ値の型に `void` は使えない"))
                               .primary(field.type->span()));
                    type = TypeKind::Error;
                }
                if (!type.is_error() && !Analysis::is_copyable(type)) {
                    report(
                        Diagnostic::error(Code::NotCopyable,
                                          i18n::format("コピーできない型 {} の値は、enum のケース"
                                                       "に持たせられない（今のところ）",
                                                       quoted(type)))
                            .primary(field.type->span()));
                    type = TypeKind::Error;
                }
                c->fields_.push_back(type);
            }
            c->boxed_.assign(c->fields_.size(), false);
        }
    }

    // 値として持つ（ヒープを通さずに含む）struct / enum の型。`T?` の T も値として持つ。
    static void value_parts(Type type, std::vector<Type>& out) {
        switch (type.kind()) {
            case TypeKind::Struct:
                out.push_back(type);
                // `Pair<Vec2, int>` は、値として持つ型引数の値（Vec2）も値として含む
                if (const Struct* st = type.as_struct(); st != nullptr && st->is_generic()) {
                    const std::span<const Type> args = type.args();
                    for (std::size_t i = 0; i < args.size() && i < st->value_params().size(); ++i) {
                        if (st->value_params().at(i) && nth(args, i) != st->type_params().at(i)) {
                            value_parts(nth(args, i), out);
                        }
                    }
                }
                return;
            case TypeKind::Enum:
                out.push_back(type);
                return;
            case TypeKind::Optional:
            case TypeKind::Array:
                value_parts(type.element(), out);
                return;
            case TypeKind::Result:
                value_parts(type.element(), out);
                value_parts(type.key(), out);
                return;
            case TypeKind::Tuple:
                for (const Type element : type.elements()) {
                    value_parts(element, out);
                }
                return;
            default:
                return;
        }
    }

    // from の値が、値として（間接的にでも）target を含むなら true。
    static bool contains_value(Type from, const Enum& target) {
        std::vector<Type> stack;
        value_parts(from, stack);
        std::vector<const TypeNode*> seen;
        while (!stack.empty()) {
            const Type t = stack.back();
            stack.pop_back();
            if (std::ranges::find(seen, t.node()) != seen.end()) {
                continue;
            }
            seen.push_back(t.node());
            if (const Enum* en = t.as_enum()) {
                if (en == &target) {
                    return true;
                }
                for (const auto& c : en->cases()) {
                    for (const Type field : c->fields()) {
                        value_parts(field, stack);
                    }
                }
            } else if (const Struct* st = t.as_struct()) {
                for (const Field* field : st->fields()) {
                    value_parts(field->type(), stack);
                }
            }
        }
        return false;
    }

    // ケースが持つ値のうち、自分の enum を値として含むものは箱に入れて持つ（そうしないと
    // 大きさが決まらない）。
    void decide_enum_boxes() {
        for (const auto& en : result_.enums_) {
            for (const auto& c : en->cases_) {
                for (std::size_t i = 0; i < c->fields_.size(); ++i) {
                    c->boxed_.at(i) = contains_value(c->fields_.at(i), *en);
                }
            }
        }
    }

    // ジェネリックな struct / class の型引数のうち、値をフィールドに値として持つものを決める
    // （Struct::value_params()）。ほかのジェネリックな struct を通して持つこともあるので、
    // 変わらなくなるまで繰り返す。
    void decide_value_params() {
        for (const auto& st : result_.structs_) {
            st->value_params_.assign(st->type_params().size(), false);
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& st : result_.structs_) {
                if (!st->is_generic()) {
                    continue;
                }
                std::vector<Type> parts;
                for (const Field* field : st->fields_) {
                    param_value_parts(field->type(), parts);
                }
                for (const Type part : parts) {
                    const auto& params = st->type_params();
                    const auto it = std::ranges::find(params, part);
                    if (it == params.end()) {
                        continue;
                    }
                    const auto index = static_cast<std::size_t>(it - params.begin());
                    if (!st->value_params_.at(index)) {
                        st->value_params_.at(index) = true;
                        changed = true;
                    }
                }
            }
        }
    }

    // value_parts() と同じだが、値として持つ型引数（TypeKind::Param）を集める。
    static void param_value_parts(Type type, std::vector<Type>& out) {
        switch (type.kind()) {
            case TypeKind::Param:
                out.push_back(type);
                return;
            case TypeKind::Struct:
                if (const Struct* st = type.as_struct(); st != nullptr && st->is_generic()) {
                    const std::span<const Type> args = type.args();
                    for (std::size_t i = 0; i < args.size() && i < st->value_params().size(); ++i) {
                        if (st->value_params().at(i)) {
                            param_value_parts(nth(args, i), out);
                        }
                    }
                }
                return;
            case TypeKind::Optional:
            case TypeKind::Array:
                param_value_parts(type.element(), out);
                return;
            case TypeKind::Result:
                param_value_parts(type.element(), out);
                param_value_parts(type.key(), out);
                return;
            default:
                return;
        }
    }

    // メンバの名前を struct に登録する。同じ名前のメンバが 2 つあればエラー。
    bool add_member(Struct& st, const ast::Identifier& name, Member member) {
        if (name.name.empty()) {
            return false;
        }
        const auto [it, inserted] = st.members_.emplace(name.name, member);
        if (!inserted) {
            const Span first = std::visit(
                [](const auto* m) -> Span {
                    using T = std::remove_cvref_t<decltype(*m)>;
                    if constexpr (std::is_same_v<T, Field>) {
                        return m->decl().name.span;
                    } else {
                        return m->decl().name().span;
                    }
                },
                it->second);
            report(Diagnostic::error(
                       Code::DuplicateDefinition,
                       i18n::format("`{}` にメンバ `{}` はすでにある", st.name(), name.name))
                       .primary(name.span, i18n::tr("同じ名前のメンバをもう一度宣言している"))
                       .secondary(first, i18n::tr("最初の宣言はここ")));
        }
        return inserted;
    }

    // フィールドの型とメソッドの型を決めて、struct に登録する。
    void declare_members(Struct& st) {
        const std::size_t saved = push_type_params(&st, nullptr);
        for (const ast::FieldDecl& decl : st.decl().fields()) {
            Type type = resolve_type(decl.type);
            if (type.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("フィールドの型に `void` は使えない"))
                           .primary(decl.type->span()));
                type = TypeKind::Error;
            }
            if (!type.is_error() && !Analysis::is_copyable(type) && !st.is_class() &&
                !st.is_unique()) {
                // コピーできる struct がコピーできない値を持つと、struct のコピーで値が増える
                report(
                    Diagnostic::error(
                        Code::NotCopyable,
                        i18n::format("コピーできない型 {} のフィールドを持つ struct は、"
                                     "`unique struct` と宣言する",
                                     quoted(type)))
                        .primary(decl.type->span())
                        .secondary(st.decl().name().span, i18n::tr("ここを `unique struct` にする"))
                        .note(i18n::tr(
                            "class には、コピーできない値のフィールドをそのまま持たせられる")));
            }
            auto& list = decl.is_static ? st.static_fields_ : st.fields_;
            auto& field = *st.field_storage_.emplace_back(
                std::make_unique<Field>(decl, type, st, static_cast<std::uint32_t>(list.size())));
            field.access_ = decl.access == ast::Access::Default ? st.default_access() : decl.access;
            if (decl.is_weak && type.is_optional() && type.element().as_struct() != nullptr &&
                type.element().as_struct()->is_shared()) {
                report(Diagnostic::error(Code::InvalidWeak,
                                         i18n::tr("`shared class` は `weak` で指せない"))
                           .primary(decl.type->span())
                           .note(i18n::tr(
                               "スレッドの間で共有するオブジェクトの弱い参照には、まだ対応して"
                               "いない")));
            }
            if (decl.is_weak && !type.is_error() &&
                !(type.is_optional() && type.element().is_class())) {
                report(
                    Diagnostic::error(Code::InvalidWeak,
                                      i18n::format("`weak` を付けられるのは参照型の `T?` だけだが、"
                                                   "型が {} になっている",
                                                   quoted(type)))
                        .primary(decl.type->span())
                        .note(i18n::tr("weak の参照は、対象が壊れると null になるので必ず `T?`"))
                        .help(type.is_class() ? i18n::format("`weak {}?` と書く", type.name())
                                              : std::string{i18n::tr("weak を外す")}));
            }
            list.push_back(&field);
            add_member(st, decl.name, &field);
            if (decl.is_static && decl.default_value == nullptr && !st.is_extern()) {
                report(Diagnostic::error(
                           Code::MissingStaticInitializer,
                           i18n::format("static フィールド `{}` に初期値がない", decl.name.name))
                           .primary(decl.span, i18n::tr("初期値が必要"))
                           .help(i18n::format("`static {} {} = ...;` のように初期値を書く",
                                              type.name(), decl.name.name)));
            }
        }
        for (const ast::FunctionDecl* decl : st.decl().methods()) {
            auto& method = *st.methods_.emplace_back(std::make_unique<Function>(*decl, &st));
            result_.function_decls_.emplace(decl, &method);
            method.access_ =
                decl->access() == ast::Access::Default ? st.default_access() : decl->access();
            resolve_signature(method);
            check_generic_method(st, method);
            if (method.kind() != ast::FunctionKind::Normal) {
                declare_special_member(st, method);
                continue;
            }
            if (const auto op = method.op()) {
                check_operator_decl(method, *op);
                continue;
            }
            if (const auto found = st.members_.find(decl->name().name);
                found != st.members_.end()) {
                if (const auto* const* primary = std::get_if<const Function*>(&found->second)) {
                    if (!add_overload(**primary, method, i18n::tr("メソッド"))) {
                        method.is_duplicate_ = true;
                    }
                    continue;
                }
            }
            add_member(st, decl->name(), &method);
        }
        pop_type_params(saved);
    }

    // ジェネリックな型のメソッドと、型引数を持つメソッドに書けないものを報告する。
    void check_generic_method(const Struct& st, const Function& method) {
        if (st.is_generic() && method.op()) {
            report(Diagnostic::error(
                       Code::UnsupportedFeature,
                       i18n::tr("ジェネリックな型にはまだ演算子オーバーロードを書けない"))
                       .primary(method.decl().name().span));
        }
        if (st.is_generic() && method.is_static() && !method.op()) {
            report(Diagnostic::error(Code::UnsupportedFeature,
                                     i18n::tr("ジェネリックな型にはまだ static メソッドを書けない"))
                       .primary(method.decl().name().span));
        }
        if (!method.is_generic()) {
            return;
        }
        std::string_view what;
        if (method.kind() != ast::FunctionKind::Normal) {
            what = method.is_constructor() ? i18n::tr("コンストラクタ") : i18n::tr("デストラクタ");
        } else if (method.op()) {
            what = i18n::tr("演算子オーバーロード");
        } else if (method.is_virtual()) {
            what = i18n::tr("virtual / override のメソッド");
        } else if (st.is_interface()) {
            what = i18n::tr("interface のメソッド");
        }
        if (!what.empty()) {
            report(
                Diagnostic::error(Code::InvalidGeneric, i18n::format("{}は型引数を持てない", what))
                    .primary(method.decl().type_params().front().name.span));
        }
    }

    // `class D : B` の B を解決する。
    void resolve_bases(Struct& st) {
        for (const ast::Identifier& name : st.decl().bases()) {
            const Entry* entry = lookup(name);
            const auto* const* found =
                entry != nullptr ? std::get_if<const Struct*>(&entry->symbol) : nullptr;
            if (found == nullptr) {
                report(Diagnostic::error(Code::UnknownType,
                                         i18n::format("型 `{}` が見つからない", name.name))
                           .primary(name.span, i18n::tr("この名前の型はない")));
                continue;
            }
            const Struct& base = **found;
            // 基底型の構文は名前だけなので、型引数を持つ基底型は指定できない。
            if (base.is_generic()) {
                report(Diagnostic::error(
                           Code::InvalidGeneric,
                           i18n::format("ジェネリックな型 `{}` は基底型にできない", name.name))
                           .primary(name.span));
                continue;
            }
            if (base.is_interface() && !st.is_interface()) {
                if (std::ranges::find(st.interfaces_, &base) != st.interfaces_.end()) {
                    report(Diagnostic::error(
                               Code::InvalidInheritance,
                               i18n::format("interface `{}` を 2 回書いている", base.name()))
                               .primary(name.span));
                    continue;
                }
                st.interfaces_.push_back(&base);
                continue;
            }
            if (st.is_interface()) {
                report(Diagnostic::error(Code::InvalidInterface,
                                         i18n::tr("interface はほかの型を継承できない"))
                           .primary(name.span));
                continue;
            }
            if (!st.is_class()) {
                report(Diagnostic::error(Code::InvalidInheritance,
                                         i18n::format("struct `{}` は継承できない", st.name()))
                           .primary(name.span)
                           .note(i18n::tr(
                               "struct は値型なので継承しない。継承できるのは class だけ")));
                continue;
            }
            if (!base.is_class()) {
                report(Diagnostic::error(Code::InvalidInheritance,
                                         i18n::format("struct `{}` は継承できない", base.name()))
                           .primary(name.span, i18n::tr("class が継承できるのは class だけ")));
                continue;
            }
            if (st.base_ != nullptr) {
                report(Diagnostic::error(Code::InvalidInheritance,
                                         i18n::tr("継承できる class は 1 つだけ"))
                           .primary(name.span, i18n::tr("2 つ目の基底 class"))
                           .note(i18n::tr("kirx の class は単一継承")));
                continue;
            }
            st.base_ = &base;
        }
    }

    // 継承が循環していれば報告して、循環を切る。
    void check_inheritance_cycles() {
        for (const auto& st : result_.structs_) {
            std::size_t steps = 0;
            for (const Struct* s = st->base_; s != nullptr; s = s->base_) {
                if (s == st.get() || ++steps > result_.structs_.size()) {
                    report(Diagnostic::error(
                               Code::InvalidInheritance,
                               i18n::format("class `{}` の継承が循環している", st->name()))
                               .primary(st->decl().name().span));
                    st->base_ = nullptr;
                    break;
                }
            }
        }
    }

    // 基底 class が先に来る順の struct / class。
    std::vector<Struct*> structs_by_depth() const {
        std::vector<std::pair<std::size_t, Struct*>> items;
        for (const auto& st : result_.structs_) {
            std::size_t depth = 0;
            for (const Struct* s = st->base_; s != nullptr; s = s->base_) {
                ++depth;
            }
            items.emplace_back(depth, st.get());
        }
        std::ranges::stable_sort(items, {}, [](const auto& item) { return item.first; });
        std::vector<Struct*> result;
        result.reserve(items.size());
        for (const auto& item : items) {
            result.push_back(item.second);
        }
        return result;
    }

    // 2 つのメソッドの引数の型（と ref かどうか）がすべて同じなら true。
    static bool same_params(const Function& a, const Function& b) {
        return std::ranges::equal(a.params(), b.params(), [](const Variable* x, const Variable* y) {
            return x->type() == y->type() && x->is_ref() == y->is_ref();
        });
    }

    // virtual / override と、基底 class のメンバと名前が重なっていないかを調べる。
    void check_inheritance(Struct& st) {
        if (st.is_interface()) {
            check_interface_decl(st);
            return;
        }
        check_interface_impls(st);
        for (const auto& method : st.methods_) {
            if (method->kind() != ast::FunctionKind::Normal || method->is_duplicate()) {
                continue;
            }
            const ast::FunctionDecl& decl = method->decl();
            if (method->is_virtual()) {
                const std::string_view kw = decl.is_override() ? "override" : "virtual";
                if (!st.is_class()) {
                    report(Diagnostic::error(
                               Code::InvalidModifier,
                               i18n::format("`{}` は class のメソッドにだけ付けられる", kw))
                               .primary(decl.name().span));
                    continue;
                }
                if (method->is_static() || method->op()) {
                    report(Diagnostic::error(Code::InvalidModifier,
                                             i18n::format("{}に `{}` は付けられない",
                                                          method->is_static()
                                                              ? i18n::tr("static メソッド")
                                                              : i18n::tr("演算子"),
                                                          kw))
                               .primary(decl.name().span));
                    continue;
                }
            }
            if (method->op()) {
                continue;
            }
            const std::optional<Member> inherited =
                st.base_ != nullptr ? st.base_->find_member(method->name()) : std::nullopt;
            const auto* const* base_fn =
                inherited ? std::get_if<const Function*>(&*inherited) : nullptr;
            if (inherited && base_fn == nullptr) {
                report_inherited_conflict(st, decl.name(), *inherited);
                continue;
            }
            if (!decl.is_override()) {
                if (base_fn != nullptr) {
                    auto d = Diagnostic::error(
                        Code::InvalidOverride,
                        i18n::format("基底 class `{}` にメソッド `{}` がある",
                                     (*base_fn)->owner()->name(), method->name()));
                    d.primary(decl.name().span)
                        .secondary((*base_fn)->decl().name().span,
                                   i18n::tr("基底 class のメソッドはここ"));
                    if ((*base_fn)->is_virtual()) {
                        d.help(i18n::tr("オーバーライドするなら `override` を付ける"));
                    } else {
                        d.note(i18n::tr(
                            "virtual でないメソッドはオーバーライドできない。別の名前にする"));
                    }
                    report(std::move(d));
                }
                continue;
            }
            if (base_fn == nullptr) {
                report(Diagnostic::error(Code::InvalidOverride,
                                         i18n::format("オーバーライドする `{}` が基底 class にない",
                                                      method->name()))
                           .primary(decl.name().span)
                           .help(i18n::tr("`override` を外す")));
                continue;
            }
            const Function* target = nullptr;
            for (const Function* candidate : overloads_of(**base_fn)) {
                if (same_params(*candidate, *method)) {
                    target = candidate;
                }
            }
            if (target == nullptr) {
                report(Diagnostic::error(
                           Code::InvalidOverride,
                           i18n::format("引数の型が同じ `{}` が基底 class にない", method->name()))
                           .primary(decl.name().span)
                           .secondary((*base_fn)->decl().name().span,
                                      i18n::tr("基底 class のメソッド")));
                continue;
            }
            const auto bad = [&](std::string message) {
                report(
                    Diagnostic::error(Code::InvalidOverride, std::move(message))
                        .primary(decl.name().span)
                        .secondary(target->decl().name().span, i18n::tr("基底 class のメソッド")));
            };
            if (!target->is_virtual()) {
                bad(i18n::format("基底 class の `{}` は virtual ではない", method->name()));
            } else if (target->return_type() != method->return_type() &&
                       !target->return_type().is_error() && !method->return_type().is_error()) {
                bad(i18n::format("戻り値の型が基底 class の `{}` と違う", method->name()));
            } else if (target->is_const() != method->is_const()) {
                bad(i18n::format("const かどうかが基底 class の `{}` と違う", method->name()));
            } else {
                method->overridden_ = target;
                // C++ の名前（オーバーロードの通し番号を含む）を基底 class のメソッドとそろえて、
                // C++ でも override になるようにする。派生 class の同じ名前のメソッドはどれも
                // override なので、番号は重ならない
                method->overload_index_ = target->overload_index_;
            }
        }
        if (st.base_ == nullptr) {
            return;
        }
        for (const Field* field : st.fields_) {
            if (const std::optional<Member> inherited = st.base_->find_member(field->name())) {
                report_inherited_conflict(st, field->decl().name, *inherited);
            }
        }
        for (const Field* field : st.static_fields_) {
            if (const std::optional<Member> inherited = st.base_->find_member(field->name())) {
                report_inherited_conflict(st, field->decl().name, *inherited);
            }
        }
        if (st.constructors_.empty() && !is_default_constructible(*st.base_)) {
            report(
                Diagnostic::error(Code::InvalidConstructor,
                                  i18n::format("`{}` にコンストラクタがない", st.name()))
                    .primary(st.decl().name().span)
                    .note(i18n::format("基底 class `{}` は引数なしでは作れない", st.base_->name()))
                    .help(i18n::tr(
                        "コンストラクタを書き、最初の文で `super(...);` と書いて基底 class "
                        "を初期化する")));
        }
    }

    // interface に書けるのは、本体のないメソッドの宣言だけ。
    void check_interface_decl(const Struct& st) {
        for (const Field* field : st.field_storage_ | std::views::transform([](const auto& f) {
                                      return static_cast<const Field*>(f.get());
                                  })) {
            report(Diagnostic::error(Code::InvalidInterface,
                                     i18n::tr("interface にはフィールドを書けない"))
                       .primary(field->decl().name.span)
                       .note(i18n::tr("interface に書けるのはメソッドの宣言だけ")));
        }
        for (const auto& method : st.methods_) {
            const ast::FunctionDecl& decl = method->decl();
            const auto bad = [&](std::string_view what) {
                report(Diagnostic::error(Code::InvalidInterface,
                                         i18n::format("interface には{}を書けない", what))
                           .primary(decl.name().span)
                           .note(i18n::tr(
                               "interface に書けるのは `void draw() const;` のようなメソッドの"
                               "宣言だけ")));
            };
            if (method->kind() != ast::FunctionKind::Normal) {
                bad(method->is_constructor() ? i18n::tr("コンストラクタ")
                                             : i18n::tr("デストラクタ"));
            } else if (method->is_static()) {
                bad(i18n::tr(" static メソッド"));
            } else if (method->op()) {
                bad(i18n::tr("演算子オーバーロード"));
            } else if (method->is_virtual()) {
                bad(i18n::tr(" virtual / override のメソッド"));
            } else if (decl.body() != nullptr) {
                bad(i18n::tr("メソッドの本体"));
            } else if (decl.access() != ast::Access::Default &&
                       decl.access() != ast::Access::Public) {
                bad(i18n::tr(" private / protected のメソッド"));
            }
        }
    }

    // st が、実装すると書いた interface のメソッドをすべて実装しているか。
    void check_interface_impls(const Struct& st) {
        for (const Struct* iface : st.interfaces_) {
            for (const auto& required : iface->methods_) {
                if (required->kind() != ast::FunctionKind::Normal || required->is_static()) {
                    continue;
                }
                const std::optional<Member> found = st.find_member(required->name());
                const auto* const* primary =
                    found ? std::get_if<const Function*>(&*found) : nullptr;
                const Function* impl = nullptr;
                if (primary != nullptr) {
                    for (const Function* candidate : overloads_of(**primary)) {
                        if (!candidate->is_static() && same_params(*candidate, *required) &&
                            candidate->return_type() == required->return_type() &&
                            candidate->is_const() == required->is_const()) {
                            impl = candidate;
                        }
                    }
                }
                if (impl == nullptr) {
                    report(
                        Diagnostic::error(
                            Code::MissingInterfaceMethod,
                            i18n::format("`{}` が interface `{}` のメソッド `{}` を実装していない",
                                         st.name(), iface->name(), signature(*required)))
                            .primary(st.decl().name().span)
                            .secondary(required->decl().name().span,
                                       i18n::tr("interface のメソッドはここ"))
                            .note(i18n::tr("引数の型・戻り値の型・const が同じメソッドが必要")));
                    continue;
                }
                if (impl->access() != ast::Access::Public) {
                    report(
                        Diagnostic::error(Code::MissingInterfaceMethod,
                                          i18n::format("interface `{}` のメソッド `{}` を実装する"
                                                       "メソッドは public でなければならない",
                                                       iface->name(), required->name()))
                            .primary(impl->decl().name().span)
                            .help(i18n::tr("`public` を付ける")));
                }
            }
        }
    }

    void report_inherited_conflict(const Struct& st, const ast::Identifier& name,
                                   const Member& inherited) {
        const Span first = std::visit(
            [](const auto* m) -> Span {
                using T = std::remove_cvref_t<decltype(*m)>;
                if constexpr (std::is_same_v<T, Field>) {
                    return m->decl().name.span;
                } else {
                    return m->decl().name().span;
                }
            },
            inherited);
        report(Diagnostic::error(Code::InvalidInheritance,
                                 i18n::format("基底 class `{}` に同じ名前のメンバ `{}` がある",
                                              st.base_->name(), name.name))
                   .primary(name.span)
                   .secondary(first, i18n::tr("基底 class のメンバはここ"))
                   .note(i18n::tr("フィールドは基底 class のものと同じ名前にできない")));
    }

    // コンストラクタ・デストラクタを class に登録する（名前では引けない）。unique struct は
    // デストラクタだけ持てる。
    void declare_special_member(Struct& st, Function& method) {
        const ast::FunctionDecl& decl = method.decl();
        const bool is_ctor = method.is_constructor();
        const std::string_view what =
            is_ctor ? i18n::tr("コンストラクタ") : i18n::tr("デストラクタ");
        if (st.is_interface()) {
            method.is_duplicate_ = true; // check_interface_decl で報告する
            return;
        }
        if (st.is_extern() && !is_ctor) {
            report(Diagnostic::error(Code::InvalidExternCpp,
                                     i18n::tr("C++ の型にはデストラクタを書かない"))
                       .primary(decl.name().span)
                       .note(i18n::tr("C++ の型のデストラクタは、C++ 側で定義したものが使われる")));
            method.is_duplicate_ = true;
            return;
        }
        if (!st.is_class() && !st.is_extern() && (is_ctor || !st.is_unique())) {
            auto d = Diagnostic::error(Code::InvalidConstructor,
                                       i18n::format("struct には{}を書けない", what));
            d.primary(decl.name().span);
            if (is_ctor) {
                d.help(i18n::format("struct の値は `{}{{...}}` で作る", st.name()));
            } else {
                d.note(i18n::tr(
                    "struct は値型なので、暗黙にコピーされる。デストラクタを持てるのは class "
                    "と unique struct だけ"));
                d.help(i18n::format("コピーできない値にするなら `unique struct {}` と宣言する",
                                    st.name()));
            }
            report(std::move(d));
            method.is_duplicate_ = true;
            return;
        }
        if (decl.is_const()) {
            report(Diagnostic::error(Code::InvalidModifier,
                                     i18n::format("{}に `const` は付けられない", what))
                       .primary(decl.name().span));
        }
        if (is_ctor) {
            if (st.constructors_.empty() ||
                add_overload(*st.constructors_.front(), method, i18n::tr("コンストラクタ"))) {
                st.constructors_.push_back(&method);
            } else {
                method.is_duplicate_ = true;
            }
            return;
        }
        if (!method.params().empty()) {
            report(Diagnostic::error(Code::InvalidConstructor,
                                     i18n::tr("デストラクタは引数を取れない"))
                       .primary(decl.name().span));
        }
        if (st.destructor_ != nullptr) {
            report(
                Diagnostic::error(Code::DuplicateDefinition,
                                  i18n::format("`{}` のデストラクタはすでにある", st.name()))
                    .primary(decl.name().span, i18n::tr("デストラクタをもう一度宣言している"))
                    .secondary(st.destructor_->decl().name().span, i18n::tr("最初の宣言はここ")));
            method.is_duplicate_ = true;
            return;
        }
        st.destructor_ = &method;
    }

    // 演算子オーバーロードの形を検査する。
    void check_operator_decl(const Function& method, ast::OverloadableOp op) {
        const ast::FunctionDecl& decl = method.decl();
        for (const ast::Param& param : decl.params()) {
            if (param.is_ref) {
                report(Diagnostic::error(Code::InvalidOperatorDecl,
                                         i18n::tr("演算子オーバーロードの引数は ref にできない"))
                           .primary(param.span));
            }
        }
        const std::size_t arity = method.params().size();
        const auto bad = [&](std::string message, std::string label) {
            report(Diagnostic::error(Code::InvalidOperatorDecl, std::move(message))
                       .primary(decl.name().span, std::move(label)));
        };
        if (method.is_static()) {
            bad(i18n::format("`operator{}` は static にできない", ast::op_spelling(op)),
                i18n::tr("static を付けている"));
            return;
        }
        const bool unary_ok = op == ast::OverloadableOp::Sub;
        if (arity != 1 && (!unary_ok || arity != 0)) {
            bad(i18n::format("`operator{}` の引数は 1 つ{}", ast::op_spelling(op),
                             unary_ok ? i18n::tr("（単項の `-` なら 0 個）") : ""),
                i18n::format("引数が {} 個ある", arity));
            return;
        }
        const bool comparison = op == ast::OverloadableOp::Eq || op == ast::OverloadableOp::Ne ||
                                op == ast::OverloadableOp::Lt || op == ast::OverloadableOp::Le ||
                                op == ast::OverloadableOp::Gt || op == ast::OverloadableOp::Ge;
        if (comparison && !method.return_type().is_bool() && !method.return_type().is_error()) {
            bad(i18n::format("`operator{}` の戻り値の型は `bool` でなければならない",
                             ast::op_spelling(op)),
                i18n::format("戻り値の型が {} になっている", quoted(method.return_type())));
            return;
        }
        for (const auto& other : method.owner()->methods_) {
            if (other.get() == &method) {
                break;
            }
            if (other->op() == op && other->params().size() == arity) {
                report(Diagnostic::error(Code::DuplicateDefinition,
                                         i18n::format("`operator{}` はすでに宣言されている",
                                                      ast::op_spelling(op)))
                           .primary(decl.name().span, i18n::tr("同じ演算子をもう一度宣言している"))
                           .secondary(other->decl().name().span, i18n::tr("最初の宣言はここ")));
                return;
            }
        }
    }

    // struct が自分自身を（ほかの struct のフィールドを通してでも）値として含んでいないか。
    void check_recursive_structs() {
        // 0: 未訪問、1: 訪問中、2: 済み
        std::unordered_map<const Struct*, int> state;
        std::vector<const Struct*> path;
        const auto visit = [&](const auto& self, const Struct* st) -> void {
            state[st] = 1;
            path.push_back(st);
            for (const Field* field : st->fields_) {
                // class は参照で持つので、自分自身を含んでもよい。enum は自分自身を含むケースの
                // 値を箱に入れて持つので、enum を通した循環はよい（decide_enum_boxes）
                std::vector<Type> parts;
                value_parts(field->type(), parts);
                for (const Type part : parts) {
                    const Struct* inner = part.is_struct() ? part.as_struct() : nullptr;
                    if (inner == nullptr) {
                        continue;
                    }
                    const int s = state[inner];
                    if (s == 1) {
                        report(Diagnostic::error(
                                   Code::RecursiveStruct,
                                   i18n::format("struct `{}` が自分自身を値として含んでいる",
                                                inner->name()))
                                   .primary(field->decl().type->span(),
                                            i18n::format("このフィールドの型は {}",
                                                         quoted(field->type())))
                                   .note(i18n::tr(
                                       "struct は値型なので、自分自身を含むと大きさが決まらない")));
                        break;
                    }
                    if (s == 0) {
                        self(self, inner);
                    }
                }
            }
            path.pop_back();
            state[st] = 2;
        };
        for (const auto& st : result_.structs_) {
            if (state[st.get()] == 0) {
                visit(visit, st.get());
            }
        }
    }

    // フィールドのデフォルト値と static フィールドの初期値を検査する。ローカル変数も
    // `this` もないところで検査する（ほかのフィールドは参照できない）。
    void check_field_defaults(const Struct& st) {
        const std::size_t saved = push_type_params(&st, nullptr);
        for (const auto& field : st.field_storage_) {
            const ast::Expr* value = field->default_value();
            if (value == nullptr) {
                continue;
            }
            flow_ = FlowState{};
            no_match_context_ = i18n::tr("フィールドのデフォルト値");
            const Type type = check_expr(value, field->type());
            no_match_context_ = {};
            require_type(value, type, field->type(), field->decl().type->span());
        }
        pop_type_params(saved);
    }

    // -----------------------------------------------------------------------
    // extern cpp（docs/spec.md §9）
    // -----------------------------------------------------------------------

    // C++ の関数・型との間で受け渡しできる型なら true。数値型・bool・char・string・生ポインタ・
    // extern cpp の struct（allow_void なら void も。戻り値の型）。
    static bool is_boundary_type(Type type, bool allow_void) {
        if (type.is_void()) {
            return allow_void;
        }
        if (type.is_numeric() || type.is_bool() || type.is_char() || type.is_string()) {
            return true;
        }
        if (type.is_pointer()) {
            return type.element().is_void() || is_boundary_type(type.element(), false);
        }
        if (type.is_array()) {
            return is_boundary_type(type.element(), false);
        }
        if (type.is_c_function()) {
            return true;
        }
        const Struct* st = type.as_struct();
        return st != nullptr && st->is_extern();
    }

    void check_boundary_type(Type type, Span at, bool allow_void) {
        if (type.is_error() || is_boundary_type(type, allow_void)) {
            return;
        }
        report(Diagnostic::error(
                   Code::InvalidExternCpp,
                   i18n::format("C++ との間では {} の値を受け渡しできない", quoted(type)))
                   .primary(at)
                   .note(i18n::tr(
                       "受け渡しできるのは、数値型・`bool`・`char`・`string`・生ポインタと、"
                       "`extern cpp` で宣言した struct"))
                   .help(i18n::tr("C++ 側に、受け渡しできる型を使う薄いラッパーを書く")));
    }

    // `extern cpp` で宣言した関数（C++ の型のメソッドも）を検査する。
    void check_extern_function(const Function& fn) {
        const ast::FunctionDecl& decl = fn.decl();
        if (decl.body() != nullptr) {
            report(Diagnostic::error(Code::InvalidExternCpp,
                                     i18n::tr("C++ の関数の宣言には本体を書けない"))
                       .primary(decl.body()->span())
                       .help(i18n::tr(
                           "C++ 側で定義した関数の宣言だけを `f64 sqrt(f64 x);` のように書く")));
        }
        if (!decl.type_params().empty()) {
            report(
                Diagnostic::error(Code::InvalidExternCpp,
                                  i18n::tr("C++ のテンプレートはまだ宣言できない"))
                    .primary(decl.type_params().front().name.span)
                    .note(i18n::tr("型を決めたものを、型ごとに宣言する（オーバーロードできる）")));
            return;
        }
        if (decl.is_virtual() || decl.is_override()) {
            report(Diagnostic::error(
                       Code::InvalidExternCpp,
                       i18n::tr("C++ の型のメソッドに virtual / override は付けられない"))
                       .primary(decl.name().span));
        }
        if (!fn.is_constructor()) {
            check_boundary_type(fn.return_type(), decl.return_type()->span(), !decl.is_constant());
        }
        std::size_t i = 0;
        for (const ast::Param& param : decl.params()) {
            const Variable* var = fn.params().at(i);
            ++i;
            if (param.is_escaping) {
                continue; // 関数型（受け渡しできない型として下で報告する）
            }
            check_boundary_type(var->type(), param.type->span(), false);
        }
    }

    // `shared class` と、その継承を検査する（docs/spec.md §14.1）。フィールドは、`const` で別の
    // スレッドに渡せる型か、スレッドの間で安全な型（`Mutex<T>`・`Atomic<T>`・`Channel<T>`・
    // shared class）でなければならない。
    void check_shared_class(const Struct& st) {
        const ast::StructDecl& decl = st.decl();
        if (st.base() != nullptr && st.base()->is_shared() != st.is_shared()) {
            report(Diagnostic::error(
                       Code::InvalidSharedClass,
                       st.is_shared() ? i18n::tr("`shared class` は普通の class を継承できない")
                                      : i18n::tr("普通の class は `shared class` を継承できない"))
                       .primary(decl.bases().front().span)
                       .note(i18n::tr("shared class どうしでだけ継承できる")));
        }
        if (!st.is_shared()) {
            return;
        }
        for (const Field* field : st.fields()) {
            const Type type = field->type();
            if (type.is_error()) {
                continue;
            }
            const bool safe_type =
                type.is_sync() || (type.is_class() && is_sendable(type)) ||
                (type.is_optional() && type.element().is_class() && is_sendable(type.element()));
            if (safe_type) {
                continue;
            }
            if (field->is_const() && is_sendable(type)) {
                continue;
            }
            auto d =
                Diagnostic::error(Code::InvalidSharedClass,
                                  i18n::format("`shared class` のフィールド `{}` は、スレッドの"
                                               "間で安全でない",
                                               field->name()));
            d.primary(field->decl().span);
            if (!is_sendable(type)) {
                d.note(i18n::format("{} の値は別のスレッドに渡せない", quoted(type)));
            } else {
                d.note(i18n::tr("いくつものスレッドから書き換えられると、データ競合になる"));
            }
            d.help(i18n::format("書き換えないなら `const {} {};`、書き換えるなら "
                                "`Mutex<{}>` / `Atomic<{}>` に入れる",
                                type.name(), field->name(), type.name(), type.name()));
            report(std::move(d));
        }
    }

    // `extern cpp` で宣言した struct（C++ の型）を検査する。
    void check_extern_struct(const Struct& st) {
        const ast::StructDecl& decl = st.decl();
        if (st.is_generic()) {
            report(Diagnostic::error(Code::InvalidExternCpp,
                                     i18n::tr("C++ のクラステンプレートはまだ宣言できない"))
                       .primary(decl.type_params().front().name.span)
                       .note(i18n::tr(
                           "型引数を決めた型を、C++ 側で `using` を使って名前を付けて宣言する")));
        }
        if (!decl.bases().empty()) {
            report(Diagnostic::error(Code::InvalidExternCpp,
                                     i18n::tr("C++ の型には基底の型・interface を書けない"))
                       .primary(decl.bases().front().span));
        }
        for (const Field* field : st.fields()) {
            check_boundary_type(field->type(), field->decl().type->span(), false);
        }
        for (const Field* field : st.static_fields()) {
            check_boundary_type(field->type(), field->decl().type->span(), false);
        }
        for (const ast::FieldDecl& field : decl.fields()) {
            // C の構造体（コンストラクタのない型）は、リテラルで書かなかったフィールドに
            // デフォルト値を入れる（Vulkan の sType など）。コンストラクタのある C++ の型は書けない
            if (field.default_value != nullptr && !st.constructors().empty()) {
                report(
                    Diagnostic::error(Code::InvalidExternCpp,
                                      i18n::tr("コンストラクタを宣言した C++ の型のフィールドには"
                                               "デフォルト値を書けない"))
                        .primary(field.default_value->span())
                        .note(i18n::tr("フィールドの値は C++ 側のコンストラクタで決める")));
            }
            if (field.default_value != nullptr && field.is_static) {
                report(
                    Diagnostic::error(Code::InvalidExternCpp,
                                      i18n::tr("C++ の型の static フィールドには初期値を書けない"))
                        .primary(field.default_value->span())
                        .note(i18n::tr("static フィールドの値は C++ 側で決める")));
            }
            if (field.is_weak) {
                report(Diagnostic::error(Code::InvalidExternCpp,
                                         i18n::tr("C++ の型のフィールドに `weak` は付けられない"))
                           .primary(field.span));
            }
        }
        for (const auto& method : st.methods()) {
            if (!method->is_destructor()) {
                check_extern_function(*method);
            }
        }
    }

    void check_function(Function& fn) {
        function_ = &fn;
        flow_ = FlowState{};
        loops_.clear();
        // unsafe 関数の本体は、全体が unsafe の中（docs/spec.md §5.8）
        unsafe_depth_ = fn.decl().is_unsafe() ? 1 : 0;
        const std::size_t saved_type_params = push_type_params(fn.owner(), &fn);

        // メソッドの中では、struct のメンバを名前だけで参照できる（引数とローカル変数が優先）
        // 基底 class のメンバも、使えるもの（private でないもの）は名前だけで参照できる
        const Struct* owner = fn.owner();
        if (owner != nullptr) {
            Scope& members = scopes_.emplace_back();
            for (const Struct* s = owner; s != nullptr; s = s->base_) {
                for (const auto& [name, member] : s->members_) {
                    const bool visible =
                        s == owner ||
                        std::visit(
                            [](const auto* m) { return m->access() != ast::Access::Private; },
                            member);
                    if (visible) {
                        const Symbol symbol =
                            std::visit([](const auto* m) -> Symbol { return m; }, member);
                        members.emplace(name, Entry{.symbol = symbol, .span = {}});
                    }
                }
            }
        }
        // 派生 class のコンストラクタの最初の文は `super(...)` にできる
        super_call_ = nullptr;
        allowed_super_call_ = nullptr;
        if (fn.is_constructor() && owner != nullptr && owner->base_ != nullptr &&
            fn.decl().body() != nullptr && !fn.decl().body()->stmts().empty()) {
            if (const auto* first =
                    ast::dyn_cast<ast::ExprStmt>(fn.decl().body()->stmts().front())) {
                const auto* call = ast::dyn_cast<ast::CallExpr>(first->expr());
                if (call != nullptr && ast::isa<ast::SuperExpr>(*strip_parens(call->callee()))) {
                    allowed_super_call_ = call;
                }
            }
        }

        // 引数と本体の一番外側は同じスコープ（C++ と同じく、本体で引数と同じ名前を宣言できない）
        scopes_.emplace_back();
        for (const Variable* param : fn.params_) {
            if (!param->name().name.empty()) {
                declare(param->name(), param, i18n::tr("引数"));
            }
            flow_.set_assigned(param->index(), true);
        }
        if (const ast::BlockStmt* body = fn.decl().body()) {
            check_block_stmts(*body);
            if (fn.is_constructor() && owner != nullptr && owner->base_ != nullptr &&
                allowed_super_call_ == nullptr && !is_default_constructible(*owner->base_)) {
                report(Diagnostic::error(
                           Code::InvalidConstructor,
                           i18n::format("基底 class `{}` を初期化していない", owner->base_->name()))
                           .primary(fn.decl().name().span)
                           .note(i18n::format("`{}` は引数なしでは作れない", owner->base_->name()))
                           .help(i18n::tr(
                               "コンストラクタの最初の文で `super(...);` と書いて初期化する")));
            }
            if (flow_.reachable && fn.is_constructor()) {
                const Span end{
                    .file = body->span().file,
                    .begin = body->span().end - std::min(body->span().size(), 1U),
                    .end = body->span().end,
                };
                check_constructor_fields(end);
            }
            if (flow_.reachable && !fn.return_type_.is_void() && !fn.return_type_.is_error()) {
                const Span end{
                    .file = body->span().file,
                    .begin = body->span().end - std::min(body->span().size(), 1U),
                    .end = body->span().end,
                };
                report(Diagnostic::error(
                           Code::MissingReturn,
                           i18n::format("関数 `{}` が値を返さずに終わることがある", fn.name()))
                           .primary(end, i18n::tr("`return` せずにここに達する"))
                           .secondary(fn.decl().return_type()->span(),
                                      i18n::format("戻り値の型は {}", quoted(fn.return_type_))));
            }
        }
        scopes_.pop_back();
        if (owner != nullptr) {
            scopes_.pop_back();
        }
        pop_type_params(saved_type_params);
        function_ = nullptr;
        unsafe_depth_ = 0;
    }

    // 値を必ず指定しなければならないフィールドなら true（デフォルト値がなく、`T?` でもない）。
    // class のコンストラクタはこれらのフィールドに必ず代入する。
    static bool needs_value(const Field& field) {
        return !field.is_static() && field.default_value() == nullptr &&
               !field.type().is_optional() && !field.type().is_error();
    }

    // コンストラクタの終わり（at）で、値の要るフィールドがすべて代入済みかを調べる。
    void check_constructor_fields(Span at) {
        std::string names;
        for (const Field* field : function_->owner()->fields_) {
            if (needs_value(*field) && !flow_.is_field_assigned(field->index())) {
                names += names.empty() ? "" : ", ";
                names += std::format("`{}`", field->name());
            }
        }
        if (names.empty()) {
            return;
        }
        report(Diagnostic::error(Code::UninitializedField,
                                 i18n::format("コンストラクタがフィールド {} に代入せずに終わる"
                                              "ことがある",
                                              names))
                   .primary(at, i18n::tr("ここに達するまでに代入していない"))
                   .note(i18n::tr(
                       "デフォルト値がなく `T?` でもないフィールドには、コンストラクタで必ず"
                       "代入する"))
                   .help(i18n::tr("フィールドにデフォルト値を書くか、コンストラクタで代入する")));
    }

    // コンストラクタの中で、this のフィールドを読む。値の要るフィールドに代入する前なら報告する。
    void check_field_read(Span at, const Field& field) {
        if (function_ == nullptr || !function_->is_constructor() || !needs_value(field) ||
            &field.owner() != function_->owner() || flow_.is_field_assigned(field.index())) {
            return;
        }
        report(
            Diagnostic::error(
                Code::UninitializedField,
                i18n::format("フィールド `{}` を代入する前に読んでいる", field.name()))
                .primary(at, i18n::tr("コンストラクタのここでは、まだ値が入っていないことがある"))
                .secondary(field.decl().name.span, i18n::tr("デフォルト値なしで宣言している")));
        flow_.set_field_assigned(field.index());
    }

    // メンバ（owner の、アクセス修飾子が access のもの）を今の場所から使えるか。
    bool is_accessible(const Struct& owner, ast::Access access) const {
        switch (access) {
            case ast::Access::Default:
            case ast::Access::Public:
                return true;
            case ast::Access::Private:
                return function_ != nullptr && function_->owner() == &owner;
            case ast::Access::Protected:
                // 派生 class のメソッドの中からも使える
                return function_ != nullptr && function_->owner() != nullptr &&
                       function_->owner()->is_subclass_of(owner);
        }
        return true;
    }

    // メンバを今の場所から使えなければ報告して false。
    bool check_access(const Struct& owner, ast::Access access, std::string_view what, Span at,
                      Span declared) {
        if (is_accessible(owner, access)) {
            return true;
        }
        const bool is_private = access == ast::Access::Private;
        report(Diagnostic::error(Code::InaccessibleMember,
                                 i18n::format("{}{}は {} なので、`{}` の外からは使えない", what,
                                              spaced_after(what),
                                              is_private ? "private" : "protected", owner.name()))
                   .primary(at)
                   .secondary(declared, i18n::tr("ここで宣言している"))
                   .note(owner.is_class()
                             ? i18n::tr("class のメンバは、何も書かなければ private")
                             : i18n::tr("struct のメンバは、何も書かなければ public")));
        return false;
    }

    bool check_member_access(const Member& member, Span at) {
        return std::visit(
            [&](const auto* m) -> bool {
                using T = std::remove_cvref_t<decltype(*m)>;
                if constexpr (std::is_same_v<T, Field>) {
                    return check_access(m->owner(), m->access(),
                                        i18n::format("フィールド `{}`", m->name()), at,
                                        m->decl().name.span);
                } else {
                    return check_access(*m->owner(), m->access(),
                                        i18n::format("メソッド `{}`", m->name()), at,
                                        m->decl().name().span);
                }
            },
            member);
    }

    // -----------------------------------------------------------------------
    // 文
    // -----------------------------------------------------------------------

    void check_stmt(const ast::Stmt* stmt) {
        if (stmt == nullptr) {
            return;
        }
        // 文ごとに、変数を使った回数を数え直す（中の文が終われば外の文の数に戻す）
        auto saved_uses = std::exchange(stmt_uses_, {});
        check_stmt_inner(stmt);
        stmt_uses_ = std::move(saved_uses);
    }

    void check_stmt_inner(const ast::Stmt* stmt) {
        switch (stmt->kind()) {
            case ast::StmtKind::Block:
                scopes_.emplace_back();
                check_block_stmts(*ast::cast<ast::BlockStmt>(stmt));
                scopes_.pop_back();
                return;
            case ast::StmtKind::Expr:
                if (const auto* match =
                        ast::dyn_cast<ast::MatchExpr>(ast::cast<ast::ExprStmt>(stmt)->expr())) {
                    check_match(*match, std::nullopt, true);
                } else {
                    const ast::Expr* e = ast::cast<ast::ExprStmt>(stmt)->expr();
                    warn_unused_result(e, check_expr(e, std::nullopt));
                }
                return;
            case ast::StmtKind::VarDecl:
                check_var_decl(*ast::cast<ast::VarDeclStmt>(stmt));
                return;
            case ast::StmtKind::If:
                check_if(*ast::cast<ast::IfStmt>(stmt));
                return;
            case ast::StmtKind::While:
                check_while(*ast::cast<ast::WhileStmt>(stmt));
                return;
            case ast::StmtKind::For:
                check_for(*ast::cast<ast::ForStmt>(stmt));
                return;
            case ast::StmtKind::ForIn:
                check_for_in(*ast::cast<ast::ForInStmt>(stmt));
                return;
            case ast::StmtKind::Return:
                check_return(*ast::cast<ast::ReturnStmt>(stmt));
                return;
            case ast::StmtKind::Unsafe:
                ++unsafe_depth_;
                check_stmt_inner(ast::cast<ast::UnsafeStmt>(stmt)->body());
                --unsafe_depth_;
                return;
            case ast::StmtKind::Break:
            case ast::StmtKind::Continue:
                check_jump(*stmt);
                return;
            case ast::StmtKind::Defer:
                check_defer(*ast::cast<ast::DeferStmt>(stmt));
                return;
        }
    }

    // 値を捨てる式（式文など）の値が Result なら警告する（Err を見落とさないように）。
    void warn_unused_result(const ast::Expr* expr, Type type) {
        if (const auto* call = ast::dyn_cast<ast::CallExpr>(strip_parens(expr))) {
            const auto* callee = ast::dyn_cast<ast::MemberExpr>(strip_parens(call->callee()));
            const std::optional<BuiltinMember> builtin =
                callee != nullptr ? result_.builtin_member_of(*callee) : std::nullopt;
            // spawn の結果（thread.Handle）は使わなくてよい（スコープの終わりで待つ）
            if (builtin && is_list_function_member(*builtin) &&
                *builtin != BuiltinMember::ScopeSpawn && !type.is_error() && !type.is_void()) {
                auto d =
                    Diagnostic::warning(Code::UnusedValue, i18n::format("`{}` の結果を使っていない",
                                                                        callee->member().name))
                        .primary(expr->span(), i18n::tr("元のリストは変わらない"));
                if (*builtin == BuiltinMember::ListSort) {
                    d.help(i18n::tr("並べ替えたリストを使うなら `xs = xs.sort();` と書く"));
                }
                report(std::move(d));
                return;
            }
        }
        if (!type.is_result() || ast::isa<ast::AssignExpr>(*strip_parens(expr))) {
            return;
        }
        report(Diagnostic::warning(Code::UnusedResult,
                                   i18n::format("{} の値を使っていない", quoted(type)))
                   .primary(expr->span(), i18n::tr("Err のときのエラーを見落とす"))
                   .help(i18n::tr("`?` で呼び出し元に伝えるか、`match` で Err を扱う")));
    }

    // ブロックの中の文を、今のスコープのまま検査する。
    void check_block_stmts(const ast::BlockStmt& block) {
        for (const ast::Stmt* stmt : block.stmts()) {
            check_stmt(stmt);
        }
    }

    // ループなどの本体。ブロックなら、今のスコープのまま中の文を検査する。
    void check_body_in_current_scope(const ast::Stmt* body) {
        if (const auto* block = ast::dyn_cast<ast::BlockStmt>(body)) {
            check_block_stmts(*block);
        } else {
            check_stmt(body);
        }
    }

    void check_var_decl(const ast::VarDeclStmt& stmt) {
        const bool is_auto = ast::isa<ast::AutoTypeExpr>(*stmt.type());
        Type type = TypeKind::Error;
        if (is_auto) {
            // `auto x = 初期化式;`: 初期化式の型にする（変数を登録する前に検査する）
            if (stmt.init() == nullptr) {
                report(Diagnostic::error(
                           Code::CannotInferType,
                           i18n::format("`auto` の変数 `{}` に初期値がない", stmt.name().name))
                           .primary(stmt.span(), i18n::tr("型を決めるための初期値が必要"))
                           .help(i18n::tr("型を書くか、初期値を書く")));
            } else {
                type = check_expr(stmt.init(), std::nullopt);
                if (type.is_void()) {
                    report(
                        Diagnostic::error(Code::InvalidVoidType,
                                          i18n::tr("`void` の値で `auto` の変数を初期化できない"))
                            .primary(stmt.init()->span()));
                    type = TypeKind::Error;
                }
                consume(stmt.init(), type);
            }
        } else {
            type = resolve_type(stmt.type());
            if (type.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("変数の型に `void` は使えない"))
                           .primary(stmt.type()->span()));
                type = TypeKind::Error;
            }
        }
        // 初期化式は、変数を登録する前に検査する（`int x = x;` の右辺は外側の x）
        if (stmt.init() != nullptr && !is_auto) {
            const Type init = check_expr(stmt.init(), type);
            require_type(stmt.init(), init, type, stmt.type()->span());
        }

        Variable& var = new_variable(Variable::Kind::Local, stmt.name(), type);
        var.is_const_ = stmt.is_const();
        result_.var_decls_.emplace(&stmt, &var);
        if (stmt.is_const() && stmt.init() == nullptr) {
            report(
                Diagnostic::error(Code::ConstWithoutInitializer,
                                  i18n::format("const 変数 `{}` に初期値がない", stmt.name().name))
                    .primary(stmt.span(), i18n::tr("初期値が必要"))
                    .note(i18n::tr("const 変数は後から代入できないので、宣言のときに値を決める")));
        }
        flow_.set_assigned(var.index(), stmt.init() != nullptr || !flow_.reachable);
        if (!stmt.name().name.empty()) {
            declare(stmt.name(), &var, i18n::tr("変数"));
        }
    }

    void check_condition(const ast::Expr* cond) {
        const Type type = check_expr(cond, Type{TypeKind::Bool});
        if (!type.is_error() && !type.is_bool()) {
            auto d =
                Diagnostic::error(Code::TypeMismatch, i18n::tr("条件は `bool` でなければならない"))
                    .primary(cond->span(), i18n::format("この式の型は {}", quoted(type)));
            if (type.is_optional()) {
                d.help(i18n::tr(
                    "値があるかを調べるなら `x != null`、取り出すなら `if (T v = x)` と書く"));
            } else {
                d.note(i18n::tr("整数を条件にはできない（暗黙の型変換はしない）"))
                    .help(i18n::tr("`x != 0` のように比較を書く"));
            }
            report(std::move(d));
        }
    }

    void check_if(const ast::IfStmt& stmt) {
        if (stmt.binding() == nullptr) {
            check_condition(stmt.cond());
        }
        const FlowState after_cond = flow_;

        scopes_.emplace_back();
        if (stmt.binding() != nullptr) {
            check_if_binding(stmt, *stmt.binding());
        }
        check_stmt(stmt.then_branch());
        scopes_.pop_back();
        const FlowState after_then = std::exchange(flow_, after_cond);

        if (stmt.else_branch() != nullptr) {
            scopes_.emplace_back();
            check_stmt(stmt.else_branch());
            scopes_.pop_back();
        }
        flow_ = FlowState::join(after_then, flow_);
    }

    // `if (T x = opt)`。opt（stmt.cond()）は `T?` の値で、値があれば T の値を取り出して x に
    // 入れ、then を実行する。x は then の中だけで使える（then のスコープの中で呼ぶ）。
    void check_if_binding(const ast::IfStmt& stmt, const ast::VarDeclStmt& binding) {
        std::optional<Type> declared;
        if (!ast::isa<ast::AutoTypeExpr>(*binding.type())) {
            declared = resolve_type(binding.type());
        }
        const Type value =
            check_expr(stmt.cond(), declared && !declared->is_error() && !declared->is_void()
                                        ? std::optional<Type>{result_.optional_type(*declared)}
                                        : std::nullopt);
        Type inner = TypeKind::Error;
        if (value.is_optional()) {
            inner = value.element();
        } else if (!value.is_error()) {
            report(
                Diagnostic::error(Code::InvalidOperandType,
                                  i18n::format("`if (T x = ...)` で取り出せるのは `T?` の値だが、"
                                               "{} の値",
                                               quoted(value)))
                    .primary(stmt.cond()->span(), i18n::format("この式の型は {}", quoted(value)))
                    .help(i18n::tr("条件を書くなら `if (x == y)` のように `bool` の式にする")));
        }
        if (declared && !declared->is_error() && !inner.is_error() && *declared != inner) {
            report(
                Diagnostic::error(Code::TypeMismatch,
                                  i18n::format("取り出す値の型は {} だが、変数の型は {}",
                                               quoted(inner), quoted(*declared)))
                    .primary(binding.type()->span())
                    .secondary(stmt.cond()->span(), i18n::format("この式の型は {}", quoted(value)))
                    .help(i18n::tr("`auto` と書けば中の型になる")));
        }
        const Variable& holder =
            new_variable(Variable::Kind::Local, {.name = "optional", .span = stmt.cond()->span()},
                         value.is_optional() ? value : Type{TypeKind::Error});
        Variable& var =
            new_variable(Variable::Kind::Local, binding.name(), declared ? *declared : inner);
        flow_.set_assigned(holder.index(), true);
        flow_.set_assigned(var.index(), true);
        declare(binding.name(), &var, i18n::tr("変数"));
        result_.if_bindings_.insert_or_assign(&stmt,
                                              Analysis::IfBinding{.var = &var, .holder = &holder});
    }

    // ループの本体を検査する。終わった後の flow_ は、本体の終わりと continue の合流。
    Loop check_loop_body(const ast::Stmt* body, bool share_scope) {
        const FlowState entry = flow_;
        const auto first_inner = static_cast<std::uint32_t>(function_->variables_.size());
        loops_.emplace_back();
        if (share_scope) {
            check_body_in_current_scope(body);
        } else {
            scopes_.emplace_back();
            check_body_in_current_scope(body);
            scopes_.pop_back();
        }
        Loop loop = std::move(loops_.back());
        loops_.pop_back();
        flow_ = FlowState::join(flow_, loop.continues.state);
        check_moved_in_loop(entry, first_inner);
        return loop;
    }

    // ループの本体の終わり（次の周回の始め）で、ループの外の変数を移したままなら報告する
    // （次の周回でもう一度使う）。entry はループに入る前の状態、first_inner はループの中で
    // 宣言した最初の変数の Variable::index()。
    void check_moved_in_loop(const FlowState& entry, std::uint32_t first_inner) {
        for (std::uint32_t i = 0; i < first_inner && i < flow_.moved.size(); ++i) {
            if (!flow_.is_moved(i) || entry.is_moved(i)) {
                continue;
            }
            const Variable& var = *function_->variables_.at(i);
            auto d = Diagnostic::error(
                Code::MovedValue,
                i18n::format("ループの中で変数 `{}` の所有権を移したまま、次の周回に進みうる",
                             var.name().name));
            if (const auto it = moved_at_.find(i); it != moved_at_.end()) {
                d.primary(it->second, i18n::tr("ここで所有権を移している"));
            } else {
                d.primary(var.name().span);
            }
            d.help(i18n::tr("移した後で新しい値を代入するか、移した後は break / return で抜ける"));
            report(std::move(d));
            flow_.set_moved(i, false);
        }
    }

    // ループの後の状態。条件が偽になって抜けるか（infinite でなければ）、break で抜ける。
    void finish_loop(const FlowState& after_cond, const Loop& loop, bool infinite) {
        flow_ = infinite ? loop.breaks.state : FlowState::join(after_cond, loop.breaks.state);
    }

    void check_while(const ast::WhileStmt& stmt) {
        check_condition(stmt.cond());
        const FlowState after_cond = flow_;
        const Loop loop = check_loop_body(stmt.body(), false);
        finish_loop(after_cond, loop, is_true_literal(stmt.cond()));
    }

    void check_for(const ast::ForStmt& stmt) {
        // 初期化部と本体の一番外側は同じスコープ（C++ と同じ）
        scopes_.emplace_back();
        check_stmt(stmt.init());
        if (stmt.cond() != nullptr) {
            check_condition(stmt.cond());
        }
        const FlowState after_cond = flow_;
        const Loop loop = check_loop_body(stmt.body(), true);
        if (stmt.step() != nullptr) {
            no_match_context_ = i18n::tr("for の更新式");
            check_expr(stmt.step(), std::nullopt);
            no_match_context_ = {};
        }
        finish_loop(after_cond, loop, stmt.cond() == nullptr || is_true_literal(stmt.cond()));
        scopes_.pop_back();
    }

    // 範囲 for。ループ変数は読み取り専用。リストは最初にコピーし（共有するだけ）、コピーした
    // 時点の要素を順に取り出す（本体でリストを書き換えても、取り出す要素は変わらない）。
    void check_for_in(const ast::ForInStmt& stmt) {
        scopes_.emplace_back();
        std::optional<Type> declared;
        if (!ast::isa<ast::AutoTypeExpr>(*stmt.type())) {
            declared = resolve_type(stmt.type());
            if (declared->is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("変数の型に `void` は使えない"))
                           .primary(stmt.type()->span()));
                declared = TypeKind::Error;
            }
        }

        Type element = TypeKind::Error;
        Type first_type = TypeKind::Error;
        Type second_type = TypeKind::Error;
        // 辞書の値の型（分割代入のときだけ使う）
        Type value_type = TypeKind::Error;
        bool pair_ok = !stmt.value_name().has_value();
        bool tuple_pair = false;
        if (stmt.range_end() != nullptr) {
            const std::optional<Type> hint =
                declared && declared->is_integer() ? declared : std::nullopt;
            const auto [l, r] =
                check_operands(stmt.iterable(), stmt.range_end(), hint, ast::BinaryOp::Lt);
            bool ok = !l.is_error() && !r.is_error();
            for (const auto& [e, t] :
                 {std::pair{stmt.iterable(), l}, std::pair{stmt.range_end(), r}}) {
                if (!t.is_error() && !t.is_integer()) {
                    report(
                        Diagnostic::error(
                            Code::InvalidOperandType,
                            i18n::format("範囲の端は整数でなければならないが、{} の値", quoted(t)))
                            .primary(e->span()));
                    ok = false;
                }
            }
            if (ok && l != r) {
                report(Diagnostic::error(Code::TypeMismatch,
                                         i18n::format("範囲の始まりの型 {} と終わりの型 {} が違う",
                                                      quoted(l), quoted(r)))
                           .primary(stmt.iterable()->span(), std::format("{}", quoted(l)))
                           .secondary(stmt.range_end()->span(), std::format("{}", quoted(r))));
                ok = false;
            }
            if (ok) {
                element = l;
                first_type = l;
                second_type = l;
            }
        } else {
            const Type iterable = check_expr(
                stmt.iterable(),
                declared ? std::optional<Type>{result_.list_type(*declared)} : std::nullopt);
            if (iterable.is_list() && stmt.value_name() && iterable.element().is_tuple() &&
                iterable.element().elements().size() == 2) {
                // `for (auto (i, x) in xs.enumerate())`
                element = nth(iterable.element().elements(), 0);
                value_type = nth(iterable.element().elements(), 1);
                first_type = iterable;
                second_type = TypeKind::I32;
                pair_ok = true;
                tuple_pair = true;
            } else if (iterable.is_list() || iterable.is_array() || iterable.is_view()) {
                element = iterable.element();
                first_type = iterable;
                second_type = TypeKind::I32;
                if (!Analysis::is_copyable(element)) {
                    report(Diagnostic::error(
                               Code::NotCopyable,
                               i18n::format("コピーできない値のリスト {} は、"
                                            "`for (... in ...)` で回せない（今のところ）",
                                            quoted(iterable)))
                               .primary(stmt.iterable()->span())
                               .note(i18n::tr("`for` は要素をコピーして変数に入れる"))
                               .help(i18n::tr(
                                   "添字で回す: `for (int i in 0..xs.len) { xs[i].f ... }`")));
                    element = TypeKind::Error;
                }
            } else if (iterable.is_set()) {
                element = iterable.element();
                first_type = result_.list_type(element);
                second_type = TypeKind::I32;
            } else if (iterable.is_map()) {
                if (!stmt.value_name()) {
                    report(Diagnostic::error(Code::InvalidOperandType,
                                             i18n::tr("辞書はキーと値の組で取り出す"))
                               .primary(stmt.name().span)
                               .help(i18n::format("`for (auto ({}, value) in ...)` と書く",
                                                  stmt.name().name)));
                }
                element = iterable.key();
                value_type = iterable.element();
                first_type = result_.list_type(element);
                second_type = TypeKind::I32;
                pair_ok = true;
            } else if (!iterable.is_error()) {
                report(
                    Diagnostic::error(
                        Code::InvalidOperandType,
                        i18n::format("{} の値からは要素を順に取り出せない", quoted(iterable)))
                        .primary(stmt.iterable()->span(),
                                 i18n::format("この式の型は {}", quoted(iterable)))
                        .note(i18n::tr("`for (... in ...)` に使えるのは、リスト・集合・辞書と範囲 "
                                       "`始まり..終わり`")));
            } else {
                pair_ok = true; // エラーは報告済み
            }
        }
        if (!pair_ok) {
            report(Diagnostic::error(
                       Code::InvalidOperandType,
                       i18n::tr("`auto (a, b)` で取り出せるのは、辞書と、要素が 2 個のタプル"
                                "のリストだけ"))
                       .primary(stmt.value_name()->span));
        }
        if (declared && !declared->is_error() && !element.is_error() && *declared != element) {
            report(Diagnostic::error(Code::TypeMismatch,
                                     i18n::format("ループ変数の型は {} だが、要素の型は {}",
                                                  quoted(*declared), quoted(element)))
                       .primary(stmt.type()->span())
                       .help(i18n::tr("`auto` と書けば要素の型になる")));
        }
        const Type var_type = declared ? *declared : element;

        const ast::Identifier hidden{.name = "", .span = stmt.span()};
        Variable& first = new_variable(
            Variable::Kind::Local,
            {.name = stmt.range_end() != nullptr ? "range" : "list", .span = hidden.span},
            first_type);
        Variable& second = new_variable(
            Variable::Kind::Local,
            {.name = stmt.range_end() != nullptr ? "range_end" : "index", .span = hidden.span},
            second_type);
        Variable& var = new_variable(Variable::Kind::Local, stmt.name(), var_type);
        var.is_const_ = true;
        for (const Variable* v : {&first, &second, &var}) {
            flow_.set_assigned(v->index(), true);
        }
        if (!stmt.name().name.empty()) {
            declare(stmt.name(), &var, i18n::tr("変数"));
        }
        Analysis::ForInVariables vars{.var = &var, .first = &first, .second = &second};
        if (tuple_pair) {
            Variable& value = new_variable(Variable::Kind::Local, *stmt.value_name(), value_type);
            value.is_const_ = true;
            flow_.set_assigned(value.index(), true);
            declare(*stmt.value_name(), &value, i18n::tr("変数"));
            vars.value_var = &value;
            vars.tuple_pair = true;
        } else if (stmt.value_name() && value_type.kind() != TypeKind::Error) {
            const Variable& map =
                new_variable(Variable::Kind::Local, {.name = "map", .span = hidden.span},
                             result_.map_type(element, value_type));
            const Variable& values =
                new_variable(Variable::Kind::Local, {.name = "values", .span = hidden.span},
                             result_.list_type(value_type));
            Variable& value = new_variable(Variable::Kind::Local, *stmt.value_name(), value_type);
            value.is_const_ = true;
            flow_.set_assigned(map.index(), true);
            flow_.set_assigned(values.index(), true);
            flow_.set_assigned(value.index(), true);
            declare(*stmt.value_name(), &value, i18n::tr("変数"));
            vars.value_var = &value;
            vars.values = &values;
            vars.map = &map;
        }
        result_.for_ins_.insert_or_assign(&stmt, vars);

        const FlowState after_cond = flow_;
        const Loop loop = check_loop_body(stmt.body(), true);
        finish_loop(after_cond, loop, false);
        scopes_.pop_back();
    }

    // `defer body`。body はスコープを抜けるときに実行するので、ここでの代入は後の文から見て
    // 済んだことにしない。body の中で使う変数は、defer を書いた時点で値が入っていること。
    // body から外へ抜ける return / break / continue は書けない。
    void check_defer(const ast::DeferStmt& stmt) {
        const ast::Stmt* body = stmt.body();
        // return / break / continue は、それぞれの検査で「defer の中では使えない」と報告する
        const bool is_jump = body != nullptr &&
                             (ast::isa<ast::ReturnStmt>(*body) || ast::isa<ast::BreakStmt>(*body) ||
                              ast::isa<ast::ContinueStmt>(*body));
        if (body != nullptr && !is_jump && !ast::isa<ast::ExprStmt>(*body) &&
            !ast::isa<ast::BlockStmt>(*body)) {
            report(Diagnostic::error(Code::InvalidDefer,
                                     i18n::tr("`defer` の後ろには式文かブロックを書く"))
                       .primary(body->span())
                       .help(i18n::tr("いくつかの文を実行するなら `defer { ... }` と書く")));
            return;
        }
        const FlowState saved_flow = flow_;
        std::vector<Loop> saved_loops = std::exchange(loops_, {});
        ++defer_depth_;
        scopes_.emplace_back();
        check_stmt(body);
        scopes_.pop_back();
        --defer_depth_;
        loops_ = std::move(saved_loops);
        flow_ = saved_flow;
    }

    void check_return(const ast::ReturnStmt& stmt) {
        if (defer_depth_ > 0) {
            report(Diagnostic::error(Code::InvalidDefer,
                                     i18n::tr("`defer` の中では `return` を使えない"))
                       .primary(stmt.span())
                       .note(i18n::tr("defer の本体は、スコープを抜ける途中で実行する")));
            if (stmt.value() != nullptr) {
                check_expr(stmt.value(), std::nullopt);
            }
            return;
        }
        if (!lambda_stack_.empty()) {
            check_lambda_return(stmt);
            return;
        }
        const Type ret = function_->return_type_;
        const ast::TypeExpr* ret_expr = function_->decl().return_type();
        if (stmt.value() == nullptr) {
            if (!ret.is_void() && !ret.is_error()) {
                report(
                    Diagnostic::error(Code::InvalidReturn, i18n::tr("`return` に値がない"))
                        .primary(stmt.span(), i18n::format("{} の値を返す必要がある", quoted(ret)))
                        .secondary(ret_expr->span(), i18n::tr("戻り値の型はここで決めている")));
            }
        } else if (ret.is_void()) {
            check_expr(stmt.value(), std::nullopt);
            report(Diagnostic::error(Code::InvalidReturn,
                                     i18n::tr("戻り値が `void` の関数で値を返している"))
                       .primary(stmt.value()->span(), i18n::tr("この値は返せない"))
                       .secondary(ret_expr->span(), i18n::tr("戻り値の型はここで決めている")));
        } else {
            const Type value = check_expr(stmt.value(), ret);
            require_type(stmt.value(), value, ret, ret_expr->span());
        }
        if (function_->is_constructor() && flow_.reachable) {
            check_constructor_fields(stmt.span());
        }
        flow_ = FlowState::unreachable();
    }

    // ラムダの中の return。戻り値の型が決まっていなければ、最初の return の値の型にする。
    void check_lambda_return(const ast::ReturnStmt& stmt) {
        LambdaContext& ctx = lambda_stack_.back();
        if (!ctx.return_type) {
            Type type = TypeKind::Void;
            if (stmt.value() != nullptr) {
                type = check_expr(stmt.value(), std::nullopt);
                if (type.is_void()) {
                    report(Diagnostic::error(Code::InvalidReturn, i18n::tr("`void` の値は返せない"))
                               .primary(stmt.value()->span()));
                    type = TypeKind::Error;
                }
                consume(stmt.value(), type);
                ctx.return_declared = stmt.value()->span();
            }
            ctx.return_type = type;
            flow_ = FlowState::unreachable();
            return;
        }
        const Type ret = *ctx.return_type;
        if (stmt.value() == nullptr) {
            if (!ret.is_void() && !ret.is_error()) {
                auto d =
                    Diagnostic::error(Code::InvalidReturn, i18n::tr("`return` に値がない"))
                        .primary(stmt.span(), i18n::format("{} の値を返す必要がある", quoted(ret)));
                if (ctx.return_declared) {
                    d.secondary(*ctx.return_declared, i18n::tr("戻り値の型はここで決まった"));
                }
                report(std::move(d));
            }
        } else if (ret.is_void()) {
            check_expr(stmt.value(), std::nullopt);
            report(Diagnostic::error(Code::InvalidReturn,
                                     i18n::tr("戻り値が `void` のラムダで値を返している"))
                       .primary(stmt.value()->span(), i18n::tr("この値は返せない")));
        } else {
            const Type value = check_expr(stmt.value(), ret);
            require_type(stmt.value(), value, ret, ctx.return_declared);
        }
        flow_ = FlowState::unreachable();
    }

    void check_jump(const ast::Stmt& stmt) {
        const bool is_break = stmt.kind() == ast::StmtKind::Break;
        if (loops_.empty() && defer_depth_ > 0) {
            report(Diagnostic::error(Code::InvalidDefer,
                                     i18n::format("`defer` の中から外のループへ `{}` できない",
                                                  is_break ? "break" : "continue"))
                       .primary(stmt.span())
                       .note(i18n::tr("defer の本体は、スコープを抜ける途中で実行する")));
            return;
        }
        if (loops_.empty()) {
            report(Diagnostic::error(Code::JumpOutsideLoop,
                                     i18n::format("`{}` はループの中でしか使えない",
                                                  is_break ? "break" : "continue"))
                       .primary(stmt.span()));
        } else if (is_break) {
            loops_.back().breaks.add(flow_);
        } else {
            loops_.back().continues.add(flow_);
        }
        flow_ = FlowState::unreachable();
    }

    // -----------------------------------------------------------------------
    // 式
    // -----------------------------------------------------------------------

    // actual が expected と違えば報告する。declared は期待される型を書いたところ（あれば）。
    // 派生 class の値を基底 class の値として使うときの、継承の段数。使えなければ nullopt。
    static std::optional<int> upcast_cost(Type from, Type to) {
        if (from == to) {
            return 0;
        }
        // 同じ宣言でも Box<int> と Box<string> は別の型。基底型には型引数がない。
        if (!from.is_class() || !to.is_class() || !to.args().empty()) {
            return std::nullopt;
        }
        int steps = 0;
        for (const Struct* s = from.as_struct(); s != nullptr; s = s->base()) {
            if (s == to.as_struct()) {
                return steps;
            }
            if (std::ranges::find(s->interfaces(), to.as_struct()) != s->interfaces().end()) {
                return steps + 1;
            }
            ++steps;
        }
        return std::nullopt;
    }

    // struct の値 from を、それが実装した interface の値 to として使える（箱に入れる）なら true。
    static bool needs_box(Type from, Type to) {
        return from.is_struct() && to.is_class() && to.as_struct()->is_interface() &&
               from.as_struct()->implements(*to.as_struct());
    }

    // 箱に入れる変換のコスト（継承の段数より大きくする）。
    static constexpr int kBoxCost = 2;

    // from の値を、暗黙の変換で to の値として使えるなら、そのコスト（オーバーロードを選ぶのに
    // 使う。小さいほど優先）。使える変換は、派生 class → 基底 class と、T → `T?`。
    static std::optional<int> conversion_cost(Type from, Type to) {
        if (const std::optional<int> cost = upcast_cost(from, to)) {
            return cost;
        }
        if (from.is_pointer() && to.is_const_pointer() && !from.is_const_pointer() &&
            from.element() == to.element()) {
            return 1; // `*T` は `*const T` として使える
        }
        if (from.is_function() && to.is_c_function() && from.return_type() == to.return_type() &&
            std::ranges::equal(from.params(), to.params())) {
            return 1; // トップレベルの関数は C の関数ポインタとして使える（record_conversion）
        }
        if (needs_box(from, to)) {
            return kBoxCost;
        }
        if (!to.is_optional()) {
            return std::nullopt;
        }
        if (from.is_optional()) {
            return upcast_cost(from.element(), to.element());
        }
        if (needs_box(from, to.element())) {
            return kBoxCost + kOptionalWrapCost;
        }
        const std::optional<int> cost = upcast_cost(from, to.element());
        return cost ? std::optional<int>{*cost + kOptionalWrapCost} : std::nullopt;
    }

    // actual の式 expr を expected の値として使うための変換（箱に入れる、`T?` に包む）を記録する。
    void record_conversion(const ast::Expr* expr, Type actual, Type expected) {
        if (expected.is_c_function() && actual.is_function()) {
            // C の関数ポインタにできるのは、トップレベルの関数の名前（キャプチャがない）だけ
            const auto* name = ast::dyn_cast<ast::NameExpr>(strip_parens(expr));
            const std::optional<Symbol> symbol =
                name != nullptr ? result_.symbol_of(*name) : std::nullopt;
            const auto* const* fn = symbol ? std::get_if<const Function*>(&*symbol) : nullptr;
            if (fn == nullptr || (*fn)->is_method()) {
                report(
                    Diagnostic::error(
                        Code::TypeMismatch,
                        i18n::format("{} には、トップレベルの関数の名前を書く", quoted(expected)))
                        .primary(expr->span())
                        .note(i18n::tr(
                            "C の関数ポインタは、キャプチャのある関数（ラムダなど）を指せない")));
                return;
            }
            result_.c_callbacks_.insert_or_assign(expr, expected);
            return;
        }
        if (actual.is_optional() || !expected.is_optional()) {
            if (needs_box(actual, expected)) {
                result_.boxes_.insert_or_assign(expr, expected);
            }
            return;
        }
        if (needs_box(actual, expected.element())) {
            result_.boxes_.insert_or_assign(expr, expected.element());
        }
        // T の値は `T?` の値に暗黙に変換する
        result_.optional_wraps_.insert_or_assign(expr, expected);
    }

    // expr（型 actual）を、型 expected の値を受け取る位置に置く。型が違えば報告する。
    // コピーできない値なら、値を移す（consume）。
    void require_type(const ast::Expr* expr, Type actual, Type expected,
                      std::optional<Span> declared) {
        if (actual.is_error() || expected.is_error()) {
            return;
        }
        if (actual == expected) {
            consume(expr, actual);
            return;
        }
        if (conversion_cost(actual, expected)) {
            record_conversion(expr, actual, expected);
            return;
        }
        auto d = Diagnostic::error(Code::TypeMismatch, i18n::tr("型が一致しない"))
                     .primary(expr->span(), i18n::format("{} が必要だが、この式の型は {}",
                                                         quoted(expected), quoted(actual)));
        if (declared) {
            d.secondary(*declared, i18n::format("ここで {} と決めている", quoted(expected)));
        }
        if (actual.is_optional() && actual.element() == expected) {
            d.note(i18n::format("{} の値は `null` のことがある", quoted(actual)));
            d.help(
                i18n::tr("値がないときの値を `x ?? 0` のように書くか、`if (T v = x)` で取り出す"));
        }
        if (actual.is_numeric() && expected.is_numeric()) {
            d.note(i18n::tr("数値型どうしでも暗黙の型変換はしない"));
            d.help(i18n::format("変換するなら `{}(...)` と書く", expected.name()));
        }
        report(std::move(d));
    }

    Type record(const ast::Expr* expr, Type type) {
        result_.expr_types_.insert_or_assign(expr, type);
        return type;
    }

    // expr の型を決めて返す。hint は置かれた場所から期待される型で、整数リテラルの型を決める
    // ためだけに使う（hint と違う型になっても、ここでは報告しない。呼んだ側が require_type する）。
    Type check_expr(const ast::Expr* expr, std::optional<Type> hint) {
        if (expr == nullptr) {
            return TypeKind::Error;
        }
        const std::optional<Type> original_hint = hint;
        // `T?` の型は null の型を決めるために使う。それ以外の式には中の型 T を hint にする
        const std::optional<Type> null_hint = hint && hint->is_optional() ? hint : std::nullopt;
        if (null_hint) {
            hint = null_hint->element();
        }
        // リストの型はリストリテラルの要素の型を決めるために、数値型はリテラルの型を決めるために使う
        // 型を決められなかった（エラーを報告済みの）宣言の型も渡して、エラーを重ねないようにする
        const std::optional<Type> list_hint =
            hint && (hint->is_list() || hint->is_map() || hint->is_set() || hint->is_tuple() ||
                     hint->is_array() || hint->is_error())
                ? hint
                : std::nullopt;
        if (hint && !hint->is_numeric()) {
            hint.reset();
        }
        switch (expr->kind()) {
            case ast::ExprKind::IntegerLiteral:
                return check_integer_literal(*ast::cast<ast::IntegerLiteralExpr>(expr), hint,
                                             false);
            case ast::ExprKind::FloatLiteral:
                return check_float_literal(*ast::cast<ast::FloatLiteralExpr>(expr), hint, false);
            case ast::ExprKind::CharLiteral:
                return record(expr, TypeKind::Char);
            case ast::ExprKind::BoolLiteral:
                return record(expr, TypeKind::Bool);
            case ast::ExprKind::NullLiteral:
                if (null_hint) {
                    return record(expr, *null_hint);
                }
                if (original_hint &&
                    (original_hint->is_pointer() || original_hint->is_c_function())) {
                    return record(expr, *original_hint); // 生ポインタも null になりうる
                }
                if (original_hint && original_hint->is_error()) {
                    return record(expr, TypeKind::Error); // 型のエラーは報告済み
                }
                report(
                    Diagnostic::error(Code::CannotInferType, i18n::tr("`null` の型を決められない"))
                        .primary(expr->span())
                        .note(i18n::tr("`null` は `T?` の値が要る所にだけ書ける"))
                        .help(i18n::tr("`int? x = null;` のように型の決まる所に書く")));
                return record(expr, TypeKind::Error);
            case ast::ExprKind::StringLiteral:
                return record(expr, TypeKind::String);
            case ast::ExprKind::Name:
                return check_name(*ast::cast<ast::NameExpr>(expr));
            case ast::ExprKind::Paren:
                return record(expr, check_expr(ast::cast<ast::ParenExpr>(expr)->inner(),
                                               hint ? hint : list_hint));
            case ast::ExprKind::ListLiteral:
                return check_list_literal(*ast::cast<ast::ListLiteralExpr>(expr), list_hint);
            case ast::ExprKind::MapLiteral:
                return check_map_literal(*ast::cast<ast::MapLiteralExpr>(expr), list_hint);
            case ast::ExprKind::TupleLiteral:
                return check_tuple_literal(*ast::cast<ast::TupleLiteralExpr>(expr), list_hint);
            case ast::ExprKind::Index:
                return check_index(*ast::cast<ast::IndexExpr>(expr));
            case ast::ExprKind::Match:
                return check_match(*ast::cast<ast::MatchExpr>(expr), original_hint, false);
            case ast::ExprKind::Try:
                return check_try(*ast::cast<ast::TryExpr>(expr));
            case ast::ExprKind::Lambda:
                return check_lambda(*ast::cast<ast::LambdaExpr>(expr), original_hint);
            case ast::ExprKind::Unary:
                return check_unary(*ast::cast<ast::UnaryExpr>(expr), hint);
            case ast::ExprKind::Binary:
                return check_binary(*ast::cast<ast::BinaryExpr>(expr), hint);
            case ast::ExprKind::Assign:
                return check_assign(*ast::cast<ast::AssignExpr>(expr));
            case ast::ExprKind::Call:
                return check_call(*ast::cast<ast::CallExpr>(expr), original_hint);
            case ast::ExprKind::Member:
                return check_member(*ast::cast<ast::MemberExpr>(expr));
            case ast::ExprKind::This:
                return check_this(*ast::cast<ast::ThisExpr>(expr));
            case ast::ExprKind::Super:
                report(
                    Diagnostic::error(Code::UnsupportedFeature,
                                      i18n::tr("`super` は `super(...);` の形でだけ使える"))
                        .primary(expr->span())
                        .note(i18n::tr(
                            "派生 class のコンストラクタの最初の文で、基底 class を初期化する")));
                return record(expr, TypeKind::Error);
            case ast::ExprKind::StructLiteral:
                return check_struct_literal(*ast::cast<ast::StructLiteralExpr>(expr),
                                            original_hint);
            case ast::ExprKind::InterpolatedString:
                return check_interpolated_string(*ast::cast<ast::InterpolatedStringExpr>(expr));
            case ast::ExprKind::Ref: {
                // ref 引数でないところの `ref x`（ref 引数に渡すものは check_arg で調べる）
                const auto* ref = ast::cast<ast::RefExpr>(expr);
                report(Diagnostic::error(Code::InvalidRefArgument,
                                         i18n::tr("`ref` を付けられるのは ref 引数に渡す値だけ"))
                           .primary(ref->span(), i18n::tr("この引数は ref 引数ではない"))
                           .help(i18n::tr("`ref` を外す")));
                check_expr(ref->inner(), std::nullopt);
                return record(expr, TypeKind::Error);
            }
            case ast::ExprKind::Error:
                return record(expr, TypeKind::Error);
        }
        return record(expr, TypeKind::Error);
    }

    // 整数リテラルの型（サフィックス → 期待される型 → i32 の順に決める）。期待される型が
    // 浮動小数なら、その浮動小数型になる（`f64 x = 1;` はよい）。
    static Type integer_literal_type(const ast::IntegerLiteralExpr& lit, std::optional<Type> hint) {
        return type_of_suffix(lit.suffix()).value_or(hint.value_or(TypeKind::I32));
    }

    // 浮動小数リテラルの型（サフィックス → 期待される浮動小数型 → f64 の順に決める）。
    static Type float_literal_type(const ast::FloatLiteralExpr& lit, std::optional<Type> hint) {
        if (const std::optional<Type> suffix = type_of_suffix(lit.suffix())) {
            return *suffix;
        }
        return hint && hint->is_float() ? *hint : Type{TypeKind::F64};
    }

    // negated は、単項の `-` の直下のリテラルかどうか（範囲の検査には影響しない）。
    Type check_float_literal(const ast::FloatLiteralExpr& lit, std::optional<Type> hint,
                             bool negated) {
        const Type type = float_literal_type(lit, hint);
        if (!float_fits(lit.value(), type)) {
            report(Diagnostic::error(
                       Code::FloatOutOfRange,
                       i18n::format("浮動小数リテラルの値が {} の範囲に収まらない", quoted(type)))
                       .primary(lit.span(),
                                i18n::format("{}{} は {} で表せない（無限大になる）",
                                             negated ? "-" : "", lit.value(), quoted(type))));
        }
        return record(&lit, type);
    }

    // negated なら、単項の `-` の直下のリテラルとして負の値で範囲を検査する。
    Type check_integer_literal(const ast::IntegerLiteralExpr& lit, std::optional<Type> hint,
                               bool negated) {
        const Type type = integer_literal_type(lit, hint);
        if (type.is_float()) {
            // 整数リテラルの値（u64 に収まる）は、f32 / f64 では必ず有限の値になる
            return record(&lit, type);
        }
        if (!integer_fits(lit.value(), negated, type)) {
            auto d =
                Diagnostic::error(
                    Code::IntegerOutOfRange,
                    i18n::format("整数リテラルの値が {} の範囲に収まらない", quoted(type)))
                    .primary(lit.span(), i18n::format("{}{} は {} に入らない", negated ? "-" : "",
                                                      lit.value(), quoted(type)));
            if (lit.suffix() == lexer::NumericSuffix::None && !hint) {
                d.help(i18n::tr("型を決める場所がなければ `i32` になる。`10i64` "
                                "のようにサフィックスで型を書ける"));
            }
            report(std::move(d));
        }
        return record(&lit, type);
    }

    Type check_name(const ast::NameExpr& expr) {
        if (!expr.type_args().empty()) {
            // 型名からの static アクセスは resolve_member で解決する。変数には型引数を書けない。
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`{}` は型引数を取らない", expr.name().name))
                       .primary(expr.span()));
            return record(&expr, TypeKind::Error);
        }
        const Entry* entry = lookup(expr.name());
        if (entry == nullptr) {
            report_undefined(expr);
            return record(&expr, TypeKind::Error);
        }
        result_.symbols_.insert_or_assign(&expr, entry->symbol);
        if (const auto* const* var = std::get_if<const Variable*>(&entry->symbol)) {
            check_read(expr, **var);
            check_not_moved(expr, **var);
            note_variable_use(expr, **var);
            if ((*var)->is_non_escaping()) {
                check_non_escaping_use(expr, **var);
            }
            return record(&expr, (*var)->type());
        }
        if (const auto* const* field = std::get_if<const Field*>(&entry->symbol)) {
            if (!check_implicit_this(expr.name(), i18n::format("フィールド `{}`", expr.name().name),
                                     **field)) {
                return record(&expr, TypeKind::Error);
            }
            check_field_read(expr.span(), **field);
            return record(&expr, (*field)->type());
        }
        if (const auto* const* en = std::get_if<const Enum*>(&entry->symbol)) {
            const std::string_view first =
                (*en)->cases().empty() ? std::string_view{"Case"} : (*en)->cases().front()->name();
            report(Diagnostic::error(Code::TypeAsValue,
                                     i18n::format("型 `{}` は値として使えない", (*en)->name()))
                       .primary(expr.span(), i18n::tr("型を値として使っている"))
                       .help(i18n::format("ケースは `{}.{}` のように書く", (*en)->name(), first)));
            return record(&expr, TypeKind::Error);
        }
        if (const auto* const* st = std::get_if<const Struct*>(&entry->symbol)) {
            report(Diagnostic::error(Code::TypeAsValue,
                                     i18n::format("型 `{}` は値として使えない", (*st)->name()))
                       .primary(expr.span(), i18n::tr("型を値として使っている"))
                       .help((*st)->is_class()
                                 ? i18n::format("値を作るなら `{}(...)` と書く", (*st)->name())
                                 : i18n::format("値を作るなら `{}{{...}}` と書く", (*st)->name())));
            return record(&expr, TypeKind::Error);
        }
        if (const auto* const* fn = std::get_if<const Function*>(&entry->symbol)) {
            if ((*fn)->decl().is_constant()) {
                return record(&expr, (*fn)->return_type()); // `extern cpp` の定数
            }
            if (const std::optional<Type> type = function_value_type(**fn)) {
                return record(&expr, *type);
            }
        }
        report(
            Diagnostic::error(Code::FunctionAsValue,
                              i18n::format("関数 `{}` は値として使えない", expr.name().name))
                .primary(expr.span(), i18n::tr("関数を値として使っている"))
                .help(i18n::format("呼び出すなら `{}(...)` と書く", expr.name().name))
                .note(i18n::tr("値として使えるのは、オーバーロードしていない、ジェネリックでない "
                               "トップレベルの関数（ref 引数のないもの）だけ")));
        return record(&expr, TypeKind::Error);
    }

    // 関数 fn を値として使うときの型（`fn(int) -> int`）。値として使えなければ nullopt。
    std::optional<Type> function_value_type(const Function& fn) {
        if (fn.is_method() || fn.is_generic() || overloads_of(fn).size() != 1 ||
            fn.return_type().is_error() || requires_unsafe(fn)) {
            return std::nullopt;
        }
        std::vector<Type> params;
        for (const Variable* param : fn.params()) {
            if (param->is_ref() || param->is_const_ref() || param->type().is_error()) {
                return std::nullopt;
            }
            params.push_back(param->type());
        }
        return result_.function_type(params, fn.return_type());
    }

    // 外側の変数 var を、検査中のラムダの中で使った。そのラムダ（と、その外側のラムダ）の
    // キャプチャとして記録する。
    //
    // コピーできない値の変数は、所有権をラムダに移してキャプチャする（ラムダを作ったところで
    // 移す。move_into_lambda）。ラムダの中のラムダが、外側のラムダの外の変数をキャプチャする
    // 場合はまだできない。
    void note_variable_use(const ast::NameExpr& expr, const Variable& var) {
        // var をキャプチャするラムダ（内側から順）
        std::vector<LambdaContext*> chain;
        for (LambdaContext& ctx : lambda_stack_ | std::views::reverse) {
            if (&var.owner() != function_ || var.index() >= ctx.first_var) {
                break;
            }
            chain.push_back(&ctx);
        }
        const bool copyable = Analysis::is_copyable(var.type());
        bool first = false;
        for (const LambdaContext* ctx : chain) {
            auto& captures = ctx->info->captures;
            if (std::ranges::any_of(captures, [&](const auto& c) { return c.var == &var; })) {
                continue;
            }
            first = true;
            captures.push_back({.var = &var, .by_ref = false, .owns = !copyable});
        }
        if (copyable || !first) {
            return;
        }
        if (chain.size() > 1) {
            report(
                Diagnostic::error(Code::NotCopyable,
                                  i18n::format("{} の値はコピーできないので、ラムダの中のラムダには"
                                               "キャプチャできない（今のところ）",
                                               quoted(var.type())))
                    .primary(expr.span())
                    .note(i18n::tr("外側のラムダがキャプチャした値は、ラムダを呼ぶたびに使うので"
                                   "移せない")));
            return;
        }
        chain.front()->owned_captures.push_back({.var = &var, .at = expr.span()});
    }

    // escaping でない関数型の引数 var を使った。呼ぶか、escaping でない関数型の引数に渡すこと
    // しかできない。ラムダの中で使えば、そのラムダも関数の外に持ち出せなくなる。
    void check_non_escaping_use(const ast::NameExpr& expr, const Variable& var) {
        for (LambdaContext& ctx : lambda_stack_ | std::views::reverse) {
            if (var.index() >= ctx.first_var) {
                break;
            }
            if (!ctx.scoped_reason) {
                ctx.scoped_reason =
                    i18n::format("escaping でない引数 `{}` を使っている", var.name().name);
                ctx.scoped_at = expr.span();
            }
        }
        if (&expr == scoped_ok_) {
            return;
        }
        report(Diagnostic::error(Code::EscapingValue,
                                 i18n::format("escaping でない引数 `{}` は、呼ぶか、escaping でない"
                                              "関数型の引数に渡すことしかできない",
                                              var.name().name))
                   .primary(expr.span(), i18n::tr("関数の外に持ち出しうる"))
                   .secondary(var.name().span, i18n::tr("ここで引数として宣言している"))
                   .note(i18n::tr(
                       "関数型の引数は、関数の中でだけ使うものとみなす（ref でキャプチャした"
                       "ラムダを渡せるように）"))
                   .help(i18n::format("フィールドに入れる・返すなど関数の外に持ち出すなら、"
                                      "`escaping fn(...) {}` と書く",
                                      var.name().name)));
    }

    // 検査中のラムダの中で自身（this）を使った。
    void note_this_use() {
        for (const LambdaContext& ctx : lambda_stack_) {
            ctx.info->captures_this = true;
        }
    }

    // メソッドの中で名前だけで書いたフィールド（`this.x` の意味）を使えるか。static フィールドは
    // いつでも使える。インスタンスのフィールドは、static でないメソッドの中でだけ使える。
    bool check_implicit_this(const ast::Identifier& name, std::string_view what,
                             const Field& field) {
        if (field.is_static()) {
            return true;
        }
        if (function_ != nullptr && function_->has_this()) {
            note_this_use();
            return true;
        }
        report(Diagnostic::error(Code::ThisOutsideMethod,
                                 i18n::format("static メソッドの中では{} を使えない", what))
                   .primary(name.span, i18n::tr("`this` がないところで使っている"))
                   .note(i18n::tr("static メソッドは値に対してではなく、型に対して呼ぶ")));
        return false;
    }

    Type check_this(const ast::ThisExpr& expr) {
        if (function_ != nullptr && function_->has_this()) {
            note_this_use();
            return record(&expr, function_->owner()->type());
        }
        report(Diagnostic::error(Code::ThisOutsideMethod,
                                 function_ != nullptr && function_->is_method()
                                     ? i18n::tr("static メソッドの中では `this` を使えない")
                                     : i18n::tr("`this` はメソッドの中でしか使えない"))
                   .primary(expr.span()));
        return record(&expr, TypeKind::Error);
    }

    // メンバの参照を解決する。解決できなければ報告して nullopt。
    // via_type は `Vec2.zero` のように型の名前から static メンバを参照したかどうか。
    struct ResolvedMember {
        Member member;
        bool via_type = false;
        // 組み込みの型のメンバなら、そのメンバ（member は使わない）。
        std::optional<BuiltinMember> builtin;
        // 組み込みの型のメンバのとき、左辺の型。
        Type object = TypeKind::Error;
        // struct / class のメンバのとき、左辺の型（`a?.b` なら a の中の型）。型から使う static
        // メンバでは TypeKind::Error。
        Type receiver = TypeKind::Error;
        // 標準ライブラリのメソッド（`s.trim`）なら、その名前の最初の行。object が受け手の型。
        const NativeFunction* native = nullptr;
    };

    // 組み込みの型のメンバの性質。
    struct BuiltinMemberInfo {
        BuiltinMember member;
        TypeKind object;
        std::string_view name;
        // メソッドなら true（false なら値として読むメンバ）。
        bool is_method;
        // 自身を書き換えるメソッドなら true。
        bool mutates;
    };

    static constexpr std::array kBuiltinMembers{
        BuiltinMemberInfo{
            .member = BuiltinMember::StringLen,
            .object = TypeKind::String,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::StringChars,
            .object = TypeKind::String,
            .name = "chars",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::StringSplit,
            .object = TypeKind::String,
            .name = "split",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::StringContains,
            .object = TypeKind::String,
            .name = "contains",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListLen,
            .object = TypeKind::List,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListCapacity,
            .object = TypeKind::List,
            .name = "capacity",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListPush,
            .object = TypeKind::List,
            .name = "push",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListPop,
            .object = TypeKind::List,
            .name = "pop",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::WithSlice,
            .object = TypeKind::List,
            .name = "with_slice",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::WithSpan,
            .object = TypeKind::List,
            .name = "with_span",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::WithSlice,
            .object = TypeKind::Array,
            .name = "with_slice",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::WithSpan,
            .object = TypeKind::Array,
            .name = "with_span",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListLen,
            .object = TypeKind::Slice,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListLen,
            .object = TypeKind::SpanView,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListReserve,
            .object = TypeKind::List,
            .name = "reserve",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListSetAllocator,
            .object = TypeKind::List,
            .name = "set_allocator",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListClear,
            .object = TypeKind::List,
            .name = "clear",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListClearKeepCapacity,
            .object = TypeKind::List,
            .name = "clear_keep_capacity",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListContains,
            .object = TypeKind::List,
            .name = "contains",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListMap,
            .object = TypeKind::List,
            .name = "map",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListFilter,
            .object = TypeKind::List,
            .name = "filter",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListReduce,
            .object = TypeKind::List,
            .name = "reduce",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListSort,
            .object = TypeKind::List,
            .name = "sort",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListFind,
            .object = TypeKind::List,
            .name = "find",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAny,
            .object = TypeKind::List,
            .name = "any",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAll,
            .object = TypeKind::List,
            .name = "all",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListZip,
            .object = TypeKind::List,
            .name = "zip",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListEnumerate,
            .object = TypeKind::List,
            .name = "enumerate",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListForEach,
            .object = TypeKind::List,
            .name = "for_each",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapLen,
            .object = TypeKind::Map,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapGet,
            .object = TypeKind::Map,
            .name = "get",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapContains,
            .object = TypeKind::Map,
            .name = "contains",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapRemove,
            .object = TypeKind::Map,
            .name = "remove",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapClear,
            .object = TypeKind::Map,
            .name = "clear",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapKeys,
            .object = TypeKind::Map,
            .name = "keys",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MapValues,
            .object = TypeKind::Map,
            .name = "values",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetLen,
            .object = TypeKind::Set,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetContains,
            .object = TypeKind::Set,
            .name = "contains",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetInsert,
            .object = TypeKind::Set,
            .name = "insert",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetRemove,
            .object = TypeKind::Set,
            .name = "remove",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetClear,
            .object = TypeKind::Set,
            .name = "clear",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::SetItems,
            .object = TypeKind::Set,
            .name = "items",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultIsOk,
            .object = TypeKind::Result,
            .name = "is_ok",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultIsErr,
            .object = TypeKind::Result,
            .name = "is_err",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultUnwrap,
            .object = TypeKind::Result,
            .name = "unwrap",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultUnwrapErr,
            .object = TypeKind::Result,
            .name = "unwrap_err",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultExpect,
            .object = TypeKind::Result,
            .name = "expect",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ResultUnwrapOr,
            .object = TypeKind::Result,
            .name = "unwrap_or",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::OptionalUnwrap,
            .object = TypeKind::Optional,
            .name = "unwrap",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAsPtr,
            .object = TypeKind::List,
            .name = "as_ptr",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAsMutPtr,
            .object = TypeKind::List,
            .name = "as_mut_ptr",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAsPtr,
            .object = TypeKind::Array,
            .name = "as_ptr",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListAsMutPtr,
            .object = TypeKind::Array,
            .name = "as_mut_ptr",
            .is_method = true,
            .mutates = true,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::PointerReadCString,
            .object = TypeKind::Pointer,
            .name = "read_c_string",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ArrayLen,
            .object = TypeKind::Array,
            .name = "len",
            .is_method = false,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::OptionalExpect,
            .object = TypeKind::Optional,
            .name = "expect",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MutexGet,
            .object = TypeKind::Mutex,
            .name = "get",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MutexSet,
            .object = TypeKind::Mutex,
            .name = "set",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::MutexUpdate,
            .object = TypeKind::Mutex,
            .name = "update",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicLoad,
            .object = TypeKind::Atomic,
            .name = "load",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicStore,
            .object = TypeKind::Atomic,
            .name = "store",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicFetchAdd,
            .object = TypeKind::Atomic,
            .name = "fetch_add",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicFetchSub,
            .object = TypeKind::Atomic,
            .name = "fetch_sub",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicExchange,
            .object = TypeKind::Atomic,
            .name = "exchange",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::AtomicCompareExchange,
            .object = TypeKind::Atomic,
            .name = "compare_exchange",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ChannelSend,
            .object = TypeKind::Channel,
            .name = "send",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ChannelReceive,
            .object = TypeKind::Channel,
            .name = "receive",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ChannelClose,
            .object = TypeKind::Channel,
            .name = "close",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ScopeSpawn,
            .object = TypeKind::ThreadScope,
            .name = "spawn",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::HandleJoin,
            .object = TypeKind::ThreadHandle,
            .name = "join",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ScopeSpawn,
            .object = TypeKind::ThreadScope,
            .name = "async",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::HandleJoin,
            .object = TypeKind::ThreadHandle,
            .name = "await",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::HandleThen,
            .object = TypeKind::ThreadHandle,
            .name = "then",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::HandleReady,
            .object = TypeKind::ThreadHandle,
            .name = "ready",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListParMap,
            .object = TypeKind::List,
            .name = "par_map",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListParFilter,
            .object = TypeKind::List,
            .name = "par_filter",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListParForEach,
            .object = TypeKind::List,
            .name = "par_for_each",
            .is_method = true,
            .mutates = false,
        },
        BuiltinMemberInfo{
            .member = BuiltinMember::ListParReduce,
            .object = TypeKind::List,
            .name = "par_reduce",
            .is_method = true,
            .mutates = false,
        },
    };

    static const BuiltinMemberInfo& builtin_info(BuiltinMember member) {
        for (const BuiltinMemberInfo& info : kBuiltinMembers) {
            if (info.member == member) {
                return info;
            }
        }
        std::abort();
    }

    // コピーできない値のリストでも使える（要素をコピーしない）メンバなら true。
    static bool usable_without_copy(BuiltinMember member) {
        switch (member) {
            case BuiltinMember::ListLen:
            case BuiltinMember::ListCapacity:
            case BuiltinMember::ListPush:
            case BuiltinMember::ListPop:
            case BuiltinMember::ListReserve:
            case BuiltinMember::ListSetAllocator:
            case BuiltinMember::ListClear:
            case BuiltinMember::ListClearKeepCapacity:
                return true;
            default:
                return false;
        }
    }

    // 組み込みの型 object のメンバ name。なければ std::nullopt。
    static std::optional<BuiltinMember> find_builtin_member(Type object, std::string_view name) {
        for (const BuiltinMemberInfo& info : kBuiltinMembers) {
            if (info.object == object.kind() && info.name == name) {
                // `Result<void, E>` には代わりの値がない
                if (info.member == BuiltinMember::ResultUnwrapOr && object.element().is_void()) {
                    return std::nullopt;
                }
                // read_c_string は 1 バイトの整数を指すポインタだけ
                if (info.member == BuiltinMember::PointerReadCString &&
                    object.element().kind() != TypeKind::U8 &&
                    object.element().kind() != TypeKind::I8) {
                    return std::nullopt;
                }
                // `Atomic<bool>` には足し引きがない
                if ((info.member == BuiltinMember::AtomicFetchAdd ||
                     info.member == BuiltinMember::AtomicFetchSub) &&
                    !object.element().is_integer()) {
                    return std::nullopt;
                }
                return info.member;
            }
        }
        return std::nullopt;
    }

    // 組み込みのメソッドの引数の型。
    std::vector<Type> builtin_params(BuiltinMember member, Type object) {
        switch (member) {
            case BuiltinMember::StringSplit:
            case BuiltinMember::StringContains:
                return {TypeKind::String};
            case BuiltinMember::WithSlice:
            case BuiltinMember::WithSpan: {
                const Type view =
                    result_.view_type(object.element(), member == BuiltinMember::WithSpan);
                return {TypeKind::I32, TypeKind::I32,
                        result_.function_type(std::array{view}, TypeKind::Void)};
            }
            case BuiltinMember::ListReserve:
                return {TypeKind::I32};
            case BuiltinMember::ListSetAllocator:
                return {TypeKind::I32, TypeKind::I32};
            case BuiltinMember::ListPush:
            case BuiltinMember::ListContains:
            case BuiltinMember::SetContains:
            case BuiltinMember::SetInsert:
            case BuiltinMember::SetRemove:
                return {object.element()};
            case BuiltinMember::MapGet:
            case BuiltinMember::MapContains:
            case BuiltinMember::MapRemove:
                return {object.key()};
            case BuiltinMember::StringLen:
            case BuiltinMember::StringChars:
            case BuiltinMember::ListLen:
            case BuiltinMember::ListCapacity:
            case BuiltinMember::ArrayLen:
            case BuiltinMember::ListAsPtr:
            case BuiltinMember::ListAsMutPtr:
            case BuiltinMember::PointerReadCString:
            case BuiltinMember::ListPop:
            case BuiltinMember::ListClear:
            case BuiltinMember::ListClearKeepCapacity:
            case BuiltinMember::MapLen:
            case BuiltinMember::MapClear:
            case BuiltinMember::MapKeys:
            case BuiltinMember::MapValues:
            case BuiltinMember::SetLen:
            case BuiltinMember::SetClear:
            case BuiltinMember::SetItems:
            case BuiltinMember::ResultIsOk:
            case BuiltinMember::ResultIsErr:
            case BuiltinMember::ResultUnwrap:
            case BuiltinMember::ResultUnwrapErr:
            case BuiltinMember::OptionalUnwrap:
                return {};
            case BuiltinMember::ResultExpect:
            case BuiltinMember::OptionalExpect:
                return {TypeKind::String};
            case BuiltinMember::ResultUnwrapOr:
                return {object.element()};
            case BuiltinMember::ListMap:
            case BuiltinMember::ListFilter:
            case BuiltinMember::ListReduce:
            case BuiltinMember::ListSort:
            case BuiltinMember::ListFind:
            case BuiltinMember::ListAny:
            case BuiltinMember::ListAll:
            case BuiltinMember::ListZip:
            case BuiltinMember::ListEnumerate:
            case BuiltinMember::ListForEach:
            case BuiltinMember::MutexUpdate:
            case BuiltinMember::HandleThen:
            case BuiltinMember::ScopeSpawn:
            case BuiltinMember::ListParMap:
            case BuiltinMember::ListParFilter:
            case BuiltinMember::ListParForEach:
            case BuiltinMember::ListParReduce:
                return {}; // check_list_function_call で検査する
            case BuiltinMember::MutexGet:
            case BuiltinMember::AtomicLoad:
            case BuiltinMember::ChannelReceive:
            case BuiltinMember::ChannelClose:
            case BuiltinMember::HandleJoin:
            case BuiltinMember::HandleReady:
                return {};
            case BuiltinMember::MutexSet:
            case BuiltinMember::AtomicStore:
            case BuiltinMember::AtomicFetchAdd:
            case BuiltinMember::AtomicFetchSub:
            case BuiltinMember::AtomicExchange:
            case BuiltinMember::ChannelSend:
                return {object.element()};
            case BuiltinMember::AtomicCompareExchange:
                return {object.element(), object.element()};
        }
        return {};
    }

    // 組み込みのメンバを読んだとき・メソッドを呼んだときの型。
    Type builtin_member_type(BuiltinMember member, Type object) const {
        switch (member) {
            case BuiltinMember::ListAsPtr:
                return result_.pointer_type(object.element(), true);
            case BuiltinMember::ListAsMutPtr:
                return result_.pointer_type(object.element(), false);
            case BuiltinMember::PointerReadCString:
                return TypeKind::String;
            case BuiltinMember::StringLen:
            case BuiltinMember::ListLen:
            case BuiltinMember::ListCapacity:
            case BuiltinMember::ArrayLen:
            case BuiltinMember::MapLen:
            case BuiltinMember::SetLen:
                return TypeKind::I32;
            case BuiltinMember::StringSplit:
                return result_.list_type(TypeKind::String);
            case BuiltinMember::StringChars:
                return result_.list_type(TypeKind::Char);
            case BuiltinMember::WithSlice:
            case BuiltinMember::WithSpan:
            case BuiltinMember::ListReserve:
            case BuiltinMember::ListSetAllocator:
            case BuiltinMember::StringContains:
            case BuiltinMember::ListContains:
            case BuiltinMember::MapContains:
            case BuiltinMember::MapRemove:
            case BuiltinMember::SetContains:
            case BuiltinMember::SetInsert:
            case BuiltinMember::SetRemove:
                return TypeKind::Bool;
            case BuiltinMember::ListPush:
            case BuiltinMember::ListClear:
            case BuiltinMember::ListClearKeepCapacity:
            case BuiltinMember::MapClear:
            case BuiltinMember::SetClear:
                return TypeKind::Void;
            case BuiltinMember::ListPop:
                return object.element();
            case BuiltinMember::MapGet:
                return result_.optional_type(object.element());
            case BuiltinMember::MapKeys:
                return result_.list_type(object.key());
            case BuiltinMember::MapValues:
            case BuiltinMember::SetItems:
                return result_.list_type(object.element());
            case BuiltinMember::ResultIsOk:
            case BuiltinMember::ResultIsErr:
                return TypeKind::Bool;
            case BuiltinMember::ResultUnwrap:
            case BuiltinMember::ResultExpect:
            case BuiltinMember::ResultUnwrapOr:
            case BuiltinMember::OptionalUnwrap:
            case BuiltinMember::OptionalExpect:
                return object.element();
            case BuiltinMember::ResultUnwrapErr:
                return object.key();
            case BuiltinMember::ListMap:
            case BuiltinMember::ListFilter:
            case BuiltinMember::ListReduce:
            case BuiltinMember::ListSort:
            case BuiltinMember::ListFind:
            case BuiltinMember::ListAny:
            case BuiltinMember::ListAll:
            case BuiltinMember::ListZip:
            case BuiltinMember::ListEnumerate:
            case BuiltinMember::ListForEach:
            case BuiltinMember::MutexUpdate:
            case BuiltinMember::HandleThen:
            case BuiltinMember::ScopeSpawn:
            case BuiltinMember::ListParMap:
            case BuiltinMember::ListParFilter:
            case BuiltinMember::ListParForEach:
            case BuiltinMember::ListParReduce:
                return TypeKind::Error; // 引数で決まる（check_list_function_call）
            case BuiltinMember::MutexGet:
            case BuiltinMember::AtomicLoad:
            case BuiltinMember::AtomicFetchAdd:
            case BuiltinMember::AtomicFetchSub:
            case BuiltinMember::AtomicExchange:
            case BuiltinMember::HandleJoin:
                return object.element();
            case BuiltinMember::MutexSet:
            case BuiltinMember::AtomicStore:
            case BuiltinMember::ChannelSend:
            case BuiltinMember::ChannelClose:
                return TypeKind::Void;
            case BuiltinMember::AtomicCompareExchange:
            case BuiltinMember::HandleReady:
                return TypeKind::Bool;
            case BuiltinMember::ChannelReceive:
                return result_.optional_type(object.element());
        }
        return TypeKind::Error;
    }

    // == で比べられる型（List の contains、制約 `Equatable`）。
    static bool is_equatable(Type type) {
        if (type.is_param()) {
            return type.node()->equatable;
        }
        if (type.is_struct()) {
            return binary_operator(type, ast::BinaryOp::Eq) != nullptr;
        }
        return type.is_numeric() || type.is_bool() || type.is_char() || type.is_string() ||
               is_simple_enum(type);
    }

    // < などで比べられる型（制約 `Comparable`）。struct は `operator<` と `operator==` を
    // 定義していること。
    static bool is_comparable(Type type) {
        if (type.is_param()) {
            return type.node()->comparable;
        }
        if (type.is_struct()) {
            return binary_operator(type, ast::BinaryOp::Lt) != nullptr &&
                   binary_operator(type, ast::BinaryOp::Eq) != nullptr;
        }
        return type.is_numeric() || type.is_char() || type.is_string();
    }

    std::optional<ResolvedMember> resolve_member(const ast::MemberExpr& expr) {
        const ast::Identifier& name = expr.member();
        // `Vec2.zero`: 左辺が struct の名前なら static メンバ
        const auto* type_name = expr.is_optional()
                                    ? nullptr
                                    : ast::dyn_cast<ast::NameExpr>(strip_parens(expr.object()));
        if (type_name != nullptr) {
            const Entry* entry = lookup(type_name->name());
            if (entry != nullptr) {
                if (const auto* const* st = std::get_if<const Struct*>(&entry->symbol)) {
                    result_.symbols_.insert_or_assign(type_name, entry->symbol);
                    Type receiver = (*st)->type();
                    if ((*st)->is_generic() || !type_name->type_args().empty()) {
                        std::vector<Type> args;
                        for (const ast::TypeExpr* arg : type_name->type_args()) {
                            args.push_back(resolve_type(arg));
                        }
                        receiver =
                            instance_of(**st, args, type_name->span(), type_name->type_args());
                        if (receiver.is_error()) {
                            return std::nullopt;
                        }
                    }
                    record(expr.object(), receiver);
                    if (name.name.empty()) {
                        return std::nullopt;
                    }
                    const std::optional<Member> member = (*st)->find_member(name.name);
                    if (!member) {
                        report_no_member(expr, (*st)->type());
                        return std::nullopt;
                    }
                    if (!member_is_static(*member)) {
                        report(
                            Diagnostic::error(
                                Code::StaticMemberMismatch,
                                i18n::format("`{}` は static メンバではないので、型からは使えない",
                                             name.name))
                                .primary(name.span)
                                .help(i18n::format("`{}` の値に対して `値.{}` と書く",
                                                   (*st)->name(), name.name)));
                        return std::nullopt;
                    }
                    if (!check_member_access(*member, name.span)) {
                        return std::nullopt;
                    }
                    result_.members_.insert_or_assign(&expr, *member);
                    return ResolvedMember{
                        .member = *member,
                        .via_type = true,
                        .builtin = std::nullopt,
                        .object = TypeKind::Error,
                        .receiver = receiver,
                    };
                }
            }
        }

        Type object = check_expr(expr.object(), std::nullopt);
        if (object.is_error() || name.name.empty()) {
            return std::nullopt;
        }
        if (expr.is_optional()) {
            // `a?.b`: a の中の値のメンバ
            if (!object.is_optional()) {
                report(
                    Diagnostic::error(Code::InvalidOperandType,
                                      i18n::tr("`?.` は `T?` の値にだけ使える"))
                        .primary(expr.object()->span(),
                                 i18n::format("この式の型は {}", quoted(object)))
                        .help(object.is_result()
                                  ? i18n::tr(
                                        "Ok の値のメンバは、`?` で取り出してから `(x?).m` と書く")
                                  : i18n::tr("null にならない値には `.` を使う")));
                return std::nullopt;
            }
            object = object.element();
        }
        if (object.is_param()) {
            return resolve_param_member(expr, object);
        }
        const Struct* st = object.as_struct();
        if (const std::optional<BuiltinMember> builtin = find_builtin_member(object, name.name)) {
            if (object.is_list() && !Analysis::is_copyable(object.element()) &&
                !usable_without_copy(*builtin)) {
                report(Diagnostic::error(
                           Code::NotCopyable,
                           i18n::format("コピーできない値のリスト {} では、`{}` は使えない"
                                        "（今のところ）",
                                        quoted(object), name.name))
                           .primary(name.span)
                           .note(i18n::tr(
                               "使えるのは `len` / `push` / `pop` / `clear` と、添字での読み書き"))
                           .help(i18n::tr(
                               "要素は `xs[i].f` のように添字で読むか、`pop()` で取り出す")));
                return std::nullopt;
            }
            result_.builtin_members_.insert_or_assign(&expr, *builtin);
            return ResolvedMember{
                .member = {},
                .via_type = false,
                .builtin = builtin,
                .object = object,
                .receiver = TypeKind::Error,
            };
        }
        if (const NativeFunction* native = find_native_method(object, name.name)) {
            return ResolvedMember{
                .member = {},
                .via_type = false,
                .builtin = std::nullopt,
                .object = object,
                .receiver = TypeKind::Error,
                .native = native,
            };
        }
        if (st == nullptr) {
            report(Diagnostic::error(Code::NoSuchMember, i18n::format("{} にはメンバ `{}` がない",
                                                                      quoted(object), name.name))
                       .primary(name.span)
                       .secondary(expr.object()->span(),
                                  i18n::format("この式の型は {}", quoted(object))));
            return std::nullopt;
        }
        const std::optional<Member> member = st->find_member(name.name);
        if (!member) {
            report_no_member(expr, object);
            return std::nullopt;
        }
        if (member_is_static(*member)) {
            report(Diagnostic::error(
                       Code::StaticMemberMismatch,
                       i18n::format("`{}` は static メンバなので、型の名前から使う", name.name))
                       .primary(name.span)
                       .help(i18n::format("`{}.{}` と書く", object.name(), name.name)));
            return std::nullopt;
        }
        if (!check_member_access(*member, name.span)) {
            return std::nullopt;
        }
        result_.members_.insert_or_assign(&expr, *member);
        return ResolvedMember{
            .member = *member,
            .via_type = false,
            .builtin = std::nullopt,
            .object = TypeKind::Error,
            .receiver = object,
        };
    }

    // 型引数の値のメンバ。制約の interface のメソッドだけを使える（静的に呼ぶ）。
    std::optional<ResolvedMember> resolve_param_member(const ast::MemberExpr& expr, Type object) {
        const ast::Identifier& name = expr.member();
        std::optional<Member> found;
        const Struct* found_in = nullptr;
        for (const Struct* iface : object.node()->constraints) {
            const std::optional<Member> member = iface->find_member(name.name);
            if (!member) {
                continue;
            }
            if (found) {
                report(Diagnostic::error(Code::AmbiguousCall,
                                         i18n::format("メソッド `{}` は制約の interface `{}` と "
                                                      "`{}` の両方にある",
                                                      name.name, found_in->name(), iface->name()))
                           .primary(name.span));
                return std::nullopt;
            }
            found = member;
            found_in = iface;
        }
        if (!found) {
            auto d = Diagnostic::error(
                Code::NoSuchMember,
                i18n::format("型引数 {} の値にはメンバ `{}` がない", quoted(object), name.name));
            d.primary(name.span).note(
                i18n::tr("型引数の値のメソッドは、制約に書いた interface のものだけを呼べる"));
            report(std::move(d));
            return std::nullopt;
        }
        result_.members_.insert_or_assign(&expr, *found);
        return ResolvedMember{
            .member = *found,
            .via_type = false,
            .builtin = std::nullopt,
            .object = TypeKind::Error,
            .receiver = object,
        };
    }

    // `Color.Red` のように、左辺が enum の名前なら、その enum（名前の指すものも記録する）。
    const Enum* enum_of_type_name(const ast::MemberExpr& expr) {
        const auto* name = ast::dyn_cast<ast::NameExpr>(strip_parens(expr.object()));
        if (name == nullptr || expr.is_optional() || !name->type_args().empty()) {
            return nullptr;
        }
        const Entry* entry = lookup(name->name());
        const auto* const* en =
            entry != nullptr ? std::get_if<const Enum*>(&entry->symbol) : nullptr;
        if (en == nullptr) {
            return nullptr;
        }
        result_.symbols_.insert_or_assign(name, entry->symbol);
        return *en;
    }

    // `Color.Red` のケース。見つからなければ報告して nullptr。
    const EnumCase* resolve_enum_case(const ast::MemberExpr& expr, const Enum& en) {
        const ast::Identifier& name = expr.member();
        if (name.name.empty()) {
            return nullptr;
        }
        const EnumCase* c = en.find_case(name.name);
        if (c == nullptr) {
            report(
                Diagnostic::error(Code::NoSuchMember, i18n::format("enum `{}` にケース `{}` はない",
                                                                   en.name(), name.name))
                    .primary(name.span, i18n::tr("この名前のケースはない")));
        }
        return c;
    }

    // `Shape.Circle(1.0)`（値を持つケースの値を作る）。
    Type check_enum_construction(const ast::CallExpr& expr, const ast::MemberExpr& callee,
                                 const Enum& en) {
        const EnumCase* c = resolve_enum_case(callee, en);
        if (c == nullptr) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (c->fields().empty()) {
            report(Diagnostic::error(
                       Code::ArgumentCountMismatch,
                       i18n::format("ケース `{}` は値を持たないので、`()` は付けない", c->name()))
                       .primary(expr.span())
                       .help(i18n::format("`{}.{}` と書く", en.name(), c->name())));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (!reject_named_args(expr, c->name()) ||
            !check_arg_count(expr, c->name(), c->fields().size(), c->decl().span)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        std::size_t i = 0;
        for (const ast::Expr* arg : expr.args()) {
            const Type field = c->fields().at(i);
            const Type type = check_expr(arg, field);
            require_type(arg, type, field, c->decl().fields.subspan(i, 1).front().type->span());
            ++i;
        }
        result_.enum_cases_.insert_or_assign(&expr, c);
        return record(&expr, en.type());
    }

    // -----------------------------------------------------------------------
    // match
    // -----------------------------------------------------------------------

    // パターンのリテラルに振る番号（網羅性の検査で、同じリテラルを同じ構築子として扱う）。
    struct LiteralIds {
        std::unordered_map<std::string, int> ids;

        int id(const std::string& key) {
            return ids.try_emplace(key, static_cast<int>(ids.size())).first->second;
        }
    };

    // `match (値) { ... }`。is_stmt なら文として書いた match（値を使わない）。hint は値の
    // 置かれた場所から期待される型で、あればどの腕の値もその型にする。なければ最初の腕の値の型。
    Type check_match(const ast::MatchExpr& expr, std::optional<Type> hint, bool is_stmt) {
        if (!no_match_context_.empty()) {
            report(Diagnostic::error(Code::InvalidMatchArm,
                                     i18n::format("{}には `match` を書けない", no_match_context_))
                       .primary(expr.span())
                       .help(i18n::tr("関数の本体で値を求めて、変数に入れておく")));
            return record(&expr, TypeKind::Error);
        }
        Type subject = check_expr(expr.subject(), std::nullopt);
        if (subject.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType, i18n::tr("`void` の値は照合できない"))
                       .primary(expr.subject()->span()));
            subject = TypeKind::Error;
        }
        const Variable& holder = new_variable(
            Variable::Kind::Local, {.name = "match", .span = expr.subject()->span()}, subject);
        flow_.set_assigned(holder.index(), true);
        const FlowState after_subject = flow_;

        FlowJoin after;
        // hint がなければ、最初の腕の値の型（それより後の腕の値の hint にする）
        std::optional<Type> type;
        if (is_stmt) {
            type = TypeKind::Void;
        }
        std::optional<Span> type_from;
        // 腕の値の式とその型
        std::vector<std::pair<const ast::Expr*, Type>> values;
        const std::array<Type, 1> types{subject};
        std::vector<SpaceRow> rows;
        LiteralIds ids;
        // 誤りのあるパターンがあれば、網羅性は調べない（エラーを重ねない）
        bool pattern_error = subject.is_error();
        for (const ast::MatchArm& arm : expr.arms()) {
            flow_ = after_subject;
            scopes_.emplace_back();
            const std::size_t errors = diagnostics_.error_count();
            SpaceRow row{check_pattern(arm.pattern, subject, ids)};
            if (diagnostics_.error_count() != errors) {
                pattern_error = true;
            } else if (!pattern_error) {
                if (!is_useful(rows, row, types)) {
                    report(Diagnostic::warning(Code::UnreachablePattern,
                                               i18n::tr("この腕には到達しない"))
                               .primary(arm.pattern->span(),
                                        i18n::tr("前の腕がこの値をすべて受け取る"))
                               .help(i18n::tr("腕を消すか、前の腕より上に移す")));
                }
                rows.push_back(std::move(row));
            }
            if (arm.block != nullptr) {
                check_block_stmts(*arm.block);
                if (!is_stmt && flow_.reachable) {
                    const Span end{
                        .file = arm.block->span().file,
                        .begin = arm.block->span().end - std::min(arm.block->span().size(), 1U),
                        .end = arm.block->span().end,
                    };
                    report(
                        Diagnostic::error(Code::InvalidMatchArm,
                                          i18n::tr("値を求める match の腕のブロックが、値を求めずに"
                                                   "終わることがある"))
                            .primary(end, i18n::tr("ここに達する"))
                            .note(i18n::tr("ブロックの腕は値を持たない。`return` / `break` / "
                                           "`continue` で抜ける必要がある"))
                            .help(i18n::tr("値を求めるなら `パターン => 式` と書く")));
                }
            } else if (is_stmt) {
                warn_unused_result(arm.value, check_expr(arm.value, std::nullopt));
            } else {
                const Type value = check_expr(arm.value, hint ? hint : type);
                if (!hint && !type && !value.is_error()) {
                    type = value;
                    type_from = arm.value->span();
                }
                values.emplace_back(arm.value, value);
            }
            scopes_.pop_back();
            after.add(flow_);
        }
        flow_ = after.state;

        // hint があるとき、どの腕の値も同じ型ならその型、そうでなければ hint の型にする
        // （`int? x = match ... { A => null, B => 1 }` は `int?`、`opt ?? match ...` は中の型）
        if (hint && !is_stmt) {
            std::optional<Type> common;
            bool same = true;
            for (const auto& [value, value_type] : values) {
                if (value_type.is_error()) {
                    continue;
                }
                if (!common) {
                    common = value_type;
                } else if (*common != value_type) {
                    same = false;
                }
            }
            type = same && common ? *common : *hint;
        }
        if (type && !is_stmt) {
            for (const auto& [value, value_type] : values) {
                require_type(value, value_type, *type, type_from);
            }
        }

        if (!pattern_error) {
            if (const std::optional<SpaceRow> missing = missing_space(rows, types)) {
                const std::string example = space_text(missing->front(), subject);
                report(
                    Diagnostic::error(Code::NonExhaustiveMatch,
                                      i18n::format("match が `{}` の場合を網羅していない", example))
                        .primary(expr.subject()->span(),
                                 i18n::format("値が `{}` のときに当てはまる腕がない", example))
                        .help(example == "_"
                                  ? i18n::tr("残りの場合を受け取る `_ => ...` の腕を加える")
                                  : i18n::tr("その場合の腕を書くか、`_ => ...` の腕を加える")));
            }
        }

        // どの腕も値を求めずに抜けるときは void にする
        const Type result_type = type.value_or(TypeKind::Void);
        const Variable* result = nullptr;
        if (!result_type.is_void() && !result_type.is_error()) {
            const Variable& var = new_variable(Variable::Kind::Local,
                                               {.name = "match", .span = expr.span()}, result_type);
            flow_.set_assigned(var.index(), true);
            result = &var;
        }
        result_.matches_.insert_or_assign(&expr,
                                          Analysis::Match{.holder = &holder, .result = result});
        return record(&expr, result_type);
    }

    // `x?`。x が Result なら、Err のときにその Err を関数から返す（関数の戻り値は同じエラーの
    // 型の Result）。x が `T?` なら、null のときに null を返す（関数の戻り値は `U?`）。
    Type check_try(const ast::TryExpr& expr) {
        if (!no_match_context_.empty() || defer_depth_ > 0) {
            report(Diagnostic::error(Code::InvalidTry,
                                     defer_depth_ > 0
                                         ? std::string{i18n::tr("`defer` の中では `?` を使えない")}
                                         : i18n::format("{}には `?` を書けない", no_match_context_))
                       .primary(expr.span())
                       .note(i18n::tr("`?` は関数から値を返すことがある")));
            check_expr(expr.operand(), std::nullopt);
            return record(&expr, TypeKind::Error);
        }
        const Type operand = check_expr(expr.operand(), std::nullopt);
        if (operand.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        if (!operand.is_result() && !operand.is_optional()) {
            report(Diagnostic::error(Code::InvalidOperandType,
                                     i18n::tr("`?` は `Result<T, E>` か `T?` の値にだけ使える"))
                       .primary(expr.operand()->span(),
                                i18n::format("この式の型は {}", quoted(operand))));
            return record(&expr, TypeKind::Error);
        }
        Type ret = function_->return_type_;
        std::optional<Span> ret_span;
        if (const ast::TypeExpr* ret_expr = function_->decl().return_type()) {
            ret_span = ret_expr->span();
        }
        if (!lambda_stack_.empty()) {
            const LambdaContext& ctx = lambda_stack_.back();
            if (!ctx.return_type) {
                report(Diagnostic::error(
                           Code::InvalidTry,
                           i18n::tr("戻り値の型が決まっていないラムダの中では `?` を使えない"))
                           .primary(expr.span())
                           .help(i18n::tr("ラムダを関数型の決まった所（引数・変数）に置く")));
                return record(&expr, TypeKind::Error);
            }
            ret = *ctx.return_type;
            ret_span = ctx.return_declared;
        }
        if (!ret.is_error()) {
            std::optional<Diagnostic> d;
            if (operand.is_result() && !ret.is_result()) {
                d = Diagnostic::error(Code::InvalidTry,
                                      i18n::tr("戻り値が `Result` でない関数では、"
                                               "`Result` の値に `?` を使えない"))
                        .primary(expr.span(), i18n::tr("Err ならここで関数から返す"))
                        .help(i18n::tr(
                            "戻り値の型を `Result<..., E>` にするか、`match` で Err を扱う"));
            } else if (operand.is_result() && ret.key() != operand.key()) {
                d = Diagnostic::error(Code::InvalidTry,
                                      i18n::format("{} の Err を、戻り値が {} の関数から返せない",
                                                   quoted(operand), quoted(ret)))
                        .primary(expr.span(),
                                 i18n::format("エラーの値の型は {}", quoted(operand.key())))
                        .note(i18n::tr("`?` はエラーの値を変換しない"))
                        .help(
                            i18n::tr("`match` で Err を取り出して、戻り値のエラーの値に変換する"));
            } else if (operand.is_optional() && !ret.is_optional()) {
                d = Diagnostic::error(Code::InvalidTry, i18n::tr("戻り値が `T?` でない関数では、"
                                                                 "`T?` の値に `?` を使えない"))
                        .primary(expr.span(), i18n::tr("null ならここで関数から null を返す"))
                        .help(i18n::tr("戻り値の型を `U?` にするか、`if (T x = opt)` で取り出す"));
            }
            if (d) {
                if (ret_span) {
                    d->secondary(*ret_span, i18n::format("戻り値の型は {}", quoted(ret)));
                }
                report(std::move(*d));
            }
        }
        const Variable& holder =
            new_variable(Variable::Kind::Local, {.name = "try", .span = expr.span()}, operand);
        flow_.set_assigned(holder.index(), true);
        result_.try_holders_.insert_or_assign(&expr, &holder);
        return record(&expr, operand.element());
    }

    // ラムダ `(int x) => x * 2` / `(x) { ... }`。hint は置かれた場所から期待される型で、関数型
    // なら、型を省略した引数の型と戻り値の型をそこから決める（TypeKind::Error の部分は決まって
    // いない）。戻り値の型が決まっていなければ、本体から決める。
    Type check_lambda(const ast::LambdaExpr& expr, std::optional<Type> hint) {
        if (hint && hint->is_optional()) {
            hint = hint->element();
        }
        const std::optional<Type> expected =
            hint && hint->is_function() ? hint : std::optional<Type>{};
        if (!no_match_context_.empty() || function_ == nullptr) {
            report(Diagnostic::error(Code::InvalidLambda,
                                     i18n::format("{}にはラムダを書けない",
                                                  no_match_context_.empty()
                                                      ? std::string_view{i18n::tr("ここ")}
                                                      : no_match_context_))
                       .primary(expr.span()));
            return record(&expr, TypeKind::Error);
        }
        const bool scoped_ok = &expr == scoped_ok_;
        const ast::Expr* saved_scoped_ok = std::exchange(scoped_ok_, nullptr);
        Analysis::Lambda& info = result_.lambdas_[&expr];
        info = Analysis::Lambda();
        check_ref_captures(expr, info);
        const FlowState saved_flow = flow_;
        std::vector<Loop> saved_loops = std::exchange(loops_, {});
        const int saved_defer_depth = std::exchange(defer_depth_, 0);
        // 本体の中での変数の使用は、ラムダを書いた文での使用に数えない
        auto saved_uses = stmt_uses_;
        LambdaContext ctx{
            .info = &info,
            .first_var = static_cast<std::uint32_t>(function_->variables_.size()),
            .return_type = std::nullopt,
            .return_declared = std::nullopt,
            .scoped_reason = std::nullopt,
            .scoped_at = expr.span(),
            .owned_captures = {},
        };
        if (expected && !expected->return_type().is_error()) {
            ctx.return_type = expected->return_type();
        }

        const bool arity_mismatch = expected && expected->params().size() != expr.params().size();
        if (arity_mismatch) {
            report(Diagnostic::error(Code::InvalidLambda,
                                     i18n::format("ラムダの引数は {} 個だが、{} の値の引数は {} 個",
                                                  expr.params().size(), quoted(*expected),
                                                  expected->params().size()))
                       .primary(expr.span()));
        }
        // 引数と本体の一番外側は同じスコープ（関数と同じ）
        scopes_.emplace_back();
        std::vector<Type> param_types;
        bool ok = !arity_mismatch;
        for (std::size_t i = 0; i < expr.params().size(); ++i) {
            const ast::LambdaParam& p = nth(expr.params(), i);
            Type type = TypeKind::Error;
            if (p.type != nullptr) {
                type = resolve_type(p.type);
                if (type.is_void()) {
                    report(Diagnostic::error(Code::InvalidVoidType,
                                             i18n::tr("引数の型を `void` にできない"))
                               .primary(p.type->span()));
                    type = TypeKind::Error;
                }
            } else if (expected && i < expected->params().size() &&
                       !nth(expected->params(), i).is_error()) {
                type = nth(expected->params(), i);
            } else if (!arity_mismatch) {
                report(
                    Diagnostic::error(
                        Code::CannotInferType,
                        i18n::format("ラムダの引数 `{}` の型を決められない", p.name.name))
                        .primary(p.span)
                        .help(i18n::format("`(int {}) => ...` のように型を書くか、関数型の決まった"
                                           "所（引数・変数）に置く",
                                           p.name.name)));
            }
            ok = ok && !type.is_error();
            Variable& var = new_variable(Variable::Kind::Param, p.name, type);
            flow_.set_assigned(var.index(), true);
            if (!p.name.name.empty()) {
                declare(p.name, &var, i18n::tr("引数"));
            }
            info.params.push_back(&var);
            param_types.push_back(type);
        }

        if (!expr.captures().empty()) {
            ctx.scoped_reason = i18n::tr("`[ref ...]` でキャプチャしている");
            ctx.scoped_at = expr.captures().front().span;
        }
        lambda_stack_.push_back(ctx);
        if (const ast::Expr* body = expr.body_expr()) {
            LambdaContext& c = lambda_stack_.back();
            if (c.return_type && c.return_type->is_void()) {
                check_expr(body, std::nullopt); // 値は捨てる
            } else if (c.return_type) {
                const Type ret = *c.return_type;
                const Type type = check_expr(body, ret);
                require_type(body, type, ret, std::nullopt);
            } else {
                c.return_type = check_expr(body, std::nullopt);
                consume(body, *c.return_type);
            }
        } else if (const ast::BlockStmt* block = expr.body_block()) {
            check_block_stmts(*block);
            LambdaContext& c = lambda_stack_.back();
            if (!c.return_type) {
                c.return_type = TypeKind::Void; // 値を返す return がない
            }
            if (flow_.reachable && !c.return_type->is_void() && !c.return_type->is_error()) {
                const Span end{
                    .file = block->span().file,
                    .begin = block->span().end - std::min(block->span().size(), 1U),
                    .end = block->span().end,
                };
                report(Diagnostic::error(Code::MissingReturn,
                                         i18n::tr("ラムダが値を返さずに終わることがある"))
                           .primary(end, i18n::tr("`return` せずにここに達する"))
                           .note(i18n::format("戻り値の型は {}", quoted(*c.return_type))));
            }
        }
        const Type ret = lambda_stack_.back().return_type.value_or(TypeKind::Error);
        if (const auto& reason = lambda_stack_.back().scoped_reason; reason && !scoped_ok) {
            report(Diagnostic::error(Code::EscapingValue,
                                     i18n::tr("このラムダは関数の外に持ち出せない"))
                       .primary(lambda_stack_.back().scoped_at, *reason)
                       .note(i18n::tr(
                           "このラムダは、escaping でない関数型の引数に直接渡すか、その場で"
                           "呼ぶことしかできない（変数に入れる・返す・escaping な引数に渡すと、"
                           "キャプチャした変数より長生きしうる）"))
                       .help(i18n::tr(
                           "状態を共有したまま持ち出すなら、状態を class に入れてキャプチャする")));
        }
        scoped_ok_ = saved_scoped_ok;
        const std::vector<LambdaContext::OwnedCapture> owned =
            std::move(lambda_stack_.back().owned_captures);
        lambda_stack_.pop_back();
        scopes_.pop_back();
        flow_ = saved_flow;
        loops_ = std::move(saved_loops);
        defer_depth_ = saved_defer_depth;
        stmt_uses_ = std::move(saved_uses);
        for (const LambdaContext::OwnedCapture& capture : owned) {
            move_into_lambda(capture);
        }
        if (!ok || ret.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, result_.function_type(param_types, ret));
    }

    // ラムダの `[ref x, ...]`。外側のローカル変数・引数を、ラムダの中で共有して書き換えられる
    // ようにキャプチャする。
    void check_ref_captures(const ast::LambdaExpr& expr, Analysis::Lambda& info) {
        for (const ast::LambdaCapture& capture : expr.captures()) {
            const Entry* entry = lookup(capture.name);
            const auto* const* found =
                entry != nullptr ? std::get_if<const Variable*>(&entry->symbol) : nullptr;
            if (found == nullptr || &(*found)->owner() != function_) {
                report(Diagnostic::error(
                           Code::InvalidCapture,
                           entry == nullptr
                               ? i18n::format("変数 `{}` が見つからない", capture.name.name)
                               : i18n::format("`{}` はローカル変数でも引数でもないので ref で"
                                              "キャプチャできない",
                                              capture.name.name))
                           .primary(capture.name.span)
                           .note(i18n::tr(
                               "ref でキャプチャできるのは、外側の関数のローカル変数と引数だけ")));
                continue;
            }
            const Variable& var = **found;
            if (std::ranges::any_of(info.captures, [&](const auto& c) { return c.var == &var; })) {
                report(Diagnostic::error(
                           Code::InvalidCapture,
                           i18n::format("`{}` を 2 回キャプチャしている", capture.name.name))
                           .primary(capture.span));
                continue;
            }
            // 外側のラムダがコピーした値は、ref で共有できない
            if (!lambda_stack_.empty() && var.index() < lambda_stack_.back().first_var &&
                std::ranges::none_of(lambda_stack_.back().info->captures,
                                     [&](const auto& c) { return c.var == &var && c.by_ref; })) {
                report(Diagnostic::error(Code::InvalidCapture,
                                         i18n::format("外側のラムダがコピーしてキャプチャした変数 "
                                                      "`{}` は ref でキャプチャできない",
                                                      capture.name.name))
                           .primary(capture.span)
                           .help(i18n::format("外側のラムダでも `[ref {}]` と書く",
                                              capture.name.name)));
                continue;
            }
            info.captures.push_back({.var = &var, .by_ref = true});
        }
    }

    // 関数型の値 callee（の型）を呼ぶ `f(1)`。
    Type check_value_call(const ast::CallExpr& expr, Type callee) {
        if (!reject_named_args(expr, callee.name()) ||
            !check_arg_count(expr, callee.name(), callee.params().size(), std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        for (std::size_t i = 0; i < expr.args().size(); ++i) {
            const ast::Expr* arg = expr.arg(i);
            const Type param = nth(callee.params(), i);
            if (const auto* ref = ast::dyn_cast<ast::RefExpr>(arg)) {
                check_expr(ref->inner(), std::nullopt);
                report(Diagnostic::error(Code::InvalidRefArgument,
                                         i18n::tr("関数型の値には `ref` を付けて渡せない"))
                           .primary(arg->span())
                           .note(i18n::tr("関数型の引数は値で受け取る")));
                continue;
            }
            const Type type = check_expr(arg, param);
            require_type(arg, type, param, std::nullopt);
        }
        result_.value_calls_.insert(&expr);
        return record(&expr, callee.return_type());
    }

    // パターンを type の値と照合できるか調べ、変数を今のスコープに登録する。
    Space check_pattern(const ast::Pattern* pattern, Type type, LiteralIds& ids) {
        switch (pattern->kind()) {
            case ast::PatternKind::Wildcard:
            case ast::PatternKind::Error:
                return {};
            case ast::PatternKind::Name:
                return check_name_pattern(*ast::cast<ast::NamePattern>(pattern), type);
            case ast::PatternKind::Literal:
                return check_literal_pattern(*ast::cast<ast::LiteralPattern>(pattern), type, ids);
            case ast::PatternKind::Case:
                return check_case_pattern(*ast::cast<ast::CasePattern>(pattern), type, ids);
        }
        return {};
    }

    // `x`（値を変数に取り出す）か、値を持たないケースの名前 `Red`。
    Space check_name_pattern(const ast::NamePattern& pattern, Type type) {
        const std::string_view name = pattern.name().name;
        if (type.is_result() && (name == "Ok" || name == "Err")) {
            const std::uint32_t index = name == "Ok" ? 0 : 1;
            if (!result_fields(type, index).empty()) {
                report(Diagnostic::error(Code::InvalidPattern,
                                         i18n::format("ケース `{}` は値を持つ", name))
                           .primary(pattern.span())
                           .help(i18n::format("`{}(...)` と書く（値を使わないなら `_` を書く）",
                                              name)));
                return {};
            }
            result_.result_pattern_cases_.insert_or_assign(&pattern, index);
            return Space{.ctor = static_cast<int>(index), .args = {}};
        }
        if (type.is_enum()) {
            if (const EnumCase* c = type.as_enum()->find_case(pattern.name().name)) {
                if (!c->fields().empty()) {
                    report(Diagnostic::error(Code::InvalidPattern,
                                             i18n::format("ケース `{}` は値を持つ", c->name()))
                               .primary(pattern.span())
                               .help(i18n::format("`{}(...)` と書く（値を使わないなら `_` を書く）",
                                                  c->name())));
                    return {};
                }
                result_.pattern_cases_.insert_or_assign(&pattern, c);
                return Space{.ctor = static_cast<int>(c->index()), .args = {}};
            }
        }
        // 取り出した値は読み取り専用
        Variable& var = new_variable(Variable::Kind::Local, pattern.name(), type);
        var.is_const_ = true;
        flow_.set_assigned(var.index(), true);
        declare(pattern.name(), &var, i18n::tr("変数"));
        result_.pattern_vars_.insert_or_assign(&pattern, &var);
        return {};
    }

    // リテラルのパターン。照合する値と同じ型の、整数・文字・文字列・bool のリテラル。
    Space check_literal_pattern(const ast::LiteralPattern& pattern, Type type, LiteralIds& ids) {
        const ast::Expr* value = pattern.value();
        const auto* neg = ast::dyn_cast<ast::UnaryExpr>(value);
        const ast::Expr* literal = neg != nullptr ? neg->operand() : value;
        if (ast::isa<ast::FloatLiteralExpr>(*literal)) {
            report(Diagnostic::error(Code::InvalidPattern, i18n::tr("浮動小数はパターンに書けない"))
                       .primary(pattern.span())
                       .help(i18n::tr("`if` で範囲を比べる")));
            return {};
        }
        if (ast::isa<ast::NullLiteralExpr>(*literal)) {
            report(Diagnostic::error(Code::InvalidPattern, i18n::tr("`null` はパターンに書けない"))
                       .primary(pattern.span())
                       .help(i18n::tr("`T?` の値は `if (T x = opt)` で取り出す")));
            return {};
        }
        const Type actual = check_expr(value, type);
        if (type.is_error() || actual.is_error()) {
            return {};
        }
        if (actual != type) {
            report(Diagnostic::error(Code::InvalidPattern,
                                     i18n::format("{} の値を {} のパターンと照合できない",
                                                  quoted(type), quoted(actual)))
                       .primary(pattern.span(),
                                i18n::format("このパターンの型は {}", quoted(actual))));
            return {};
        }
        if (const auto* b = ast::dyn_cast<ast::BoolLiteralExpr>(literal)) {
            return Space{.ctor = b->value() ? 1 : 0, .args = {}};
        }
        std::string key;
        if (const auto* i = ast::dyn_cast<ast::IntegerLiteralExpr>(literal)) {
            key = std::format("{}{}", neg != nullptr ? "-" : "", i->value());
        } else if (const auto* c = ast::dyn_cast<ast::CharLiteralExpr>(literal)) {
            key = std::format("c{}", static_cast<std::uint32_t>(c->value()));
        } else if (const auto* s = ast::dyn_cast<ast::StringLiteralExpr>(literal)) {
            key = std::format("s{}", s->value());
        }
        return Space{.ctor = ids.id(key), .args = {}};
    }

    // Result のケースのパターン `Ok(v)` / `Err(e)`（T が void なら `Ok` / `Ok()`）。
    Space check_result_pattern(const ast::CasePattern& pattern, Type type, LiteralIds& ids) {
        const std::string_view name = pattern.name().name;
        if (name != "Ok" && name != "Err") {
            report(Diagnostic::error(Code::NoSuchMember,
                                     i18n::format("{} にケース `{}` はない", quoted(type), name))
                       .primary(pattern.name().span, i18n::tr("この名前のケースはない"))
                       .note(i18n::tr("`Result` のケースは `Ok` と `Err`")));
            for (const ast::Pattern* arg : pattern.args()) {
                check_pattern(arg, TypeKind::Error, ids);
            }
            return {};
        }
        const std::uint32_t index = name == "Ok" ? 0 : 1;
        const std::vector<Type> fields = result_fields(type, index);
        if (!fields.empty() && !pattern.has_parens()) {
            report(
                Diagnostic::error(Code::InvalidPattern,
                                  i18n::format("ケース `{}` は値を持つ", name))
                    .primary(pattern.span())
                    .help(i18n::format("`{}(...)` と書く（値を使わないなら `_` を書く）", name)));
            return {};
        }
        if (pattern.args().size() != fields.size()) {
            report(
                Diagnostic::error(Code::ArgumentCountMismatch,
                                  i18n::format("ケース `{}` は {} 個の値を持つが、パターンは {} 個",
                                               name, fields.size(), pattern.args().size()))
                    .primary(pattern.span()));
            for (const ast::Pattern* arg : pattern.args()) {
                check_pattern(arg, TypeKind::Error, ids);
            }
            return {};
        }
        result_.result_pattern_cases_.insert_or_assign(&pattern, index);
        Space space{.ctor = static_cast<int>(index), .args = {}};
        if (!fields.empty()) {
            space.args.push_back(check_pattern(pattern.args().front(), fields.front(), ids));
        }
        return space;
    }

    // ケースのパターン `Circle(r)` / `Shape.Circle(r)` / `Color.Red`。
    Space check_case_pattern(const ast::CasePattern& pattern, Type type, LiteralIds& ids) {
        // パターンの中の変数は、エラーのときも登録しておく（腕の中で使ってもエラーを重ねない）
        const auto skip_args = [&] {
            for (const ast::Pattern* arg : pattern.args()) {
                check_pattern(arg, TypeKind::Error, ids);
            }
            return Space{};
        };
        if (type.is_result() && !pattern.enum_name()) {
            return check_result_pattern(pattern, type, ids);
        }
        const Enum* en = type.is_enum() ? type.as_enum() : nullptr;
        if (const std::optional<ast::Identifier>& name = pattern.enum_name()) {
            const Entry* entry = lookup(*name);
            const auto* const* named =
                entry != nullptr ? std::get_if<const Enum*>(&entry->symbol) : nullptr;
            if (named == nullptr) {
                report(Diagnostic::error(Code::UndefinedName,
                                         i18n::format("enum `{}` が見つからない", name->name))
                           .primary(name->span));
                return skip_args();
            }
            if (type.is_error()) {
                return skip_args();
            }
            if (*named != en) {
                report(Diagnostic::error(Code::InvalidPattern,
                                         i18n::format("{} の値を enum `{}` のケースと照合できない",
                                                      quoted(type), (*named)->name()))
                           .primary(pattern.span()));
                return skip_args();
            }
        }
        if (en == nullptr) {
            if (!type.is_error()) {
                report(Diagnostic::error(
                           Code::InvalidPattern,
                           i18n::format("{} の値をケースのパターンと照合できない", quoted(type)))
                           .primary(pattern.span())
                           .note(i18n::tr("ケースのパターンは enum の値にだけ書ける")));
            }
            return skip_args();
        }
        const EnumCase* c = en->find_case(pattern.name().name);
        if (c == nullptr) {
            report(
                Diagnostic::error(Code::NoSuchMember, i18n::format("enum `{}` にケース `{}` はない",
                                                                   en->name(), pattern.name().name))
                    .primary(pattern.name().span, i18n::tr("この名前のケースはない")));
            return skip_args();
        }
        if (c->fields().empty() && pattern.has_parens()) {
            report(Diagnostic::error(
                       Code::InvalidPattern,
                       i18n::format("ケース `{}` は値を持たないので、`()` は付けない", c->name()))
                       .primary(pattern.span()));
            return skip_args();
        }
        if (!c->fields().empty() && !pattern.has_parens()) {
            report(Diagnostic::error(Code::InvalidPattern,
                                     i18n::format("ケース `{}` は値を持つ", c->name()))
                       .primary(pattern.span())
                       .help(i18n::format("`{}(...)` と書く（値を使わないなら `_` を書く）",
                                          c->name())));
            return {};
        }
        if (pattern.args().size() != c->fields().size()) {
            report(Diagnostic::error(
                       Code::ArgumentCountMismatch,
                       i18n::format("ケース `{}` は {} 個の値を持つが、パターンは {} 個", c->name(),
                                    c->fields().size(), pattern.args().size()))
                       .primary(pattern.span())
                       .secondary(c->decl().span, i18n::tr("ケースはここで宣言している")));
            return skip_args();
        }
        result_.pattern_cases_.insert_or_assign(&pattern, c);
        Space space{.ctor = static_cast<int>(c->index()), .args = {}};
        for (std::size_t i = 0; i < c->fields().size(); ++i) {
            space.args.push_back(
                check_pattern(pattern.args().subspan(i, 1).front(), c->fields().at(i), ids));
        }
        return space;
    }

    // `a?.b` の型。b の型が `T?` か void ならそのまま、そうでなければ `T?` にする。
    // `.` のメンバの参照なら inner のまま。
    Type chain_result(const ast::MemberExpr& expr, Type inner) const {
        if (!expr.is_optional() || inner.is_error() || inner.is_void() || inner.is_optional()) {
            return inner;
        }
        return result_.optional_type(inner);
    }

    // `a?.f()` で、書き換えるメソッドを値型の値に対して呼んでいたら報告する（取り出した値の
    // コピーを書き換えることになるので）。
    void check_chain_mutation(const ast::MemberExpr& callee) {
        const std::optional<Type> object = result_.type_of(*callee.object());
        if (object && object->element().is_class()) {
            return;
        }
        report(Diagnostic::error(Code::AssignToReadOnly,
                                 i18n::format("`?.` の後ろでは、値型の値を書き換えるメソッド `{}` "
                                              "は呼べない",
                                              callee.member().name))
                   .primary(callee.member().span, i18n::tr("このメソッドは const ではない"))
                   .help(i18n::tr("`if (T x = opt) { ... }` で取り出してから書き換える")));
    }

    static bool member_is_static(const Member& member) {
        return std::visit([](const auto* m) { return m->is_static(); }, member);
    }

    void report_no_member(const ast::MemberExpr& expr, Type type) {
        report(Diagnostic::error(Code::NoSuchMember, i18n::format("{} にメンバ `{}` がない",
                                                                  quoted(type), expr.member().name))
                   .primary(expr.member().span, i18n::tr("この名前のフィールド・メソッドはない")));
    }

    // 値として使うメンバの参照（フィールドを読む）。is_target なら代入先として使う（読まない）。
    Type check_member(const ast::MemberExpr& expr, bool is_target = false) {
        if (is_tuple_member_name(expr.member().name)) {
            return check_tuple_field(expr);
        }
        if (const Enum* en = enum_of_type_name(expr)) {
            const EnumCase* c = resolve_enum_case(expr, *en);
            if (c == nullptr) {
                return record(&expr, TypeKind::Error);
            }
            if (!c->fields().empty()) {
                report(Diagnostic::error(
                           Code::ArgumentCountMismatch,
                           i18n::format("ケース `{}` は値を持つので、値を渡して作る", c->name()))
                           .primary(expr.span())
                           .help(i18n::format("`{}.{}(...)` と書く", en->name(), c->name())));
                return record(&expr, TypeKind::Error);
            }
            result_.enum_cases_.insert_or_assign(&expr, c);
            return record(&expr, en->type());
        }
        const std::optional<ResolvedMember> resolved = resolve_member(expr);
        if (!resolved) {
            return record(&expr, TypeKind::Error);
        }
        const std::optional<BuiltinMember> builtin = resolved->builtin;
        if (resolved->native != nullptr || (builtin && builtin_info(*builtin).is_method)) {
            report(Diagnostic::error(
                       Code::FunctionAsValue,
                       i18n::format("メソッド `{}` は値として使えない", expr.member().name))
                       .primary(expr.member().span, i18n::tr("メソッドを値として使っている"))
                       .help(i18n::format("呼び出すなら `{}(...)` と書く", expr.member().name)));
            return record(&expr, TypeKind::Error);
        }
        if (builtin) {
            return record(&expr,
                          chain_result(expr, builtin_member_type(*builtin, resolved->object)));
        }
        if (const auto* const* field = std::get_if<const Field*>(&resolved->member)) {
            if (!is_target && ast::isa<ast::ThisExpr>(*strip_parens(expr.object()))) {
                check_field_read(expr.span(), **field);
            }
            return record(&expr,
                          chain_result(expr, substitute((*field)->type(),
                                                        receiver_subst(resolved->receiver))));
        }
        report(
            Diagnostic::error(Code::FunctionAsValue,
                              i18n::format("メソッド `{}` は値として使えない", expr.member().name))
                .primary(expr.member().span, i18n::tr("メソッドを値として使っている"))
                .help(i18n::format("呼び出すなら `{}(...)` と書く", expr.member().name)));
        return record(&expr, TypeKind::Error);
    }

    // struct のリテラルや、class の暗黙のコンストラクタに渡す 1 つの値。
    struct FieldArg {
        // 名前付き（`y: 1.0`）なら、その名前。
        const ast::Identifier* name = nullptr;
        const ast::Expr* value = nullptr;
    };

    // 値を検査せずに済ませる（どのフィールドに入るかわからないとき）。
    void check_field_args_without_types(std::span<const FieldArg> args) {
        for (const FieldArg& arg : args) {
            check_expr(arg.value, std::nullopt);
        }
    }

    // struct のリテラル・class の暗黙のコンストラクタの値を、フィールドに割り当てて検査する。
    // 値は位置か名前で指定し（混ぜられない）、値の要るフィールド（needs_value()）は必ず指定する。
    // 割り当てられなければ報告して nullopt。example は `Vec2{x: 1}` のような書き方の例に使う。
    // check_field_access なら、private / protected のフィールドには外から値を指定できない
    // （class の暗黙のコンストラクタは class 自身のものなので、どのフィールドにも指定できる）。
    //
    // subst があればフィールドの型の中の型引数を置き換え、値の決まっていない型引数は値から決める
    // （型の決まる値を先に調べる）。
    std::optional<std::vector<const Field*>>
    bind_field_args(const Struct& st, std::span<const FieldArg> args, Span whole,
                    std::string_view example, bool check_field_access, Subst* subst = nullptr) {
        const bool any_named =
            std::ranges::any_of(args, [](const FieldArg& a) { return a.name != nullptr; });
        const bool any_positional =
            std::ranges::any_of(args, [](const FieldArg& a) { return a.name == nullptr; });
        if (any_named && any_positional) {
            report(Diagnostic::error(Code::InvalidStructLiteral,
                                     i18n::tr("位置で指定する値と名前で指定する値は混ぜられない"))
                       .primary(whole)
                       .help(i18n::format("すべて `{}` のように名前で書くか、すべて位置で書く",
                                          example)));
            check_field_args_without_types(args);
            return std::nullopt;
        }

        std::vector<const Field*> targets;
        bool ok = true;
        std::size_t index = 0;
        // 値とフィールドの組（型を調べるのは割り当てた後）
        std::vector<std::pair<const FieldArg*, const Field*>> pairs;
        for (const FieldArg& arg : args) {
            const Field* field = nullptr;
            if (arg.name == nullptr) {
                if (index < st.fields_.size()) {
                    field = st.fields_.at(index);
                } else if (index == st.fields_.size()) {
                    report(Diagnostic::error(
                               Code::InvalidStructLiteral,
                               i18n::format("`{}` のフィールドは {} 個だが、値が多すぎる",
                                            st.name(), st.fields_.size()))
                               .primary(arg.value->span(), i18n::tr("余分な値")));
                }
            } else {
                const std::optional<Member> member = st.find_member(arg.name->name);
                const auto* const* f = member ? std::get_if<const Field*>(&*member) : nullptr;
                if (f == nullptr || (*f)->is_static()) {
                    report(Diagnostic::error(Code::NoSuchMember,
                                             i18n::format("`{}` にフィールド `{}` がない",
                                                          st.name(), arg.name->name))
                               .primary(arg.name->span));
                } else if (std::ranges::find(targets, *f) != targets.end()) {
                    report(Diagnostic::error(
                               Code::InvalidStructLiteral,
                               i18n::format("フィールド `{}` を 2 回指定している", arg.name->name))
                               .primary(arg.name->span));
                } else {
                    field = *f;
                }
            }
            if (field != nullptr && check_field_access &&
                !check_access(st, field->access(), i18n::format("フィールド `{}`", field->name()),
                              arg.name != nullptr ? arg.name->span : arg.value->span(),
                              field->decl().name.span)) {
                field = nullptr;
            }
            if (field == nullptr) {
                ok = false;
            }
            pairs.emplace_back(&arg, field);
            targets.push_back(field);
            ++index;
        }
        const auto check_value = [&](const FieldArg& arg, const Field* field) {
            if (field == nullptr) {
                check_expr(arg.value, std::nullopt);
                return;
            }
            if (subst == nullptr) {
                const Type type = check_expr(arg.value, field->type());
                require_type(arg.value, type, field->type(), field->decl().type->span());
                return;
            }
            Type expected = substitute(field->type(), *subst);
            const bool open = has_unbound(expected, *subst);
            const Type type = check_expr(arg.value, open ? std::nullopt : std::optional{expected});
            if (open) {
                unify(field->type(), type, *subst);
                expected = substitute(field->type(), *subst);
                if (has_unbound(expected, *subst)) {
                    return; // 型引数を決められないことは呼び出し側が報告する
                }
            }
            require_type(arg.value, type, expected, field->decl().type->span());
        };
        for (const auto& [arg, field] : pairs) {
            if (subst == nullptr || !is_flexible_arg(arg->value)) {
                check_value(*arg, field);
            }
        }
        if (subst != nullptr) {
            for (const auto& [arg, field] : pairs) {
                if (is_flexible_arg(arg->value)) {
                    check_value(*arg, field);
                }
            }
        }

        std::vector<std::string_view> missing;
        for (const Field* field : st.fields_) {
            // C の構造体（extern cpp の struct）の書かなかったフィールドは 0 になる
            if (needs_value(*field) && !st.is_extern() &&
                std::ranges::find(targets, field) == targets.end()) {
                missing.push_back(field->name());
            }
        }
        if (ok && !missing.empty()) {
            std::string names;
            for (const std::string_view name : missing) {
                names += names.empty() ? "" : ", ";
                names += std::format("`{}`", name);
            }
            report(Diagnostic::error(Code::InvalidStructLiteral,
                                     i18n::format("フィールド {} の値がない", names))
                       .primary(whole)
                       .note(i18n::tr(
                           "デフォルト値がなく `T?` でもないフィールドは、必ず値を指定する")));
            ok = false;
        }
        if (!ok) {
            return std::nullopt;
        }
        return targets;
    }

    // struct のリテラル `Vec2{...}`。
    // ジェネリックな struct / class st の値を作るときの型引数の置き換えを用意する。型引数を
    // 書いていれば（explicit_args）その値、置かれた場所の型 hint が st の型ならその型引数に
    // する。どちらでもなければ、値の決まっていない型引数にする（渡した値から決める）。
    // 書いた型引数が正しくなければ（報告して）nullopt。
    std::optional<Subst> instance_subst(const Struct& st,
                                        std::span<const ast::TypeExpr* const> explicit_args,
                                        std::optional<Type> hint, Span at) {
        Subst s;
        if (!st.is_generic()) {
            return s;
        }
        if (!explicit_args.empty()) {
            std::vector<Type> args;
            for (const ast::TypeExpr* arg : explicit_args) {
                args.push_back(resolve_type(arg));
            }
            const Type type = instance_of(st, args, at, explicit_args);
            if (type.is_error()) {
                return std::nullopt;
            }
            return receiver_subst(type);
        }
        if (hint && hint->is_optional()) {
            hint = hint->element();
        }
        if (hint && hint->as_struct() == &st && !hint->args().empty()) {
            return receiver_subst(*hint);
        }
        for (const Type param : st.type_params()) {
            s.add(param, std::nullopt);
        }
        return s;
    }

    // instance_subst() で用意した置き換えから、作った値の型を求める。型引数の値が決まって
    // いなければ報告して TypeKind::Error。置かれた場所の型が誤っていた（報告済み）なら
    // quiet にして、重ねて報告しない。
    Type finish_instance(const Struct& st, const Subst& s, Span at, bool quiet = false) {
        if (!st.is_generic()) {
            return st.type();
        }
        std::vector<Type> args;
        for (const Type param : st.type_params()) {
            const std::optional<Type>* v = s.find(param);
            if (v == nullptr || !*v) {
                if (quiet) {
                    return TypeKind::Error;
                }
                report(Diagnostic::error(Code::CannotInferType,
                                         i18n::format("`{}` の型引数 `{}` を決められない",
                                                      st.name(), param.name()))
                           .primary(at)
                           .help(i18n::format("`{}<型>` のように型引数を書く", st.name())));
                return TypeKind::Error;
            }
            args.push_back(**v);
        }
        return instance_of(st, args, at);
    }

    Type check_struct_literal(const ast::StructLiteralExpr& expr, std::optional<Type> hint) {
        std::vector<FieldArg> args;
        for (const ast::FieldInit& init : expr.inits()) {
            args.push_back({
                .name = init.name.name.empty() ? nullptr : &init.name,
                .value = init.value,
            });
        }
        const std::string_view type_name = expr.type_name().name;
        const Entry* entry = lookup(expr.type_name());
        const auto* const* found =
            entry != nullptr ? std::get_if<const Struct*>(&entry->symbol) : nullptr;
        if (found == nullptr) {
            report(Diagnostic::error(Code::UnknownType,
                                     i18n::format("struct `{}` が見つからない", type_name))
                       .primary(expr.type_name().span, i18n::tr("この名前の struct はない")));
            check_field_args_without_types(args);
            return record(&expr, TypeKind::Error);
        }
        const Struct& st = **found;
        if (st.is_extern() && !st.constructors().empty()) {
            report(Diagnostic::error(Code::InvalidStructLiteral,
                                     i18n::format("コンストラクタを宣言した C++ の型 `{}` は "
                                                  "`{{...}}` では作れない",
                                                  st.name()))
                       .primary(expr.type_name().span)
                       .help(i18n::format("宣言したコンストラクタで `{}(...)` と作る", st.name())));
            check_field_args_without_types(args);
            return record(&expr, TypeKind::Error);
        }
        if (st.is_class() || st.is_interface()) {
            report(
                Diagnostic::error(Code::InvalidStructLiteral,
                                  i18n::format("{} `{}` は `{{...}}` では作れない",
                                               st.is_class() ? "class" : "interface", st.name()))
                    .primary(expr.type_name().span)
                    .help(st.is_class()
                              ? i18n::format("class のオブジェクトは `{}(...)` で作る", st.name())
                              : std::string{
                                    i18n::tr("interface を実装した class / struct の値を作る")}));
            check_field_args_without_types(args);
            return record(&expr, TypeKind::Error);
        }
        if (!expr.type_args().empty() && !st.is_generic()) {
            report(Diagnostic::error(Code::InvalidGeneric,
                                     i18n::format("`{}` は型引数を取らない", st.name()))
                       .primary(expr.type_name().span));
            check_field_args_without_types(args);
            return record(&expr, TypeKind::Error);
        }
        std::optional<Subst> subst = instance_subst(st, expr.type_args(), hint, expr.span());
        if (!subst) {
            check_field_args_without_types(args);
            return record(&expr, TypeKind::Error);
        }
        std::optional<std::vector<const Field*>> targets =
            bind_field_args(st, args, expr.span(), std::format("{}{{x: 1, y: 2}}", st.name()), true,
                            subst->empty() ? nullptr : &*subst);
        if (!targets) {
            return record(&expr, TypeKind::Error);
        }
        const Type type = finish_instance(st, *subst, expr.span(), hint && hint->is_error());
        result_.literal_fields_.insert_or_assign(&expr, std::move(*targets));
        return record(&expr, type);
    }

    // class のオブジェクトを作る呼び出し `Node(1)`。
    Type check_construction(const ast::CallExpr& expr, const Struct& cls,
                            const ast::NameExpr& callee, std::optional<Type> hint) {
        std::optional<Subst> subst = instance_subst(cls, callee.type_args(), hint, callee.span());
        if (!subst) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        std::optional<Analysis::Construction> c =
            bind_construction(expr, cls, subst->empty() ? nullptr : &*subst);
        if (!c) {
            return record(&expr, TypeKind::Error);
        }
        const Type type = finish_instance(cls, *subst, callee.span(), hint && hint->is_error());
        result_.constructions_.insert_or_assign(&expr, std::move(*c));
        return record(&expr, type);
    }

    // 派生 class のコンストラクタの最初の文 `super(...)`。
    Type check_super_call(const ast::CallExpr& expr) {
        if (&expr != allowed_super_call_) {
            report(Diagnostic::error(
                       Code::InvalidConstructor,
                       i18n::tr("`super(...)` は派生 class のコンストラクタの最初の文にだけ"
                                "書ける"))
                       .primary(expr.callee()->span()));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        no_match_context_ = i18n::tr("`super(...)` の引数");
        std::optional<Analysis::Construction> c =
            bind_construction(expr, *function_->owner()->base_);
        no_match_context_ = {};
        if (!c) {
            return record(&expr, TypeKind::Error);
        }
        result_.super_calls_.insert_or_assign(&expr, std::move(*c));
        super_call_ = &expr;
        return record(&expr, TypeKind::Void);
    }

    // cls を作る呼び出しの引数を調べる。調べられなければ（報告して）nullopt。
    std::optional<Analysis::Construction>
    bind_construction(const ast::CallExpr& expr, const Struct& cls, Subst* subst = nullptr) {
        if (cls.constructors_.empty() && cls.is_extern()) {
            report(Diagnostic::error(
                       Code::InvalidExternCpp,
                       i18n::format("C++ の型 `{}` のコンストラクタを宣言していない", cls.name()))
                       .primary(expr.callee()->span())
                       .secondary(cls.decl().name().span, i18n::tr("ここで宣言している"))
                       .help(i18n::format("`extern cpp` の struct の中に `{}(引数...);` と書く",
                                          cls.name())));
            check_args_without_types(expr);
            return std::nullopt;
        }
        if (cls.constructors_.empty()) {
            if (cls.base_ != nullptr && !is_default_constructible(*cls.base_)) {
                report(Diagnostic::error(
                           Code::InvalidConstructor,
                           i18n::format("`{}` には暗黙のコンストラクタがない", cls.name()))
                           .primary(expr.callee()->span())
                           .note(i18n::format("基底 class `{}` は引数なしでは作れない",
                                              cls.base_->name()))
                           .help(i18n::format("`{}` にコンストラクタを書き、`super(...);` で基底 "
                                              "class を初期化する",
                                              cls.name())));
                check_args_without_types(expr);
                return std::nullopt;
            }
            // 暗黙のコンストラクタ: フィールドを順に（または名前で）受け取る
            std::vector<FieldArg> args;
            for (std::size_t i = 0; i < expr.args().size(); ++i) {
                args.push_back({.name = expr.arg_name(i), .value = expr.arg(i)});
            }
            for (const FieldArg& arg : args) {
                if (const auto* ref = ast::dyn_cast<ast::RefExpr>(arg.value)) {
                    report(
                        Diagnostic::error(Code::InvalidRefArgument,
                                          i18n::tr("`ref` を付けられるのは ref 引数に渡す値だけ"))
                            .primary(ref->span()));
                    check_args_without_types(expr);
                    return std::nullopt;
                }
            }
            std::optional<std::vector<const Field*>> targets = bind_field_args(
                cls, args, expr.span(), std::format("{}(x: 1)", cls.name()), false, subst);
            if (!targets) {
                return std::nullopt;
            }
            return Analysis::Construction{
                .cls = &cls,
                .constructor = nullptr,
                .fields = std::move(*targets),
            };
        }
        const Function* ctor = resolve_call(expr, *cls.constructors_.front(), subst);
        if (ctor == nullptr) {
            return std::nullopt;
        }
        check_unsafe_call(*ctor, expr.span());
        if (!check_access(cls, ctor->access(), i18n::tr("この型のコンストラクタ"),
                          expr.callee()->span(), ctor->decl().name().span)) {
            return std::nullopt;
        }
        return Analysis::Construction{
            .cls = &cls,
            .constructor = ctor,
            .fields = {},
        };
    }

    // cls を引数なしで作れるなら true（派生 class が super(...) を呼ばずに済む）。
    bool is_default_constructible(const Struct& cls) const {
        if (!cls.constructors_.empty()) {
            return std::ranges::any_of(cls.constructors_, [](const Function* ctor) {
                return ctor->access() != ast::Access::Private &&
                       std::ranges::all_of(ctor->decl().params(), [](const ast::Param& p) {
                           return p.default_value != nullptr;
                       });
            });
        }
        return std::ranges::none_of(cls.fields_, [](const Field* f) { return needs_value(*f); }) &&
               (cls.base_ == nullptr || is_default_constructible(*cls.base_));
    }

    void report_undefined(const ast::NameExpr& expr) {
        const std::string_view name = expr.name().name;
        Diagnostic diagnostic =
            Diagnostic::error(Code::UndefinedName, i18n::format("`{}` が見つからない", name))
                .primary(expr.span(), i18n::tr("この名前の変数・関数は宣言されていない"));
        if (name != "string" && is_native_module(name)) {
            diagnostic.help(i18n::format("標準ライブラリを使うなら `import std.{};` を書く", name));
        }
        report(std::move(diagnostic));
    }

    // 変数を読む。代入済みでなければ報告する。
    // 変数 var を使った。値を移した後なら報告する。
    void check_not_moved(const ast::NameExpr& expr, const Variable& var) {
        if (&var.owner() != function_) {
            return;
        }
        ++stmt_uses_[var.index()];
        if (!flow_.is_moved(var.index())) {
            return;
        }
        auto d = Diagnostic::error(
                     Code::MovedValue,
                     i18n::format("変数 `{}` は所有権を移した後なので使えない", var.name().name))
                     .primary(expr.span(), i18n::tr("移した後に使っている"));
        if (const auto it = moved_at_.find(var.index()); it != moved_at_.end()) {
            d.secondary(it->second, i18n::tr("ここで所有権を移している"));
        }
        d.note(i18n::format("{} の値はコピーできないので、代入・引数などに使うと所有権が移る",
                            quoted(var.type())));
        report(std::move(d));
        flow_.set_moved(var.index(), false); // 同じ流れで続けて報告しない
    }

    // コピーできない値 expr（型 type）を、値を受け取る位置で使った。変数なら値を移す。
    // 変数以外（フィールド・リストの要素など）からは移せない。一時的な値（呼び出しの結果・
    // リテラルなど）はそのまま渡せる。
    void consume(const ast::Expr* expr, Type type) {
        if (type.is_error() || Analysis::is_copyable(type)) {
            return;
        }
        const ast::Expr* e = strip_parens(expr);
        const auto cannot = [&](std::string what, std::optional<std::string> help) {
            auto d = Diagnostic::error(
                         Code::NotCopyable,
                         i18n::format("{} の値はコピーできないので、{}からは所有権を移せない",
                                      quoted(type), what))
                         .primary(e->span(), i18n::tr("コピーしている"));
            if (help) {
                d.help(*help);
            }
            report(std::move(d));
        };
        switch (e->kind()) {
            case ast::ExprKind::Call:
            case ast::ExprKind::StructLiteral:
            case ast::ExprKind::ListLiteral:
            case ast::ExprKind::MapLiteral:
            case ast::ExprKind::TupleLiteral:
            case ast::ExprKind::Error:
                return; // 一時的な値
            case ast::ExprKind::Name:
                break;
            case ast::ExprKind::Member:
                cannot(i18n::tr("フィールド"),
                       i18n::tr("値を取り出すなら、メソッドで所有権ごと返すようにする"));
                return;
            case ast::ExprKind::Index:
                cannot(i18n::tr("リストの要素"), i18n::tr("リストから取り出すなら `pop()` を使う"));
                return;
            case ast::ExprKind::This:
                cannot("`this` ", std::nullopt);
                return;
            default:
                cannot(i18n::tr("この式"), std::nullopt);
                return;
        }
        const auto& name = *ast::cast<ast::NameExpr>(e);
        const std::optional<Symbol> symbol = result_.symbol_of(name);
        const auto* const* var = symbol ? std::get_if<const Variable*>(&*symbol) : nullptr;
        if (var == nullptr) {
            cannot(std::format("`{}` ", name.name().name),
                   i18n::tr("値を取り出すなら、メソッドで所有権ごと返すようにする"));
            return;
        }
        const Variable& v = **var;
        if (const std::optional<MoveBlocker> blocker = move_blocker(v)) {
            cannot(blocker->what, blocker->help);
            return;
        }
        if (move_variable(v, name.span())) {
            result_.moves_.insert(&name);
        }
    }

    // 変数から所有権を移せない理由（「〜からは所有権を移せない」の「〜」と、直し方）。
    struct MoveBlocker {
        std::string what;
        std::optional<std::string> help;
    };

    // 変数 v から所有権を移せないなら、その理由。
    [[nodiscard]] std::optional<MoveBlocker> move_blocker(const Variable& v) const {
        if (&v.owner() != function_ || captured_by_copy(v)) {
            return MoveBlocker{.what = i18n::tr("ラムダがキャプチャした変数"),
                               .help = std::nullopt};
        }
        if (v.is_const_ref()) {
            return MoveBlocker{
                .what = i18n::format("const ref 引数 `{}` ", v.name().name),
                .help = i18n::tr("所有権ごと受け取るなら、`const ref` を付けずに値で受け取る"),
            };
        }
        if (v.is_ref()) {
            return MoveBlocker{
                .what = i18n::format("ref 引数 `{}` ", v.name().name),
                .help =
                    i18n::tr("呼び出し元の変数を書き換えるだけにする（新しい値の代入はできる）"),
            };
        }
        if (v.is_const()) {
            return MoveBlocker{
                .what = i18n::format("const 変数 `{}` ", v.name().name),
                .help = i18n::tr("所有権を移す変数には const を付けない"),
            };
        }
        return std::nullopt;
    }

    // 変数 v の所有権を at で移す（「移した」状態にする）。同じ文の中でほかにも使っていれば
    // 報告して false。
    bool move_variable(const Variable& v, Span at) {
        if (const auto it = stmt_uses_.find(v.index()); it != stmt_uses_.end() && it->second > 1) {
            report(Diagnostic::error(
                       Code::MovedValue,
                       i18n::format("変数 `{}` を同じ文の中で使ってから所有権を移している",
                                    v.name().name))
                       .primary(at, i18n::tr("ここで所有権を移している"))
                       .note(i18n::tr(
                           "所有権を移す変数は、同じ文の中でほかに使えない（評価の順によっては"
                           "移した後に使うことになる）"))
                       .help(i18n::tr("先に使う部分を別の文にして、変数に入れておく")));
            return false;
        }
        flow_.set_moved(v.index(), true);
        moved_at_.insert_or_assign(v.index(), at);
        return true;
    }

    // ラムダ（の本体を検査し終えて、外側の流れに戻ったところ）が、コピーできない値の変数を
    // キャプチャした。変数の所有権をラムダに移す。
    void move_into_lambda(const LambdaContext::OwnedCapture& capture) {
        const Variable& v = *capture.var;
        if (const std::optional<MoveBlocker> blocker = move_blocker(v)) {
            auto d = Diagnostic::error(
                         Code::NotCopyable,
                         i18n::format("{} の値はコピーできないので、{}からは所有権を移せない",
                                      quoted(v.type()), blocker->what))
                         .primary(capture.at, i18n::tr("ラムダにキャプチャして所有権を移している"));
            if (blocker->help) {
                d.help(*blocker->help);
            }
            report(std::move(d));
            return;
        }
        ++stmt_uses_[v.index()]; // ラムダを作るところでの使用（本体の中の使用は数えない）
        move_variable(v, capture.at);
    }

    void check_read(const ast::NameExpr& expr, const Variable& var) {
        if (&var.owner() != function_ || flow_.is_assigned(var.index())) {
            return;
        }
        if (std::ranges::find(reported_uninitialized_, &var) == reported_uninitialized_.end()) {
            reported_uninitialized_.push_back(&var);
            report(Diagnostic::error(
                       Code::UninitializedVariable,
                       i18n::format("変数 `{}` を代入する前に読んでいる", var.name().name))
                       .primary(expr.span(), i18n::tr("ここでは値が入っていないことがある"))
                       .secondary(var.name().span, i18n::tr("初期値なしで宣言している"))
                       .help(i18n::tr("宣言のときに初期値を書くか、読む前に必ず代入する")));
        }
        // 同じ流れの上で、続けて同じエラーを出さない
        flow_.set_assigned(var.index(), true);
    }

    // 代入先。var は、代入先が変数そのものなら、その変数（未初期化の検査に使う）。
    struct Place {
        Type type = TypeKind::Error;
        const Variable* var = nullptr;
        // 代入先の型を決めているところ（変数の宣言など）。
        std::optional<Span> declared;
        // 代入先が this のフィールド（`x` / `this.x`）なら、そのフィールド（コンストラクタでの
        // 初期化の検査に使う）。
        const Field* this_field = nullptr;
        // 代入先が `weak` のフィールドなら true。
        bool is_weak = false;
    };

    // 書き換えられない値の大元（const 変数、引数、const メソッドの中の this）。
    struct ReadOnly {
        Span span;
        std::string what;
        std::optional<Span> declared;
        bool is_param = false;
        // ラムダがコピーしてキャプチャした値なら true。
        bool is_capture = false;
    };

    // var が、検査中のラムダがコピーしてキャプチャした（外側の）変数なら true。
    [[nodiscard]] bool captured_by_copy(const Variable& var) const {
        if (lambda_stack_.empty() || &var.owner() != function_ ||
            var.index() >= lambda_stack_.back().first_var) {
            return false;
        }
        const auto& captures = lambda_stack_.back().info->captures;
        return std::ranges::none_of(captures,
                                    [&](const auto& c) { return c.var == &var && c.by_ref; });
    }

    // 検査中のラムダが自身（struct の値）をコピーしてキャプチャしているなら true。class の
    // オブジェクトは共有するので、ラムダの中でも書き換えられる。
    [[nodiscard]] bool this_captured_by_copy() const {
        return !lambda_stack_.empty() && function_ != nullptr && function_->owner() != nullptr &&
               !function_->owner()->is_class();
    }

    [[nodiscard]] static ReadOnly captured_this(Span span) {
        return ReadOnly{
            .span = span,
            .what = i18n::tr("ラムダがキャプチャした `this`（struct の値のコピー）"),
            .declared = std::nullopt,
            .is_capture = true,
        };
    }

    // 検査中の関数が、field を持つ class / struct のコンストラクタなら true（const のフィールドに
    // 代入できる）。
    [[nodiscard]] bool initializing_field(const Field& field) const {
        return function_ != nullptr && function_->is_constructor() &&
               function_->owner() == &field.owner() && lambda_stack_.empty();
    }

    [[nodiscard]] static ReadOnly const_field(Span span, const Field& field) {
        return ReadOnly{
            .span = span,
            .what = i18n::format("const のフィールド `{}`", field.name()),
            .declared = field.decl().name.span,
        };
    }

    // e（検査済みの式）が書き換えられない値の一部なら、その大元。一時的な値（関数の戻り値など）
    // は書き換えてよい。
    std::optional<ReadOnly> read_only_root(const ast::Expr* e) const {
        e = strip_parens(e);
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(e)) {
            const std::optional<Symbol> symbol = result_.symbol_of(*name);
            if (!symbol) {
                return std::nullopt;
            }
            if (const auto* const* var = std::get_if<const Variable*>(&*symbol)) {
                if (captured_by_copy(**var)) {
                    return ReadOnly{
                        .span = name->span(),
                        .what =
                            i18n::format("ラムダがキャプチャした変数 `{}`", (*var)->name().name),
                        .declared = (*var)->name().span,
                        .is_capture = true,
                    };
                }
                if ((*var)->is_const()) {
                    return ReadOnly{
                        .span = name->span(),
                        .what = i18n::format("const 変数 `{}`", (*var)->name().name),
                        .declared = (*var)->name().span,
                    };
                }
                if ((*var)->is_param() && !(*var)->is_ref()) {
                    return ReadOnly{
                        .span = name->span(),
                        .what = i18n::format("引数 `{}`", (*var)->name().name),
                        .declared = (*var)->name().span,
                        .is_param = true,
                    };
                }
                return std::nullopt;
            }
            const auto* const* field = std::get_if<const Field*>(&*symbol);
            if (field != nullptr && (*field)->is_const() && !initializing_field(**field)) {
                return const_field(name->span(), **field);
            }
            if (field != nullptr && !(*field)->is_static() && function_ != nullptr &&
                function_->is_const()) {
                return ReadOnly{
                    .span = name->span(),
                    .what = i18n::tr("const メソッドの中の `this`"),
                    .declared = std::nullopt,
                };
            }
            if (field != nullptr && !(*field)->is_static() && this_captured_by_copy()) {
                return captured_this(name->span());
            }
            return std::nullopt;
        }
        if (ast::isa<ast::ThisExpr>(*e)) {
            if (this_captured_by_copy() && !function_->is_const()) {
                return captured_this(e->span());
            }
            if (function_ != nullptr && function_->is_const()) {
                return ReadOnly{
                    .span = e->span(),
                    .what = i18n::tr("const メソッドの中の `this`"),
                    .declared = std::nullopt,
                };
            }
            return std::nullopt;
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(e)) {
            const std::optional<Member> m = result_.member_of(*member);
            if (m && member_is_static(*m)) {
                return std::nullopt;
            }
            const auto* const* field = m ? std::get_if<const Field*>(&*m) : nullptr;
            if (field != nullptr && (*field)->is_const() &&
                !(ast::isa<ast::ThisExpr>(*strip_parens(member->object())) &&
                  initializing_field(**field))) {
                return const_field(member->member().span, **field);
            }
            return read_only_receiver(member->object());
        }
        if (const auto* index = ast::dyn_cast<ast::IndexExpr>(e)) {
            const auto object = result_.type_of(*index->object());
            if (object && object->kind() == TypeKind::Slice) {
                return ReadOnly{.span = index->span(), .what = "Slice", .declared = std::nullopt};
            }
            if (object && object->kind() == TypeKind::SpanView) {
                return std::nullopt;
            }
            return read_only_root(index->object());
        }
        if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(e);
            unary != nullptr && unary->op() == ast::UnaryOp::Deref) {
            // `*const T` の指す値は書き換えられない（ポインタの変数が const かどうかは関係ない）
            const std::optional<Type> pointer = result_.type_of(*unary->operand());
            if (pointer && pointer->is_const_pointer()) {
                return ReadOnly{
                    .span = unary->operand()->span(),
                    .what = i18n::format("{} の指す値", quoted(*pointer)),
                    .declared = std::nullopt,
                };
            }
        }
        return std::nullopt;
    }

    // e（検査済みの式）の指す値の中身（フィールド）を書き換えられないなら、その大元。
    // class のオブジェクトは変数が const でも中身を書き換えられる（docs/spec.md §4.5）。
    // 書き換えられないのは、const メソッドの中の this だけ。
    std::optional<ReadOnly> read_only_receiver(const ast::Expr* e) const {
        const std::optional<Type> type = result_.type_of(*e);
        if (!type || !type->is_class()) {
            return read_only_root(e);
        }
        if (ast::isa<ast::ThisExpr>(*strip_parens(e)) && function_ != nullptr &&
            function_->is_const()) {
            return ReadOnly{
                .span = e->span(),
                .what = i18n::tr("const メソッドの中の `this`"),
                .declared = std::nullopt,
            };
        }
        return std::nullopt;
    }

    // 書き換えられない値を書き換えようとしていることを報告する。method は、自身を書き換える
    // メソッドを呼んだときのメソッド名。
    void report_read_only(const ReadOnly& ro, Span target, const ast::Identifier* method) {
        // `x` のように ` で終わる説明の後ろにだけ空白を入れる
        const std::string_view sep = spaced_after(ro.what);
        auto d = Diagnostic::error(
            Code::AssignToReadOnly,
            method == nullptr
                ? i18n::format("{}{}は書き換えられない", ro.what, sep)
                : i18n::format("{}{}に対して、自身を書き換えるメソッド `{}` は呼べない", ro.what,
                               sep, method->name));
        d.primary(method == nullptr ? target : method->span,
                  method == nullptr ? i18n::tr("読み取り専用の値を書き換えている")
                                    : i18n::tr("このメソッドは const ではない"));
        if (ro.span != target || method != nullptr) {
            d.secondary(ro.span, i18n::tr("読み取り専用"));
        }
        if (ro.declared) {
            const char* label = i18n::tr("ここで const として宣言している");
            if (ro.is_capture) {
                label = i18n::tr("ここで宣言している");
            } else if (ro.is_param) {
                label = i18n::tr("ここで引数として宣言している");
            }
            d.secondary(*ro.declared, label);
        }
        if (ro.is_capture) {
            d.note(i18n::tr(
                "ラムダは外側の変数の値をコピーしてキャプチャするので、書き換えても外側の変数"
                "は変わらない（class のオブジェクトの中身は共有するので書き換えられる）"));
            d.help(i18n::tr(
                "外側の変数を書き換えるなら `[ref x]` でキャプチャする。状態を共有するなら "
                "class に入れる"));
        } else if (ro.is_param) {
            d.note(i18n::tr("`ref` の付かない引数は読み取り専用"));
            d.help(i18n::tr("書き換えたいなら、ローカル変数にコピーしてから使う"));
        } else if (method != nullptr) {
            d.note(i18n::tr("`const` の付いていないメソッドは自身を書き換える"));
        }
        report(std::move(d));
    }

    // 代入先として使う式を調べる。代入できなければ報告して nullopt。
    // reads が true なら（複合代入・++ / --）、今の値も読む。
    std::optional<Place> check_place(const ast::Expr* target, bool reads) {
        const ast::Expr* inner = strip_parens(target);
        std::optional<Place> place;
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(inner)) {
            place = place_of_name(*name, reads);
        } else if (const auto* member = ast::dyn_cast<ast::MemberExpr>(inner)) {
            place = place_of_member(*member);
        } else if (const auto* index = ast::dyn_cast<ast::IndexExpr>(inner)) {
            place = place_of_index(*index);
        } else if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(inner);
                   unary != nullptr && unary->op() == ast::UnaryOp::Deref) {
            // `*p = v`（unsafe の中だけ）
            const Type type = check_deref(*unary);
            if (!type.is_error()) {
                place = Place{.type = type, .var = nullptr, .declared = std::nullopt};
            }
        } else {
            const Type type = check_expr(target, std::nullopt);
            if (!type.is_error()) {
                report(
                    Diagnostic::error(Code::InvalidAssignmentTarget,
                                      i18n::tr("この式には代入できない"))
                        .primary(target->span(), i18n::tr("代入できるのは変数とフィールドだけ")));
            }
            return std::nullopt;
        }
        for (const ast::Expr* e = target; e != nullptr;) {
            record(e, place ? place->type : Type{TypeKind::Error});
            const auto* paren = ast::dyn_cast<ast::ParenExpr>(e);
            e = paren != nullptr ? paren->inner() : nullptr;
        }
        if (!place) {
            return std::nullopt;
        }
        if (const std::optional<ReadOnly> ro = read_only_root(inner)) {
            report_read_only(*ro, inner->span(), nullptr);
        }
        return place;
    }

    std::optional<Place> place_of_name(const ast::NameExpr& name, bool reads) {
        const Entry* entry = lookup(name.name());
        if (entry == nullptr) {
            report_undefined(name);
            return std::nullopt;
        }
        result_.symbols_.insert_or_assign(&name, entry->symbol);
        if (const auto* const* var = std::get_if<const Variable*>(&entry->symbol)) {
            if (reads) {
                check_read(name, **var);
                check_not_moved(name, **var);
            }
            note_variable_use(name, **var);
            return Place{
                .type = (*var)->type(),
                .var = *var,
                .declared = (*var)->name().span,
            };
        }
        if (const auto* const* field = std::get_if<const Field*>(&entry->symbol)) {
            if (!check_implicit_this(name.name(), i18n::format("フィールド `{}`", name.name().name),
                                     **field)) {
                return std::nullopt;
            }
            return Place{
                .type = (*field)->type(),
                .var = nullptr,
                .declared = (*field)->decl().type->span(),
                .this_field = (*field)->is_static() ? nullptr : *field,
                .is_weak = (*field)->is_weak(),
            };
        }
        const std::string_view what = std::holds_alternative<const Struct*>(entry->symbol)
                                          ? i18n::tr("型")
                                          : i18n::tr("関数");
        report(Diagnostic::error(Code::InvalidAssignmentTarget,
                                 i18n::format("{} `{}` には代入できない", what, name.name().name))
                   .primary(name.span(), i18n::tr("代入できるのは変数とフィールドだけ")));
        return std::nullopt;
    }

    std::optional<Place> place_of_member(const ast::MemberExpr& member) {
        if (member.is_optional()) {
            check_member(member, true);
            report(Diagnostic::error(Code::InvalidAssignmentTarget,
                                     i18n::tr("`?.` の式には代入できない"))
                       .primary(member.span())
                       .help(i18n::tr(
                           "`if (T x = opt) { x.f = ...; }` のように取り出してから代入する")));
            return std::nullopt;
        }
        const Type type = check_member(member, true);
        if (type.is_error()) {
            return std::nullopt;
        }
        if (result_.tuple_field_of(member)) {
            report(Diagnostic::error(Code::AssignToReadOnly,
                                     i18n::tr("タプルの要素は書き換えられない"))
                       .primary(member.span())
                       .help(i18n::tr("新しいタプルを作って変数ごと入れ替える")));
            return std::nullopt;
        }
        if (result_.builtin_member_of(member)) {
            report(Diagnostic::error(Code::AssignToReadOnly,
                                     i18n::format("`{}` は書き換えられない", member.member().name))
                       .primary(member.member().span, i18n::tr("読み取り専用のメンバ")));
            return std::nullopt;
        }
        if (result_.enum_case_of(member) != nullptr) {
            report(Diagnostic::error(Code::InvalidAssignmentTarget,
                                     i18n::tr("enum のケースには代入できない"))
                       .primary(member.span(), i18n::tr("代入できるのは変数とフィールドだけ")));
            return std::nullopt;
        }
        const std::optional<Member> m = result_.member_of(member);
        const auto* const* field = m ? std::get_if<const Field*>(&*m) : nullptr;
        if (field == nullptr) {
            return std::nullopt;
        }
        // 一時的な値（関数の戻り値など）のフィールドには代入できない。class のオブジェクトは
        // 参照なので、一時的な値から辿ってもオブジェクトそのものを書き換えられる
        const std::optional<Type> object = result_.type_of(*member.object());
        if (!(*field)->is_static() && !(object && object->is_class()) &&
            !is_place_expr(member.object())) {
            report(Diagnostic::error(Code::InvalidAssignmentTarget,
                                     i18n::tr("一時的な値のフィールドには代入できない"))
                       .primary(member.span())
                       .help(i18n::tr("値をいったん変数に入れてから書き換える")));
            return std::nullopt;
        }
        const bool via_this =
            !(*field)->is_static() && ast::isa<ast::ThisExpr>(*strip_parens(member.object()));
        return Place{
            .type = type,
            .var = nullptr,
            .declared = (*field)->decl().type->span(),
            .this_field = via_this ? *field : nullptr,
            .is_weak = (*field)->is_weak(),
        };
    }

    std::optional<Place> place_of_index(const ast::IndexExpr& index) {
        const Type type = check_index(index);
        if (type.is_error()) {
            return std::nullopt;
        }
        // 一時的な値（関数の戻り値など）の要素には代入できない
        if (!is_place_expr(index.object())) {
            report(Diagnostic::error(Code::InvalidAssignmentTarget,
                                     i18n::tr("一時的な値の要素には代入できない"))
                       .primary(index.span())
                       .help(i18n::tr("値をいったん変数に入れてから書き換える")));
            return std::nullopt;
        }
        return Place{.type = type, .var = nullptr, .declared = std::nullopt};
    }

    // 変数・フィールド・this のように、名前の付いた場所を指す式なら true。
    bool is_place_expr(const ast::Expr* e) const {
        e = strip_parens(e);
        if (ast::isa<ast::ThisExpr>(*e)) {
            return true;
        }
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(e)) {
            const std::optional<Symbol> symbol = result_.symbol_of(*name);
            return symbol && (std::holds_alternative<const Variable*>(*symbol) ||
                              std::holds_alternative<const Field*>(*symbol));
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(e)) {
            const std::optional<Member> m = result_.member_of(*member);
            if (m && member_is_static(*m)) {
                return true;
            }
            // class のオブジェクトのフィールドは、一時的な値から辿っても書き換えられる
            const std::optional<Type> object = result_.type_of(*member->object());
            if (object && object->is_class()) {
                return true;
            }
            return is_place_expr(member->object());
        }
        if (const auto* index = ast::dyn_cast<ast::IndexExpr>(e)) {
            return is_place_expr(index->object());
        }
        if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(e)) {
            return unary->op() == ast::UnaryOp::Deref;
        }
        return false;
    }

    // unsafe の中なら true。外なら what（「`&` でのアドレスの取得」など）を報告して false。
    bool require_unsafe(Span at, std::string_view what) {
        if (unsafe_depth_ > 0) {
            return true;
        }
        report(
            Diagnostic::error(Code::RequiresUnsafe,
                              i18n::format("{}は `unsafe` の中でしか使えない", what))
                .primary(at)
                .help(i18n::tr("`unsafe { ... }` で囲む（安全であることは書いた人が保証する）")));
        return false;
    }

    // 呼ぶ側が unsafe の中でなければならない関数なら true。`unsafe` を付けた関数と、生ポインタを
    // 受け取る・返す C++ の関数（docs/spec.md §5.8、§9.2）。
    static bool requires_unsafe(const Function& fn) {
        if (fn.decl().is_unsafe()) {
            return true;
        }
        if (!fn.is_extern()) {
            return false;
        }
        return fn.return_type().is_pointer() ||
               std::ranges::any_of(fn.params(),
                                   [](const Variable* p) { return p->type().is_pointer(); });
    }

    // fn の呼び出しが unsafe の中にあることを確かめる。
    void check_unsafe_call(const Function& fn, Span at) {
        if (!requires_unsafe(fn)) {
            return;
        }
        const std::string name =
            fn.is_constructor() ? std::string{fn.owner()->name()} : std::string{fn.name()};
        if (fn.decl().is_unsafe()) {
            require_unsafe(at, i18n::format("unsafe 関数 `{}` の呼び出し", name));
        } else {
            require_unsafe(at,
                           i18n::format("生ポインタを受け渡す C++ の関数 `{}` の呼び出し", name));
        }
    }

    // `&x` の x にできる式（変数・フィールド・`*p`）なら true。
    bool is_addressable(const ast::Expr* e) const {
        e = strip_parens(e);
        if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(e)) {
            return unary->op() == ast::UnaryOp::Deref;
        }
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(e)) {
            const std::optional<Symbol> symbol = result_.symbol_of(*name);
            return symbol && (std::holds_alternative<const Variable*>(*symbol) ||
                              std::holds_alternative<const Field*>(*symbol));
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(e)) {
            const std::optional<Member> m = result_.member_of(*member);
            return !member->is_optional() && m && std::holds_alternative<const Field*>(*m) &&
                   !std::get<const Field*>(*m)->is_weak() && is_place_expr(member);
        }
        return false;
    }

    // `&x`（unsafe の中だけ）。書き換えられない値なら `*const T`、そうでなければ `*T`。
    Type check_addr_of(const ast::UnaryExpr& expr) {
        const Type type = check_expr(expr.operand(), std::nullopt);
        if (type.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        require_unsafe(expr.span(), i18n::tr("`&` でのアドレスの取得"));
        if (!is_addressable(expr.operand())) {
            report(
                Diagnostic::error(Code::InvalidPointer,
                                  i18n::tr("`&` でアドレスを取れるのは変数・フィールド・`*p` だけ"))
                    .primary(expr.operand()->span(), i18n::tr("一時的な値のアドレスは取れない"))
                    .help(i18n::tr("値をいったん変数に入れてから、そのアドレスを取る")));
            return record(&expr, TypeKind::Error);
        }
        const bool is_const = read_only_root(expr.operand()).has_value();
        return record(&expr, result_.pointer_type(type, is_const));
    }

    // `*p`（unsafe の中だけ）。型は p の指す先の型。
    Type check_deref(const ast::UnaryExpr& expr) {
        const Type type = check_expr(expr.operand(), std::nullopt);
        if (type.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        require_unsafe(expr.span(), i18n::tr("`*` での参照外し"));
        if (!type.is_pointer()) {
            report(Diagnostic::error(Code::InvalidPointer,
                                     i18n::format("`*` で参照外しできるのは生ポインタだけだが、{} "
                                                  "の値",
                                                  quoted(type)))
                       .primary(expr.operand()->span(),
                                i18n::format("この式の型は {}", quoted(type))));
            return record(&expr, TypeKind::Error);
        }
        if (type.element().is_void()) {
            report(Diagnostic::error(Code::InvalidPointer,
                                     i18n::format("{} は参照外しできない", quoted(type)))
                       .primary(expr.operand()->span())
                       .help(i18n::tr(
                           "`cast<*u8>(p)` のように、指す先の型のあるポインタに変換してから使う")));
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, type.element());
    }

    // `cast<T>(x)`（unsafe の中だけ）。ポインタどうしと、ポインタと整数の間で変換する。
    Type check_cast(const ast::CallExpr& expr, const ast::NameExpr& callee) {
        if (callee.type_args().size() != 1) {
            report(Diagnostic::error(Code::InvalidConversion, i18n::tr("`cast` には型を 1 つ書く"))
                       .primary(callee.span())
                       .help(i18n::tr("`cast<*u8>(p)` のように書く")));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const Type target = resolve_type(callee.type_args().front());
        if (!reject_named_args(expr, "cast") || !check_arg_count(expr, "cast", 1, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const ast::Expr* arg = expr.args().front();
        const Type from =
            check_expr(arg, target.is_integer() ? std::optional<Type>{target} : std::nullopt);
        if (from.is_error() || target.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        require_unsafe(expr.span(), i18n::tr("`cast` での変換"));
        const bool ok = (from.is_pointer() && (target.is_pointer() || target.is_integer())) ||
                        (from.is_integer() && target.is_pointer());
        if (!ok) {
            report(Diagnostic::error(Code::InvalidConversion,
                                     i18n::format("`cast` で {} を {} に変換できない", quoted(from),
                                                  quoted(target)))
                       .primary(arg->span(), i18n::format("この式の型は {}", quoted(from)))
                       .note(i18n::tr(
                           "`cast` で変換できるのは、ポインタどうしと、ポインタと整数の間だけ"))
                       .help(i18n::tr("数値の変換は `i64(x)` のように書く")));
            return record(&expr, TypeKind::Error);
        }
        result_.conversions_.insert_or_assign(&expr, target);
        return record(&expr, target);
    }

    Type check_unary(const ast::UnaryExpr& expr, std::optional<Type> hint) {
        const ast::UnaryOp op = expr.op();
        switch (op) {
            case ast::UnaryOp::AddrOf:
                return check_addr_of(expr);
            case ast::UnaryOp::Deref:
                return check_deref(expr);
            case ast::UnaryOp::PreInc:
            case ast::UnaryOp::PreDec:
            case ast::UnaryOp::PostInc:
            case ast::UnaryOp::PostDec: {
                const std::optional<Place> place = check_place(expr.operand(), true);
                if (!place) {
                    return record(&expr, TypeKind::Error);
                }
                const Type type = place->type;
                if (!type.is_error() && !type.is_integer()) {
                    report_invalid_operand(expr.operand(), ast::op_spelling(op), type);
                    return record(&expr, TypeKind::Error);
                }
                return record(&expr, type);
            }
            case ast::UnaryOp::Neg: {
                Type type = TypeKind::Error;
                const ast::Expr* stripped = strip_parens(expr.operand());
                if (const auto* lit = ast::dyn_cast<ast::IntegerLiteralExpr>(stripped)) {
                    // 符号なしの型になるなら、範囲ではなく `-` を使ったことを報告する
                    const bool negated = !integer_literal_type(*lit, hint).is_unsigned_integer();
                    type = check_integer_literal(*lit, hint, negated);
                } else if (const auto* flit = ast::dyn_cast<ast::FloatLiteralExpr>(stripped)) {
                    type = check_float_literal(*flit, hint, true);
                } else {
                    type = check_expr(expr.operand(), hint);
                }
                if (stripped != expr.operand()) {
                    for (const ast::Expr* e = expr.operand(); e != stripped;) {
                        record(e, type);
                        e = ast::cast<ast::ParenExpr>(e)->inner();
                    }
                }
                if (type.is_error()) {
                    return record(&expr, TypeKind::Error);
                }
                if (const Struct* st = type.as_struct()) {
                    const Function* method = st->find_operator(ast::OverloadableOp::Sub, 0);
                    if (method == nullptr) {
                        report_missing_operator(expr.operand(), "-", type);
                        return record(&expr, TypeKind::Error);
                    }
                    result_.operators_.insert_or_assign(&expr, method);
                    return record(&expr, method->return_type());
                }
                if (!type.is_signed_integer() && !type.is_float()) {
                    auto d =
                        Diagnostic::error(Code::InvalidOperandType,
                                          i18n::format("単項の `-` は {} に使えない", quoted(type)))
                            .primary(expr.operand()->span(),
                                     i18n::format("この式の型は {}", quoted(type)));
                    if (type.is_unsigned_integer()) {
                        d.note(i18n::tr("単項の `-` は符号付きの整数型と浮動小数型にだけ使える"));
                    }
                    report(std::move(d));
                    return record(&expr, TypeKind::Error);
                }
                return record(&expr, type);
            }
            case ast::UnaryOp::Not: {
                const Type type = check_expr(expr.operand(), std::nullopt);
                if (!type.is_error() && !type.is_bool()) {
                    report_invalid_operand(expr.operand(), "!", type);
                    return record(&expr, TypeKind::Error);
                }
                return record(&expr, type);
            }
            case ast::UnaryOp::BitNot: {
                const Type type = check_expr(expr.operand(), hint);
                if (!type.is_error() && !type.is_integer()) {
                    report_invalid_operand(expr.operand(), "~", type);
                    return record(&expr, TypeKind::Error);
                }
                return record(&expr, type);
            }
        }
        return record(&expr, TypeKind::Error);
    }

    // 浮動小数にも使える二項演算なら true（+ - * / だけ。% とビット演算は整数だけ）。
    static bool allows_float(ast::BinaryOp op) {
        switch (op) {
            case ast::BinaryOp::Add:
            case ast::BinaryOp::Sub:
            case ast::BinaryOp::Mul:
            case ast::BinaryOp::Div:
                return true;
            default:
                return false;
        }
    }

    // 二項演算子に当たる演算子オーバーロード。オーバーロードできない演算子なら nullopt。
    static std::optional<ast::OverloadableOp> overloadable(ast::BinaryOp op) {
        switch (op) {
            case ast::BinaryOp::Add:
                return ast::OverloadableOp::Add;
            case ast::BinaryOp::Sub:
                return ast::OverloadableOp::Sub;
            case ast::BinaryOp::Mul:
                return ast::OverloadableOp::Mul;
            case ast::BinaryOp::Div:
                return ast::OverloadableOp::Div;
            case ast::BinaryOp::Rem:
                return ast::OverloadableOp::Rem;
            case ast::BinaryOp::Eq:
                return ast::OverloadableOp::Eq;
            case ast::BinaryOp::Ne:
                return ast::OverloadableOp::Ne;
            case ast::BinaryOp::Lt:
                return ast::OverloadableOp::Lt;
            case ast::BinaryOp::Le:
                return ast::OverloadableOp::Le;
            case ast::BinaryOp::Gt:
                return ast::OverloadableOp::Gt;
            case ast::BinaryOp::Ge:
                return ast::OverloadableOp::Ge;
            default:
                return std::nullopt;
        }
    }

    // 左辺の型 lhs の struct に定義された、二項演算子 op のメソッド。
    static const Function* binary_operator(Type lhs, ast::BinaryOp op) {
        const Struct* st = lhs.as_struct();
        const std::optional<ast::OverloadableOp> oop = overloadable(op);
        if (st == nullptr || !oop) {
            return nullptr;
        }
        return st->find_operator(*oop, 1);
    }

    void report_missing_operator(const ast::Expr* operand, std::string_view op, Type type) {
        report(Diagnostic::error(Code::InvalidOperandType,
                                 i18n::format("`{}` は {} に使えない", op, quoted(type)))
                   .primary(operand->span(), i18n::format("この式の型は {}", quoted(type)))
                   .help(i18n::format("`{}` に `operator{}` を定義すると使える", type.name(), op)));
    }

    // 演算子オーバーロードを呼ぶ二項演算。method の引数の型に右辺を合わせる。
    Type check_operator_call(const ast::Expr& expr, const Function& method, const ast::Expr* rhs,
                             Type r) {
        const Variable* param = method.params().front();
        require_type(rhs, r, param->type(), method.decl().params().front().type->span());
        result_.operators_.insert_or_assign(&expr, &method);
        return record(&expr, method.return_type());
    }

    void report_invalid_operand(const ast::Expr* operand, std::string_view op, Type type) {
        report(Diagnostic::error(Code::InvalidOperandType,
                                 i18n::format("`{}` は {} に使えない", op, quoted(type)))
                   .primary(operand->span(), i18n::format("この式の型は {}", quoted(type))));
    }

    // 二項演算の両辺の型を決める。片方だけがサフィックスのない整数リテラルなら、
    // もう一方を先に調べて、その型をリテラルの型にする。
    std::pair<Type, Type> check_operands(const ast::Expr* lhs, const ast::Expr* rhs,
                                         std::optional<Type> hint, ast::BinaryOp op) {
        if (is_untyped_integer(lhs) && is_untyped_integer(rhs) &&
            (has_float_literal(lhs) || has_float_literal(rhs)) && !(hint && hint->is_float())) {
            // `1 + 2.5` は両辺とも f64 にする
            hint = Type{TypeKind::F64};
        }
        // `T?` と比べるリテラルは T にする（`opt == 1`）
        const auto value_type = [](Type t) { return t.is_optional() ? t.element() : t; };
        if (is_untyped_integer(lhs) && !is_untyped_integer(rhs)) {
            // リテラルだけの式は変数を読み書きしないので、先に右辺を調べても結果は変わらない
            const Type r = check_expr(rhs, hint);
            const Type l = check_expr(
                lhs, value_type(r).is_numeric() ? std::optional<Type>{value_type(r)} : hint);
            return {l, r};
        }
        const Type l = check_expr(lhs, hint);
        if (const Function* method = binary_operator(l, op)) {
            // 演算子オーバーロードなら、右辺は引数の型に合わせる（`v * 2.0` の 2.0 など）
            return {l, check_expr(rhs, method->params().front()->type())};
        }
        const Type r =
            check_expr(rhs, value_type(l).is_numeric() ? std::optional<Type>{value_type(l)} : hint);
        return {l, r};
    }

    // 両辺の型が同じでなければ報告して false。
    bool require_same(const ast::BinaryExpr& expr, Type l, Type r) {
        if (l == r) {
            return true;
        }
        report(Diagnostic::error(Code::TypeMismatch,
                                 i18n::format("`{}` の両辺の型が違う", ast::op_spelling(expr.op())))
                   .primary(expr.rhs()->span(), i18n::format("この式の型は {}", quoted(r)))
                   .secondary(expr.lhs()->span(), i18n::format("この式の型は {}", quoted(l)))
                   .note(i18n::tr("暗黙の型変換はしないので、両辺を同じ型にする")));
        return false;
    }

    static bool is_null_literal(const ast::Expr* expr) {
        return ast::isa<ast::NullLiteralExpr>(*strip_parens(expr));
    }

    // `a ?? b`。a は `T?` の値で、値があれば中の値、なければ b（このときだけ評価する）。
    // b が T なら結果は T、b が `T?` なら結果は `T?`。
    Type check_coalesce(const ast::BinaryExpr& expr, std::optional<Type> hint) {
        const Type l = check_expr(
            expr.lhs(), hint ? std::optional<Type>{result_.optional_type(*hint)} : std::nullopt);
        // 右辺は評価されないことがあるので、右辺の中での代入は後に残さない
        const FlowState after_lhs = flow_;
        const Type r = check_expr(expr.rhs(), l.is_optional() ? std::optional<Type>{l} : hint);
        flow_ = FlowState::join(after_lhs, flow_);
        if (l.is_error() || r.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        if (!l.is_optional()) {
            report(
                Diagnostic::error(
                    Code::InvalidOperandType,
                    i18n::format("`??` の左辺は `T?` の値でなければならないが、{} の値", quoted(l)))
                    .primary(expr.lhs()->span(), i18n::format("この式の型は {}", quoted(l))));
            return record(&expr, TypeKind::Error);
        }
        if (r != l && r != l.element()) {
            report(Diagnostic::error(Code::TypeMismatch,
                                     i18n::format("`??` の右辺は {} か {} の値でなければならない",
                                                  quoted(l.element()), quoted(l)))
                       .primary(expr.rhs()->span(), i18n::format("この式の型は {}", quoted(r)))
                       .secondary(expr.lhs()->span(), i18n::format("この式の型は {}", quoted(l))));
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, r);
    }

    // `x == null` / `x != null`。
    Type check_null_comparison(const ast::BinaryExpr& expr) {
        const bool null_on_left = is_null_literal(expr.lhs());
        const ast::Expr* value = null_on_left ? expr.rhs() : expr.lhs();
        const ast::Expr* null = null_on_left ? expr.lhs() : expr.rhs();
        const Type type =
            is_null_literal(value) ? Type{TypeKind::Error} : check_expr(value, std::nullopt);
        if (type.is_optional() || type.is_pointer() || type.is_c_function()) {
            check_expr(null, type);
            return record(&expr, TypeKind::Bool);
        }
        if (is_null_literal(value)) {
            check_expr(null, std::nullopt); // 型を決められないことを報告する
        } else if (!type.is_error()) {
            report(
                Diagnostic::error(
                    Code::InvalidOperandType,
                    i18n::format("`null` と比べられるのは `T?` の値と生ポインタだけだが、{} の値",
                                 quoted(type)))
                    .primary(value->span(), i18n::format("この式の型は {}", quoted(type)))
                    .note(i18n::format("{} の値は `null` にならない", quoted(type))));
        }
        return record(&expr, TypeKind::Error);
    }

    // `T?` の値を比べる `==` / `!=`。両辺が `T?`、または片方が T（`T?` に変換する）。
    // 大小の比較はできない。
    Type check_optional_comparison(const ast::BinaryExpr& expr, Type l, Type r) {
        const std::string_view spelling = ast::op_spelling(expr.op());
        if (expr.op() != ast::BinaryOp::Eq && expr.op() != ast::BinaryOp::Ne) {
            report_invalid_operand(l.is_optional() ? expr.lhs() : expr.rhs(), spelling,
                                   l.is_optional() ? l : r);
            return record(&expr, TypeKind::Error);
        }
        const Type optional = l.is_optional() ? l : r;
        const Type inner = optional.element();
        if (!(inner.is_numeric() || inner.is_char() || inner.is_bool() || inner.is_string())) {
            report_invalid_operand(l.is_optional() ? expr.lhs() : expr.rhs(), spelling, optional);
            return record(&expr, TypeKind::Error);
        }
        if (l == r) {
            return record(&expr, TypeKind::Bool);
        }
        if (l == inner) {
            result_.optional_wraps_.insert_or_assign(expr.lhs(), optional);
            return record(&expr, TypeKind::Bool);
        }
        if (r == inner) {
            result_.optional_wraps_.insert_or_assign(expr.rhs(), optional);
            return record(&expr, TypeKind::Bool);
        }
        require_same(expr, l, r);
        return record(&expr, TypeKind::Error);
    }

    // 生ポインタの比較。`==` / `!=` は unsafe の外でも、大小の比較は unsafe の中だけ。両辺は
    // 指す先の型が同じポインタ（`*T` と `*const T` は比べられる）。
    Type check_pointer_comparison(const ast::BinaryExpr& expr, Type l, Type r) {
        if (!l.is_pointer() || !r.is_pointer() || l.element() != r.element()) {
            require_same(expr, l, r);
            return record(&expr, TypeKind::Error);
        }
        if (expr.op() != ast::BinaryOp::Eq && expr.op() != ast::BinaryOp::Ne) {
            require_unsafe(expr.span(), i18n::tr("ポインタの大小の比較"));
        }
        return record(&expr, TypeKind::Bool);
    }

    // ポインタ演算（unsafe の中だけ）。`p + n` / `p - n`（n は整数）はポインタ、`p - q`（指す先の
    // 型が同じポインタ）は要素の数の差（isize）。
    Type check_pointer_arithmetic(const ast::BinaryExpr& expr, Type l, Type r) {
        const ast::BinaryOp op = expr.op();
        const std::string_view spelling = ast::op_spelling(op);
        if (!l.is_pointer() || (op != ast::BinaryOp::Add && op != ast::BinaryOp::Sub)) {
            report_invalid_operand(l.is_pointer() ? expr.lhs() : expr.rhs(), spelling,
                                   l.is_pointer() ? l : r);
            return record(&expr, TypeKind::Error);
        }
        require_unsafe(expr.span(), i18n::tr("ポインタ演算"));
        if (l.element().is_void()) {
            report(Diagnostic::error(Code::InvalidPointer,
                                     i18n::format("{} にはポインタ演算を使えない", quoted(l)))
                       .primary(expr.lhs()->span())
                       .help(i18n::tr(
                           "`cast<*u8>(p)` のように、指す先の型のあるポインタに変換してから使う")));
            return record(&expr, TypeKind::Error);
        }
        if (r.is_integer()) {
            return record(&expr, l);
        }
        if (op == ast::BinaryOp::Sub && r.is_pointer() && r.element() == l.element()) {
            return record(&expr, TypeKind::ISize);
        }
        report_invalid_operand(expr.rhs(), spelling, r);
        return record(&expr, TypeKind::Error);
    }

    Type check_binary(const ast::BinaryExpr& expr, std::optional<Type> hint) {
        const ast::BinaryOp op = expr.op();
        const std::string_view spelling = ast::op_spelling(op);
        switch (op) {
            case ast::BinaryOp::LogicalAnd:
            case ast::BinaryOp::LogicalOr: {
                const Type l = check_expr(expr.lhs(), std::nullopt);
                // 右辺は評価されないことがあるので、右辺の中での代入は後に残さない
                const FlowState after_lhs = flow_;
                const Type r = check_expr(expr.rhs(), std::nullopt);
                flow_ = FlowState::join(after_lhs, flow_);
                bool ok = !l.is_error() && !r.is_error();
                if (!l.is_error() && !l.is_bool()) {
                    report_invalid_operand(expr.lhs(), spelling, l);
                    ok = false;
                }
                if (!r.is_error() && !r.is_bool()) {
                    report_invalid_operand(expr.rhs(), spelling, r);
                    ok = false;
                }
                return record(&expr, ok ? TypeKind::Bool : TypeKind::Error);
            }
            case ast::BinaryOp::Shl:
            case ast::BinaryOp::Shr: {
                // 右辺（シフトする量）はどの整数型でもよい
                const Type l = check_expr(expr.lhs(), hint);
                const Type r = check_expr(expr.rhs(), std::nullopt);
                bool ok = !l.is_error() && !r.is_error();
                if (!l.is_error() && !l.is_integer()) {
                    report_invalid_operand(expr.lhs(), spelling, l);
                    ok = false;
                }
                if (!r.is_error() && !r.is_integer()) {
                    report_invalid_operand(expr.rhs(), spelling, r);
                    ok = false;
                }
                return record(&expr, ok ? l : Type{TypeKind::Error});
            }
            case ast::BinaryOp::Coalesce:
                return check_coalesce(expr, hint);
            case ast::BinaryOp::Eq:
            case ast::BinaryOp::Ne:
            case ast::BinaryOp::Lt:
            case ast::BinaryOp::Le:
            case ast::BinaryOp::Gt:
            case ast::BinaryOp::Ge: {
                const bool is_equality = op == ast::BinaryOp::Eq || op == ast::BinaryOp::Ne;
                if (is_equality && (is_null_literal(expr.lhs()) || is_null_literal(expr.rhs()))) {
                    return check_null_comparison(expr);
                }
                const auto [l, r] = check_operands(expr.lhs(), expr.rhs(), std::nullopt, op);
                if (l.is_error() || r.is_error()) {
                    return record(&expr, TypeKind::Error);
                }
                if (l.is_optional() || r.is_optional()) {
                    return check_optional_comparison(expr, l, r);
                }
                if (l.is_pointer() || r.is_pointer()) {
                    return check_pointer_comparison(expr, l, r);
                }
                if (l.is_struct()) {
                    if (const Function* method = binary_operator(l, op)) {
                        return check_operator_call(expr, *method, expr.rhs(), r);
                    }
                    report_missing_operator(expr.lhs(), spelling, l);
                    return record(&expr, TypeKind::Error);
                }
                const bool equality = op == ast::BinaryOp::Eq || op == ast::BinaryOp::Ne;
                const auto usable = [&](Type t) {
                    if (t.is_param()) {
                        // 型引数は制約 `Equatable` / `Comparable` があれば比べられる
                        return equality ? t.node()->equatable : t.node()->comparable;
                    }
                    return t.is_numeric() || t.is_char() || t.kind() == TypeKind::String ||
                           (equality && (t.is_bool() || is_simple_enum(t)));
                };
                bool ok = true;
                if (!usable(l)) {
                    report_invalid_operand(expr.lhs(), spelling, l);
                    ok = false;
                }
                if (!usable(r)) {
                    report_invalid_operand(expr.rhs(), spelling, r);
                    ok = false;
                }
                if (ok && !require_same(expr, l, r)) {
                    ok = false;
                }
                return record(&expr, ok ? TypeKind::Bool : TypeKind::Error);
            }
            case ast::BinaryOp::Add:
            case ast::BinaryOp::Sub:
            case ast::BinaryOp::Mul:
            case ast::BinaryOp::Div:
            case ast::BinaryOp::Rem:
            case ast::BinaryOp::BitAnd:
            case ast::BinaryOp::BitOr:
            case ast::BinaryOp::BitXor: {
                const auto [l, r] = check_operands(expr.lhs(), expr.rhs(), hint, op);
                if (l.is_error() || r.is_error()) {
                    return record(&expr, TypeKind::Error);
                }
                if (l.is_pointer() || r.is_pointer()) {
                    return check_pointer_arithmetic(expr, l, r);
                }
                if (l.is_struct()) {
                    if (const Function* method = binary_operator(l, op)) {
                        return check_operator_call(expr, *method, expr.rhs(), r);
                    }
                    report_missing_operator(expr.lhs(), spelling, l);
                    return record(&expr, TypeKind::Error);
                }
                const bool float_ok = allows_float(op);
                const auto usable = [&](Type t) {
                    return t.is_integer() || (float_ok && t.is_float()) ||
                           (op == ast::BinaryOp::Add && t.kind() == TypeKind::String);
                };
                bool ok = true;
                if (!usable(l)) {
                    report_invalid_operand(expr.lhs(), spelling, l);
                    ok = false;
                }
                if (!usable(r)) {
                    report_invalid_operand(expr.rhs(), spelling, r);
                    ok = false;
                }
                if (ok && !require_same(expr, l, r)) {
                    ok = false;
                }
                return record(&expr, ok ? l : Type{TypeKind::Error});
            }
        }
        return record(&expr, TypeKind::Error);
    }

    Type check_assign(const ast::AssignExpr& expr) {
        const ast::AssignOp op = expr.op();
        if (op == ast::AssignOp::Assign) {
            std::optional<Place> place;
            Type value = TypeKind::Error;
            if (ast::isa<ast::NameExpr>(*strip_parens(expr.target()))) {
                // 右辺を先に評価してから代入する（`x = x + 1` の右辺の x は代入前の値）。
                // 右辺の型のヒントにするため、代入先の型だけは先に引いておく。
                value = check_expr(expr.value(), peek_place_type(expr.target()));
                place = check_place(expr.target(), false);
            } else {
                // フィールドへの代入。代入先は変数を書き換えず関数も呼ばないので、先に調べても
                // 結果は変わらない（右辺の型のヒントにする）
                place = check_place(expr.target(), false);
                value = check_expr(expr.value(),
                                   place ? std::optional<Type>{place->type} : std::nullopt);
            }
            if (!place) {
                return record(&expr, TypeKind::Error);
            }
            require_type(expr.value(), value, place->type, place->declared);
            if (place->var != nullptr) {
                flow_.set_assigned(place->var->index(), true);
            }
            if (place->this_field != nullptr) {
                flow_.set_field_assigned(place->this_field->index());
            }
            return record(&expr, place->type);
        }

        const std::optional<Place> place = check_place(expr.target(), true);
        const bool is_shift = op == ast::AssignOp::ShlAssign || op == ast::AssignOp::ShrAssign;
        const ast::BinaryOp binary_op = ast::compound_binary_op(op);
        const Function* method = place ? binary_operator(place->type, binary_op) : nullptr;
        std::optional<Type> hint;
        if (method != nullptr) {
            hint = method->params().front()->type();
        } else if (place && !is_shift) {
            hint = place->type;
        }
        const Type value = check_expr(expr.value(), hint);
        if (!place || place->type.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        const Type type = place->type;
        if (type.is_pointer() &&
            (binary_op == ast::BinaryOp::Add || binary_op == ast::BinaryOp::Sub)) {
            // `p += n`（ポインタ演算。unsafe の中だけ）
            require_unsafe(expr.span(), i18n::tr("ポインタ演算"));
            if (type.element().is_void()) {
                report(
                    Diagnostic::error(Code::InvalidPointer,
                                      i18n::format("{} にはポインタ演算を使えない", quoted(type)))
                        .primary(expr.target()->span()));
                return record(&expr, TypeKind::Error);
            }
            if (!value.is_error() && !value.is_integer()) {
                report_invalid_operand(expr.value(), ast::op_spelling(op), value);
                return record(&expr, TypeKind::Error);
            }
            return record(&expr, type);
        }
        if (type.is_struct()) {
            // `v += w` は `v = v + w`
            if (method == nullptr) {
                report_missing_operator(expr.target(), ast::op_spelling(binary_op), type);
                return record(&expr, TypeKind::Error);
            }
            check_operator_call(expr, *method, expr.value(), value);
            if (method->return_type() != type && !method->return_type().is_error()) {
                report(
                    Diagnostic::error(
                        Code::TypeMismatch,
                        i18n::format("`operator{}` の戻り値の型が {} ではないので `{}` は使えない",
                                     ast::op_spelling(binary_op), quoted(type),
                                     ast::op_spelling(op)))
                        .primary(expr.span())
                        .secondary(method->decl().return_type()->span(),
                                   i18n::format("戻り値の型は {}", quoted(method->return_type()))));
                return record(&expr, TypeKind::Error);
            }
            return record(&expr, type);
        }
        const bool string_ok = type.kind() == TypeKind::String && binary_op == ast::BinaryOp::Add;
        if (!type.is_integer() && !(type.is_float() && allows_float(binary_op)) && !string_ok) {
            report_invalid_operand(expr.target(), ast::op_spelling(op), type);
            return record(&expr, TypeKind::Error);
        }
        if (is_shift) {
            if (!value.is_error() && !value.is_integer()) {
                report_invalid_operand(expr.value(), ast::op_spelling(op), value);
            }
        } else {
            require_type(expr.value(), value, type, place->declared);
        }
        return record(&expr, type);
    }

    // 名前で書いた代入先の型を調べる。代入の可否は check_place で検査する。
    std::optional<Type> peek_place_type(const ast::Expr* target) {
        const auto* name = ast::dyn_cast<ast::NameExpr>(strip_parens(target));
        if (name == nullptr) {
            return std::nullopt;
        }
        const Entry* entry = lookup(name->name());
        if (entry == nullptr) {
            return std::nullopt;
        }
        if (const auto* const* var = std::get_if<const Variable*>(&entry->symbol)) {
            return (*var)->type();
        }
        if (const auto* const* field = std::get_if<const Field*>(&entry->symbol)) {
            return (*field)->type();
        }
        return std::nullopt;
    }

    // 引数を、期待される型なしで調べる（呼び出す関数がわからないとき）。
    void check_args_without_types(const ast::CallExpr& expr) {
        for (const ast::Expr* arg : expr.args()) {
            check_arg_without_type(arg);
        }
    }

    // 引数を、期待される型なしで調べる。`ref x` なら x を調べる。
    void check_arg_without_type(const ast::Expr* arg) {
        if (const auto* ref = ast::dyn_cast<ast::RefExpr>(arg)) {
            record(ref, check_expr(ref->inner(), std::nullopt));
            return;
        }
        check_expr(arg, std::nullopt);
    }

    // `ref x` の x を調べる。書き換えられる変数かフィールドでなければ報告する。
    // 型（調べられなければ TypeKind::Error）を返す。
    Type check_ref_inner(const ast::RefExpr& ref) {
        const ast::Expr* inner = strip_parens(ref.inner());
        if (ast::isa<ast::IndexExpr>(*inner)) {
            check_expr(ref.inner(), std::nullopt);
            report(Diagnostic::error(Code::InvalidRefArgument,
                                     i18n::tr("リストの要素は ref で渡せない"))
                       .primary(ref.inner()->span())
                       .note(i18n::tr(
                           "呼び出した先でリストを書き換えると、要素を指す参照が無効になりうる"))
                       .help(i18n::tr("要素を変数に入れて ref で渡し、後でリストに書き戻す")));
            return record(&ref, TypeKind::Error);
        }
        if (!ast::isa<ast::NameExpr>(*inner) && !ast::isa<ast::MemberExpr>(*inner)) {
            const Type type = check_expr(ref.inner(), std::nullopt);
            if (!type.is_error()) {
                report(Diagnostic::error(Code::InvalidRefArgument,
                                         i18n::tr("ref で渡せるのは変数とフィールドだけ"))
                           .primary(ref.inner()->span(), i18n::tr("変数でもフィールドでもない"))
                           .note(i18n::tr("ref 引数は呼び出し元の変数を書き換える")));
            }
            return record(&ref, TypeKind::Error);
        }
        const std::optional<Place> place = check_place(ref.inner(), true);
        if (place && place->is_weak) {
            report(Diagnostic::error(Code::InvalidWeak,
                                     i18n::tr("`weak` のフィールドは ref で渡せない"))
                       .primary(ref.inner()->span())
                       .help(i18n::tr("値を変数に入れて ref で渡し、後でフィールドに書き戻す")));
            return record(&ref, TypeKind::Error);
        }
        return record(&ref, place ? place->type : Type{TypeKind::Error});
    }

    // 引数 1 つを、param に渡す値として調べる。
    // subst があれば、引数の型の中の型引数を置き換える。値の決まっていない型引数は、渡した値の
    // 型から決める（決められなければ報告する）。
    void check_arg(const ast::Expr* arg, const Variable& param, const ast::Param& decl,
                   Subst* subst = nullptr) {
        Type expected = subst != nullptr ? substitute(param.type(), *subst) : param.type();
        const bool open = subst != nullptr && has_unbound(expected, *subst);
        // 渡した値の型 actual から型引数を決めて、引数の型を求め直す
        const auto infer = [&](Type actual) {
            if (!open) {
                return true;
            }
            unify(param.type(), actual, *subst);
            expected = substitute(param.type(), *subst);
            if (has_unbound(expected, *subst)) {
                if (!actual.is_error()) {
                    report(
                        Diagnostic::error(Code::CannotInferType,
                                          i18n::format("引数 `{}` の型 {} の型引数を決められない",
                                                       param.name().name, quoted(param.type())))
                            .primary(arg->span()));
                }
                return false;
            }
            return true;
        };
        const auto* ref = ast::dyn_cast<ast::RefExpr>(arg);
        if (param.is_ref() && ref == nullptr) {
            check_expr(arg, std::nullopt);
            report(Diagnostic::error(
                       Code::InvalidRefArgument,
                       i18n::format("ref 引数 `{}` には `ref` を付けて渡す", param.name().name))
                       .primary(arg->span(), i18n::tr("`ref` がない"))
                       .secondary(decl.span, i18n::tr("ref 引数"))
                       .help(i18n::tr(
                           "呼び出し元の変数が書き換わることがわかるように、`ref x` と書く")));
            return;
        }
        if (ref != nullptr && !param.is_ref()) {
            check_expr(arg, open ? std::nullopt : std::optional{expected}); // `ref` を付けられない
            return;
        }
        if (ref != nullptr) {
            const Type type = check_ref_inner(*ref);
            if (!infer(type)) {
                return;
            }
            if (!type.is_error() && !expected.is_error() && type != expected) {
                report(Diagnostic::error(
                           Code::TypeMismatch,
                           i18n::format("ref 引数 `{}` の型は {} だが、{} の値を渡している",
                                        param.name().name, quoted(expected), quoted(type)))
                           .primary(ref->inner()->span(),
                                    i18n::format("この式の型は {}", quoted(type)))
                           .secondary(decl.type->span(), i18n::tr("ここで型を決めている"))
                           .note(i18n::tr("ref 引数には同じ型の変数しか渡せない")));
            }
            return;
        }
        std::optional<Type> hint = expected;
        if (open) {
            // ラムダには、型引数の値の決まっている部分だけを伝える
            hint = ast::isa<ast::LambdaExpr>(*strip_parens(arg))
                       ? std::optional{partial_function_hint(expected, *subst)}
                       : std::nullopt;
        }
        // escaping でない関数型の引数には、持ち出せないラムダ・引数を渡せる
        const ast::Expr* saved =
            std::exchange(scoped_ok_, param.is_non_escaping() ? strip_parens(arg) : nullptr);
        const Type type = check_expr(arg, hint);
        scoped_ok_ = saved;
        if (!infer(type)) {
            return;
        }
        if (param.is_const_ref() && type == expected) {
            return; // const ref 引数は値を借りるだけなので、所有権は移さない
        }
        require_type(arg, type, expected, decl.type->span());
    }

    // 関数型 type の、s で値の決まっていない型引数を含む引数・戻り値の型を TypeKind::Error に
    // した型（ラムダの hint にする）。関数型でなければ TypeKind::Error。
    Type partial_function_hint(Type type, const Subst& s) const {
        if (!type.is_function()) {
            return TypeKind::Error;
        }
        const auto part = [&](Type t) {
            return has_unbound(t, s) ? Type{TypeKind::Error} : substitute(t, s);
        };
        std::vector<Type> params;
        for (const Type param : type.params()) {
            params.push_back(part(param));
        }
        return result_.function_type(params, part(type.return_type()));
    }

    // 置かれた場所の型で値の型が決まる引数（サフィックスのない数値リテラル、null、
    // リストのリテラル、`Ok(...)` など）なら true。ジェネリックな関数の呼び出しでは、型引数を
    // ほかの引数から先に決めるため、後で調べる。
    static bool is_flexible_arg(const ast::Expr* arg) {
        arg = strip_parens(arg);
        if (literal_arg(arg)) {
            return true;
        }
        if (ast::isa<ast::ListLiteralExpr>(*arg) || ast::isa<ast::MapLiteralExpr>(*arg) ||
            ast::isa<ast::LambdaExpr>(*arg)) {
            return true;
        }
        if (const auto* call = ast::dyn_cast<ast::CallExpr>(arg)) {
            const auto* name = ast::dyn_cast<ast::NameExpr>(strip_parens(call->callee()));
            return name != nullptr && (name->name().name == "Ok" || name->name().name == "Err");
        }
        return false;
    }

    // `Ok(x)` / `Err(e)`。Result の型は置かれた場所から決める（hint）。
    Type check_result_construction(const ast::CallExpr& expr, std::string_view name,
                                   std::optional<Type> hint) {
        std::optional<Type> target = hint;
        if (target && target->is_optional()) {
            target = target->element();
        }
        if (!target || !target->is_result()) {
            if (!target || !target->is_error()) {
                report(
                    Diagnostic::error(Code::CannotInferType,
                                      i18n::format("`{}(...)` の Result の型を決められない", name))
                        .primary(expr.span())
                        .note(i18n::tr(
                            "`Ok(...)` / `Err(...)` は `Result<T, E>` の値が要る所にだけ書ける"))
                        .help(i18n::tr(
                            "`Result<int, string> r = Ok(1);` のように型の決まる所に書く")));
            }
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (!reject_named_args(expr, name)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const std::uint32_t index = name == "Ok" ? 0 : 1;
        const std::vector<Type> fields = result_fields(*target, index);
        if (expr.args().size() != fields.size()) {
            report(Diagnostic::error(
                       Code::ArgumentCountMismatch,
                       fields.empty()
                           ? i18n::format("{} の `Ok()` には値を渡さない", quoted(*target))
                           : i18n::format("`{}(...)` には値を 1 つ渡す", name))
                       .primary(expr.span()));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (!fields.empty()) {
            const ast::Expr* arg = expr.args().front();
            const Type value = check_expr(arg, fields.front());
            require_type(arg, value, fields.front(), std::nullopt);
        }
        result_.result_cases_.insert_or_assign(&expr, index);
        return record(&expr, *target);
    }

    // hint は置かれた場所から期待される型（`Ok(...)` / `Err(...)` の Result の型を決める）。
    Type check_call(const ast::CallExpr& expr, std::optional<Type> hint) {
        if (ast::isa<ast::SuperExpr>(*strip_parens(expr.callee()))) {
            return check_super_call(expr);
        }
        if (const auto* member = ast::dyn_cast<ast::MemberExpr>(strip_parens(expr.callee()))) {
            if (const Enum* en = enum_of_type_name(*member)) {
                return check_enum_construction(expr, *member, *en);
            }
            return check_method_call(expr, *member, hint);
        }
        const auto* callee = ast::dyn_cast<ast::NameExpr>(strip_parens(expr.callee()));
        if (callee == nullptr) {
            // その場で呼ぶラムダ `[ref x]() { ... }()` は持ち出さない
            const ast::Expr* saved = std::exchange(scoped_ok_, strip_parens(expr.callee()));
            const Type type = check_expr(expr.callee(), std::nullopt);
            scoped_ok_ = saved;
            if (type.is_function()) {
                return check_value_call(expr, type);
            }
            if (!type.is_error()) {
                report(Diagnostic::error(Code::NotCallable, i18n::tr("この式は呼び出せない"))
                           .primary(expr.callee()->span(), i18n::tr("呼び出せるのは関数だけ")));
            }
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }

        const Entry* entry = lookup(callee->name());
        if (entry == nullptr && callee->name().name == "cast") {
            return check_cast(expr, *callee);
        }
        if (entry == nullptr &&
            (callee->name().name == "Mutex" || callee->name().name == "Atomic" ||
             callee->name().name == "Channel")) {
            return check_sync_construction(expr, *callee, hint);
        }
        if (is_thread_name(callee->name().name, "scope")) {
            return check_thread_scope(expr);
        }
        if (!callee->type_args().empty()) {
            const auto* const* fn =
                entry != nullptr ? std::get_if<const Function*>(&entry->symbol) : nullptr;
            const auto* const* st =
                entry != nullptr ? std::get_if<const Struct*>(&entry->symbol) : nullptr;
            const bool generic =
                (fn != nullptr && (*fn)->is_generic()) || (st != nullptr && (*st)->is_generic());
            if (!generic) {
                report(
                    Diagnostic::error(Code::InvalidGeneric,
                                      i18n::format("`{}` は型引数を取らない", callee->name().name))
                        .primary(callee->span()));
                check_args_without_types(expr);
                return record(&expr, TypeKind::Error);
            }
        }
        if (entry == nullptr) {
            if (const std::optional<Type> target = builtin_type(callee->name().name)) {
                return check_conversion(expr, *target);
            }
            if (callee->name().name == "Ok" || callee->name().name == "Err") {
                return check_result_construction(expr, callee->name().name, hint);
            }
            report_undefined(*callee);
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        result_.symbols_.insert_or_assign(callee, entry->symbol);

        if (const auto* const* var = std::get_if<const Variable*>(&entry->symbol)) {
            if ((*var)->type().is_function() && callee->type_args().empty()) {
                const ast::Expr* saved = std::exchange(scoped_ok_, callee);
                const Type type = check_expr(expr.callee(), std::nullopt);
                scoped_ok_ = saved;
                return check_value_call(expr, type);
            }
            if ((*var)->type().is_error()) {
                check_args_without_types(expr);
                return record(&expr, TypeKind::Error);
            }
            report(Diagnostic::error(Code::NotCallable,
                                     i18n::format("変数 `{}` は呼び出せない", callee->name().name))
                       .primary(callee->span(), i18n::tr("関数ではない"))
                       .secondary((*var)->name().span, i18n::tr("ここで変数として宣言している")));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (const auto* const* field = std::get_if<const Field*>(&entry->symbol)) {
            if ((*field)->type().is_function() && callee->type_args().empty()) {
                const Type type = check_expr(expr.callee(), std::nullopt);
                if (type.is_error()) {
                    check_args_without_types(expr);
                    return record(&expr, TypeKind::Error);
                }
                return check_value_call(expr, type);
            }
            report(
                Diagnostic::error(Code::NotCallable, i18n::format("フィールド `{}` は呼び出せない",
                                                                  callee->name().name))
                    .primary(callee->span(), i18n::tr("関数ではない")));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (const auto* const* en = std::get_if<const Enum*>(&entry->symbol)) {
            report(Diagnostic::error(Code::NotCallable,
                                     i18n::format("enum `{}` は呼び出せない", (*en)->name()))
                       .primary(callee->span())
                       .help(i18n::format("値は `{}.ケースの名前` のように書く", (*en)->name())));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (const auto* const* st = std::get_if<const Struct*>(&entry->symbol)) {
            if ((*st)->is_interface()) {
                report(Diagnostic::error(
                           Code::InvalidInterface,
                           i18n::format("interface `{}` のオブジェクトは作れない", (*st)->name()))
                           .primary(callee->span())
                           .help(i18n::tr("interface を実装した class / struct の値を作る")));
                check_args_without_types(expr);
                return record(&expr, TypeKind::Error);
            }
            if ((*st)->is_class() || (*st)->is_extern()) {
                return check_construction(expr, **st, *callee, hint);
            }
            report(Diagnostic::error(Code::NotCallable,
                                     i18n::format("struct `{}` は呼び出せない", (*st)->name()))
                       .primary(callee->span())
                       .help(i18n::format("値を作るなら `{}{{...}}` と書く", (*st)->name())));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (const auto* builtin = std::get_if<BuiltinFunction>(&entry->symbol)) {
            if (*builtin == BuiltinFunction::Native) {
                return check_native_call(expr, native_overloads(*entry->native), nullptr,
                                         TypeKind::Error);
            }
            return check_println(expr, *builtin == BuiltinFunction::Print ? "print" : "println");
        }
        const Function& primary = *std::get<const Function*>(entry->symbol);
        if (primary.decl().is_constant()) {
            report(Diagnostic::error(Code::NotCallable,
                                     i18n::format("定数 `{}` は呼び出せない", primary.name()))
                       .primary(callee->span())
                       .help(i18n::format("値として `{}` と書く", primary.name())));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        Subst subst;
        if (primary.is_generic() &&
            !add_fn_type_params(subst, primary, callee->type_args(), callee->span())) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const Function* fn = resolve_call(expr, primary, subst.empty() ? nullptr : &subst, hint);
        if (fn == nullptr) {
            return record(&expr, TypeKind::Error);
        }
        result_.symbols_.insert_or_assign(callee, fn);
        check_unsafe_call(*fn, expr.span());
        // メソッドの中で書いた `length()`（`this.length()` の意味）
        if (fn->is_method() && !fn->is_static() && !check_implicit_this_call(callee->name(), *fn)) {
            return record(&expr, TypeKind::Error);
        }
        if (fn->is_generic() && !finish_type_args(expr, *fn, subst)) {
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, substitute(fn->return_type(), subst));
    }

    // `Mutex<T>(v)` / `Atomic<T>(v)` / `Channel<T>()`。型引数を書かなければ、置かれた場所の型か
    // 引数の型から決める。
    Type check_sync_construction(const ast::CallExpr& expr, const ast::NameExpr& callee,
                                 std::optional<Type> hint) {
        const std::string_view name = callee.name().name;
        TypeKind kind = TypeKind::Channel;
        ThreadCall call = ThreadCall::ChannelNew;
        if (name == "Mutex") {
            kind = TypeKind::Mutex;
            call = ThreadCall::MutexNew;
        } else if (name == "Atomic") {
            kind = TypeKind::Atomic;
            call = ThreadCall::AtomicNew;
        }
        const std::size_t arg_count = kind == TypeKind::Channel ? 0 : 1;
        if (!reject_named_args(expr, name) ||
            !check_arg_count(expr, name, arg_count, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        Type type = TypeKind::Error;
        if (!callee.type_args().empty()) {
            std::vector<Type> args;
            for (const ast::TypeExpr* arg : callee.type_args()) {
                args.push_back(require_copyable_part(resolve_type(arg), arg->span()));
            }
            type =
                make_sync_type(name, kind, args, callee.span(), callee.type_args().front()->span());
        } else if (hint && hint->kind() == kind) {
            type = *hint;
        } else if (kind == TypeKind::Channel) {
            report(Diagnostic::error(Code::CannotInferType,
                                     i18n::tr("`Channel` の要素の型を決められない"))
                       .primary(callee.span())
                       .help(i18n::tr("`Channel<int>()` のように型を書く")));
            return record(&expr, TypeKind::Error);
        } else {
            // 引数の型から決める（`Mutex(0)`）
            const ast::Expr* arg = expr.args().front();
            const Type value = check_expr(arg, std::nullopt);
            if (value.is_error()) {
                return record(&expr, TypeKind::Error);
            }
            type = make_sync_type(name, kind, {require_copyable_part(value, arg->span())},
                                  callee.span(), arg->span());
            if (type.is_error()) {
                return record(&expr, TypeKind::Error);
            }
            consume(arg, value);
            result_.thread_calls_.insert_or_assign(&expr, call);
            return record(&expr, type);
        }
        if (type.is_error()) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (arg_count == 1) {
            const ast::Expr* arg = expr.args().front();
            require_type(arg, check_expr(arg, type.element()), type.element(), std::nullopt);
        }
        result_.thread_calls_.insert_or_assign(&expr, call);
        return record(&expr, type);
    }

    // `thread.scope(f)`（std.thread）。f は fn(thread.Scope) -> R で、結果は R。
    Type check_thread_scope(const ast::CallExpr& expr) {
        constexpr std::string_view kName = "thread.scope";
        if (!reject_named_args(expr, kName) || !check_arg_count(expr, kName, 1, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const ast::Expr* arg = expr.args().front();
        const std::array params{Type{TypeKind::ThreadScope}};
        const Type fn = check_function_arg(arg, result_.function_type(params, TypeKind::Error),
                                           kName, "fn(thread.Scope) -> R");
        if (fn.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        require_type(arg, fn, result_.function_type(params, fn.return_type()), std::nullopt);
        result_.thread_calls_.insert_or_assign(&expr, ThreadCall::Scope);
        return record(&expr, fn.return_type());
    }

    // メソッドの中で名前だけで呼んだメソッド（`this.f()` の意味）を呼べるか。
    bool check_implicit_this_call(const ast::Identifier& name, const Function& method) {
        if (function_ == nullptr || !function_->has_this()) {
            report(Diagnostic::error(Code::ThisOutsideMethod,
                                     i18n::format("static メソッドの中では、static でないメソッド "
                                                  "`{}` を呼べない",
                                                  name.name))
                       .primary(name.span, i18n::tr("`this` がないところで呼んでいる")));
            return false;
        }
        note_this_use();
        if (function_->is_const() && !method.is_const()) {
            report_read_only(
                ReadOnly{
                    .span = name.span,
                    .what = i18n::tr("const メソッドの中の `this`"),
                    .declared = std::nullopt,
                },
                name.span, &name);
        } else if (this_captured_by_copy() && !method.is_const()) {
            report_read_only(captured_this(name.span), name.span, &name);
        }
        return true;
    }

    // `値.メソッド(...)` / `型.static メソッド(...)`。
    Type check_method_call(const ast::CallExpr& expr, const ast::MemberExpr& callee,
                           std::optional<Type> hint = std::nullopt) {
        const std::optional<ResolvedMember> resolved = resolve_member(callee);
        if (!resolved) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        if (resolved->native != nullptr) {
            return check_native_call(expr, native_overloads(*resolved->native), &callee,
                                     resolved->object);
        }
        if (resolved->builtin && is_list_function_member(*resolved->builtin)) {
            return check_list_function_call(expr, callee, *resolved->builtin, resolved->object,
                                            hint);
        }
        if (resolved->builtin && builtin_info(*resolved->builtin).is_method) {
            return check_builtin_call(expr, callee, *resolved->builtin, resolved->object);
        }
        if (resolved->builtin) {
            report(Diagnostic::error(Code::NotCallable,
                                     i18n::format("`{}` は呼び出せない", callee.member().name))
                       .primary(callee.member().span, i18n::tr("メソッドではない"))
                       .help(i18n::format("値を読むなら `()` を付けずに `.{}` と書く",
                                          callee.member().name)));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const auto* const* method = std::get_if<const Function*>(&resolved->member);
        if (const auto* const* field = std::get_if<const Field*>(&resolved->member);
            field != nullptr && (*field)->type().is_function()) {
            // 関数型のフィールドの値を呼ぶ `obj.handler(1)`
            if (callee.is_optional()) {
                report(Diagnostic::error(Code::NotCallable,
                                         i18n::tr("関数型のフィールドは `?.` を使って呼べない"))
                           .primary(callee.span())
                           .help(i18n::tr("`if (T x = opt)` で値を取り出してから呼ぶ")));
                check_args_without_types(expr);
                return record(&expr, TypeKind::Error);
            }
            if (ast::isa<ast::ThisExpr>(*strip_parens(callee.object()))) {
                check_field_read(callee.span(), **field);
            }
            const Type type =
                record(&callee, substitute((*field)->type(), receiver_subst(resolved->receiver)));
            return check_value_call(expr, type);
        }
        if (method == nullptr) {
            report(
                Diagnostic::error(Code::NotCallable, i18n::format("フィールド `{}` は呼び出せない",
                                                                  callee.member().name))
                    .primary(callee.member().span, i18n::tr("メソッドではない")));
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        Subst subst = receiver_subst(resolved->receiver);
        if ((*method)->is_generic()) {
            add_fn_type_params(subst, **method, {}, callee.member().span);
        }
        const Function* chosen =
            resolve_call(expr, **method, subst.empty() ? nullptr : &subst, hint);
        if (chosen == nullptr) {
            return record(&expr, TypeKind::Error);
        }
        if (chosen->is_generic() && !finish_type_args(expr, *chosen, subst)) {
            return record(&expr, TypeKind::Error);
        }
        result_.members_.insert_or_assign(&callee, chosen);
        check_unsafe_call(*chosen, expr.span());
        if (!resolved->via_type && !chosen->is_const()) {
            if (callee.is_optional()) {
                check_chain_mutation(callee);
            } else if (const std::optional<ReadOnly> ro = read_only_receiver(callee.object())) {
                // 自身を書き換えるメソッドは、書き換えられる値に対してだけ呼べる
                report_read_only(*ro, callee.object()->span(), &callee.member());
            }
        }
        return record(&expr, chain_result(callee, substitute(chosen->return_type(), subst)));
    }

    // 組み込みのメソッドの呼び出し `xs.push(1)`。
    Type check_builtin_call(const ast::CallExpr& expr, const ast::MemberExpr& callee,
                            BuiltinMember member, Type object) {
        const BuiltinMemberInfo& info = builtin_info(member);
        const std::vector<Type> params = builtin_params(member, object);
        if (member == BuiltinMember::WithSpan || member == BuiltinMember::WithSlice) {
            // 借用中に親の再確保で消えるフィールドや添字の一時参照を受け取らない。
            const auto* name = ast::dyn_cast<ast::NameExpr>(strip_parens(callee.object()));
            const auto symbol = name ? result_.symbol_of(*name) : std::nullopt;
            const auto* var = symbol ? std::get_if<const Variable*>(&*symbol) : nullptr;
            if (!var || (*var)->is_ref() || (*var)->is_const_ref() || callee.is_optional()) {
                report(Diagnostic::error(
                           Code::InvalidAssignmentTarget,
                           i18n::format("`{}` はローカル変数または値引数に対して呼ぶ", info.name))
                           .primary(callee.object()->span()));
                return record(&expr, TypeKind::Error);
            }
        }
        if (member == BuiltinMember::PointerReadCString) {
            require_unsafe(expr.span(), i18n::tr("`read_c_string` でのポインタの指す先の読み取り"));
        }
        if (!reject_named_args(expr, info.name) ||
            !check_arg_count(expr, info.name, params.size(), std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        std::size_t i = 0;
        for (const ast::Expr* arg : expr.args()) {
            const Type type =
                params.at(i).is_function() &&
                        (member == BuiltinMember::WithSlice || member == BuiltinMember::WithSpan)
                    ? check_function_arg(arg, params.at(i), info.name, params.at(i).name())
                    : check_expr(arg, params.at(i));
            require_type(arg, type, params.at(i), std::nullopt);
            ++i;
        }
        if (member == BuiltinMember::ListContains && !is_equatable(object.element())) {
            report(Diagnostic::error(Code::InvalidOperandType,
                                     i18n::format("{} の要素は `==` で比べられないので `contains` "
                                                  "は使えない",
                                                  quoted(object)))
                       .primary(callee.member().span));
            return record(&expr, TypeKind::Error);
        }
        if (info.mutates) {
            if (callee.is_optional()) {
                check_chain_mutation(callee);
            } else if (const std::optional<ReadOnly> ro = read_only_root(callee.object())) {
                report_read_only(*ro, callee.object()->span(), &callee.member());
            }
        }
        return record(&expr, chain_result(callee, builtin_member_type(member, object)));
    }

    // 関数を受け取る・新しい値を返すリストのメソッド（`xs.map(f)`・`xs.zip(ys)` など）なら true。
    // for_each（void）以外は、結果を捨てると警告する（W0003）。
    static bool is_list_function_member(BuiltinMember member) {
        switch (member) {
            case BuiltinMember::ListMap:
            case BuiltinMember::ListFilter:
            case BuiltinMember::ListReduce:
            case BuiltinMember::ListSort:
            case BuiltinMember::ListFind:
            case BuiltinMember::ListAny:
            case BuiltinMember::ListAll:
            case BuiltinMember::ListZip:
            case BuiltinMember::ListEnumerate:
            case BuiltinMember::ListForEach:
            case BuiltinMember::MutexUpdate:
            case BuiltinMember::HandleThen:
            case BuiltinMember::ScopeSpawn:
            case BuiltinMember::ListParMap:
            case BuiltinMember::ListParFilter:
            case BuiltinMember::ListParForEach:
            case BuiltinMember::ListParReduce:
                return true;
            default:
                return false;
        }
    }

    // 関数を受け取るメソッドに渡す関数 arg。escaping でない引数として扱う（`[ref x]` で
    // キャプチャしたラムダも渡せる）。hint は期待する関数型（TypeKind::Error の部分は決まって
    // いない）。arg の型が関数型でなければ報告して TypeKind::Error を返す。
    Type check_function_arg(const ast::Expr* arg, Type hint, std::string_view method,
                            std::string_view shape) {
        const ast::Expr* saved = std::exchange(scoped_ok_, strip_parens(arg));
        const Type type = check_expr(arg, hint);
        scoped_ok_ = saved;
        if (type.is_error()) {
            return TypeKind::Error;
        }
        if (!type.is_function() || type.params().size() != hint.params().size()) {
            report(Diagnostic::error(Code::TypeMismatch,
                                     i18n::format("`{}` には関数 `{}` を渡すが、この式の型は {}",
                                                  method, shape, quoted(type)))
                       .primary(arg->span()));
            return TypeKind::Error;
        }
        return type;
    }

    // 関数を受け取る・新しい値を返すリストのメソッドの呼び出し（`xs.map((x) => x * 2)`）。
    // 結果の型は引数で決まる（map の要素の型は渡した関数の戻り値の型、reduce の型は初期値の型）。
    Type check_list_function_call(const ast::CallExpr& expr, const ast::MemberExpr& callee,
                                  BuiltinMember member, Type object, std::optional<Type> hint) {
        const BuiltinMemberInfo& info = builtin_info(member);
        const Type element = object.element();
        const auto args = expr.args();
        std::size_t expected = 1;
        if (member == BuiltinMember::ListReduce || member == BuiltinMember::ListParReduce) {
            expected = 2;
        } else if (member == BuiltinMember::ListEnumerate ||
                   (member == BuiltinMember::ListSort && args.empty())) {
            expected = 0;
        }
        if (!reject_named_args(expr, info.name) ||
            !check_arg_count(expr, info.name, expected, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const auto finish = [&](Type type) {
            if (type.is_error()) {
                return record(&expr, TypeKind::Error);
            }
            return record(&expr, chain_result(callee, type));
        };
        const std::string t = std::string{element.name()};
        switch (member) {
            case BuiltinMember::ListMap: {
                const Type fn = check_function_arg(
                    args.front(), result_.function_type(std::array{element}, TypeKind::Error),
                    info.name, std::format("fn({}) -> U", t));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn,
                             result_.function_type(std::array{element}, fn.return_type()),
                             std::nullopt);
                if (fn.return_type().is_void()) {
                    report(Diagnostic::error(Code::TypeMismatch,
                                             i18n::tr("`map` に渡す関数は値を返さなければならない"))
                               .primary(args.front()->span())
                               .help(i18n::tr(
                                   "要素ごとに処理するだけなら `for (auto x in xs)` と書く")));
                    return finish(TypeKind::Error);
                }
                return finish(result_.list_type(fn.return_type()));
            }
            case BuiltinMember::ListFilter:
            case BuiltinMember::ListFind:
            case BuiltinMember::ListAny:
            case BuiltinMember::ListAll: {
                const Type want = result_.function_type(std::array{element}, TypeKind::Bool);
                const Type fn = check_function_arg(args.front(), want, info.name,
                                                   std::format("fn({}) -> bool", t));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn, want, std::nullopt);
                if (member == BuiltinMember::ListFilter) {
                    return finish(object);
                }
                if (member == BuiltinMember::ListFind) {
                    return finish(result_.optional_type(element));
                }
                return finish(TypeKind::Bool);
            }
            case BuiltinMember::ListReduce: {
                const ast::Expr* init = args.front();
                const Type acc = check_expr(init, hint);
                if (acc.is_error()) {
                    check_expr(args.back(), std::nullopt);
                    return finish(TypeKind::Error);
                }
                if (acc.is_void()) {
                    report(Diagnostic::error(Code::TypeMismatch,
                                             i18n::tr("初期値に `void` の値は置けない"))
                               .primary(init->span()));
                    return finish(TypeKind::Error);
                }
                const Type want = result_.function_type(std::array{acc, element}, acc);
                const Type fn =
                    check_function_arg(args.back(), want, info.name,
                                       std::format("fn({}, {}) -> {}", acc.name(), t, acc.name()));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.back(), fn, want, std::nullopt);
                return finish(acc);
            }
            case BuiltinMember::ListSort: {
                if (args.empty()) {
                    if (!is_comparable(element)) {
                        report(Diagnostic::error(
                                   Code::InvalidOperandType,
                                   i18n::format("{} の要素は `<` で比べられないので、引数なしの "
                                                "`sort()` は使えない",
                                                quoted(object)))
                                   .primary(callee.member().span)
                                   .help(i18n::tr(
                                       "比べ方を `xs.sort((a, b) => a.x < b.x)` のように渡す")));
                        return finish(TypeKind::Error);
                    }
                    return finish(object);
                }
                const Type want =
                    result_.function_type(std::array{element, element}, TypeKind::Bool);
                const Type fn = check_function_arg(args.front(), want, info.name,
                                                   std::format("fn({}, {}) -> bool", t, t));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn, want, std::nullopt);
                return finish(object);
            }
            case BuiltinMember::ListZip: {
                const Type other = check_expr(args.front(), std::nullopt);
                if (other.is_error()) {
                    return finish(TypeKind::Error);
                }
                if (!other.is_list()) {
                    report(
                        Diagnostic::error(Code::TypeMismatch,
                                          i18n::format("`zip` にはリストを渡すが、この式の型は {}",
                                                       quoted(other)))
                            .primary(args.front()->span()));
                    return finish(TypeKind::Error);
                }
                return finish(
                    result_.list_type(result_.tuple_type(std::array{element, other.element()})));
            }
            case BuiltinMember::ListForEach: {
                const Type want = result_.function_type(std::array{element}, TypeKind::Void);
                const Type fn =
                    check_function_arg(args.front(), want, info.name, std::format("fn({})", t));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn, want, std::nullopt);
                return finish(TypeKind::Void);
            }
            case BuiltinMember::ListEnumerate:
                return finish(result_.list_type(
                    result_.tuple_type(std::array{Type{TypeKind::I32}, element})));
            case BuiltinMember::MutexUpdate: {
                const Type want = result_.function_type(std::array{element}, element);
                const Type fn = check_function_arg(args.front(), want, info.name,
                                                   std::format("fn({}) -> {}", t, t));
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn, want, std::nullopt);
                return finish(TypeKind::Void);
            }
            case BuiltinMember::HandleThen:
            case BuiltinMember::ScopeSpawn: {
                const std::array input{element};
                const bool pass_value = member == BuiltinMember::HandleThen && !element.is_void();
                const auto params = std::span<const Type>{input}.first(pass_value ? 1U : 0U);
                const Type fn = check_function_arg(
                    args.front(), result_.function_type(params, TypeKind::Error),
                    info.name, pass_value ? std::format("fn({}) -> T", t) : "fn() -> T");
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                require_type(args.front(), fn, result_.function_type(params, fn.return_type()),
                             std::nullopt);
                check_thread_function(args.front(), callee.member().name);
                const Type ret = fn.return_type();
                if (!ret.is_error() && !is_sendable(ret)) {
                    report_not_sendable(
                        ret, args.front()->span(),
                        i18n::tr("spawn したスレッドの結果は、別のスレッドに渡せる型でなければ"
                                 "ならない"));
                    return finish(TypeKind::Error);
                }
                return finish(result_.sync_type(TypeKind::ThreadHandle, ret));
            }
            case BuiltinMember::ListParMap:
            case BuiltinMember::ListParFilter:
            case BuiltinMember::ListParForEach:
            case BuiltinMember::ListParReduce: {
                if (!is_sendable(element)) {
                    report_not_sendable(
                        element, callee.object()->span(),
                        i18n::format("`{}` はリストの要素を別のスレッドで使うので、"
                                     "要素は別のスレッドに渡せる型でなければならない",
                                     info.name));
                    check_args_without_types(expr);
                    return finish(TypeKind::Error);
                }
                const ast::Expr* fn_arg = args.back();
                Type want = TypeKind::Error;
                std::string shape;
                if (member == BuiltinMember::ListParMap) {
                    want = result_.function_type(std::array{element}, TypeKind::Error);
                    shape = std::format("fn({}) -> U", t);
                } else if (member == BuiltinMember::ListParFilter) {
                    want = result_.function_type(std::array{element}, TypeKind::Bool);
                    shape = std::format("fn({}) -> bool", t);
                } else if (member == BuiltinMember::ListParForEach) {
                    want = result_.function_type(std::array{element}, TypeKind::Void);
                    shape = std::format("fn({})", t);
                } else {
                    // par_reduce(init, f): init は要素と同じ型（f の単位元）
                    const Type init = check_expr(args.front(), element);
                    require_type(args.front(), init, element, std::nullopt);
                    want = result_.function_type(std::array{element, element}, element);
                    shape = std::format("fn({}, {}) -> {}", t, t, t);
                }
                const Type fn = check_function_arg(fn_arg, want, info.name, shape);
                if (fn.is_error()) {
                    return finish(TypeKind::Error);
                }
                check_thread_function(fn_arg, info.name);
                if (member == BuiltinMember::ListParMap) {
                    const Type ret = fn.return_type();
                    require_type(fn_arg, fn, result_.function_type(std::array{element}, ret),
                                 std::nullopt);
                    if (ret.is_void()) {
                        report(Diagnostic::error(
                                   Code::TypeMismatch,
                                   i18n::tr("`par_map` に渡す関数は値を返さなければならない"))
                                   .primary(fn_arg->span())
                                   .help(i18n::tr(
                                       "要素ごとに処理するだけなら `par_for_each` を使う")));
                        return finish(TypeKind::Error);
                    }
                    if (!is_sendable(ret)) {
                        report_not_sendable(
                            ret, fn_arg->span(),
                            i18n::tr("`par_map` の結果の要素は、別のスレッドに渡せる型で"
                                     "なければならない"));
                        return finish(TypeKind::Error);
                    }
                    return finish(result_.list_type(ret));
                }
                require_type(fn_arg, fn, want, std::nullopt);
                if (member == BuiltinMember::ListParFilter) {
                    return finish(object);
                }
                if (member == BuiltinMember::ListParForEach) {
                    return finish(TypeKind::Void);
                }
                return finish(element);
            }
            default:
                return finish(TypeKind::Error);
        }
    }

    // 別のスレッドで動かす関数（spawn・par_map などに渡すもの）を検査する。ラムダなら、
    // キャプチャした値がすべて別のスレッドに渡せて、`[ref x]` のキャプチャがないこと。
    // トップレベルの関数の名前もよい。関数型の値（変数など）は、何をキャプチャしているか
    // わからないので渡せない。
    void check_thread_function(const ast::Expr* arg, std::string_view method) {
        const ast::Expr* e = strip_parens(arg);
        if (const auto* lambda = ast::dyn_cast<ast::LambdaExpr>(e)) {
            const Analysis::Lambda* info = result_.lambda_of(*lambda);
            if (info == nullptr) {
                return;
            }
            for (const Analysis::Lambda::Capture& capture : info->captures) {
                if (capture.by_ref) {
                    report(Diagnostic::error(
                               Code::NotSendable,
                               i18n::format("`{}` に渡すラムダは `[ref {}]` でキャプチャできない",
                                            method, capture.var->name().name))
                               .primary(lambda->span())
                               .note(i18n::tr(
                                   "別のスレッドから外側の変数を書き換えると、データ競合になる"))
                               .help(i18n::tr(
                                   "結果は戻り値で返すか、`Mutex<T>` / `Atomic<T>` を使う")));
                    continue;
                }
                const Type type = capture.var->type();
                if (method == "async" && type.kind() == TypeKind::ThreadHandle &&
                    is_sendable(type.element())) {
                    continue;
                }
                if (!type.is_error() && !is_sendable(type)) {
                    report_not_sendable(
                        type, lambda->span(),
                        i18n::format("`{}` に渡すラムダがキャプチャした変数 `{}` は、別のスレッドに"
                                     "渡せない",
                                     method, capture.var->name().name));
                }
            }
            if (info->captures_this && function_ != nullptr && function_->owner() != nullptr) {
                const Type self = function_->owner()->type();
                if (!is_sendable(self)) {
                    report_not_sendable(
                        self, lambda->span(),
                        i18n::format("`{}` に渡すラムダが使う `this` は、別のスレッドに渡せない",
                                     method));
                }
            }
            return;
        }
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(e)) {
            const std::optional<Symbol> symbol = result_.symbol_of(*name);
            if (symbol && std::holds_alternative<const Function*>(*symbol)) {
                return; // トップレベルの関数（キャプチャがない）
            }
        }
        report(Diagnostic::error(Code::NotSendable,
                                 i18n::format("`{}` には、ラムダか関数の名前を直接渡す", method))
                   .primary(arg->span())
                   .note(i18n::tr(
                       "関数型の値は、何をキャプチャしているかわからないので、別のスレッドに"
                       "渡せない")));
    }

    bool check_arg_count(const ast::CallExpr& expr, std::string_view name, std::size_t expected,
                         std::optional<Span> declared) {
        const std::size_t actual = expr.args().size();
        if (actual == expected) {
            return true;
        }
        auto d = Diagnostic::error(Code::ArgumentCountMismatch,
                                   i18n::format("`{}` の引数は {} 個だが、{} 個渡している", name,
                                                expected, actual))
                     .primary(expr.span(),
                              i18n::format("引数が {}", actual < expected ? i18n::tr("足りない")
                                                                          : i18n::tr("多すぎる")));
        if (declared) {
            d.secondary(*declared, i18n::tr("関数はここで宣言している"));
        }
        report(std::move(d));
        return false;
    }

    // 引数ごとに渡した値（CallExpr::args() の位置。std::nullopt ならデフォルト引数）。
    using Binding = std::vector<std::optional<std::uint32_t>>;

    // 名前付き引数は名前のない引数より後ろに書く。守られていなければ報告して false。
    bool check_named_arg_order(const ast::CallExpr& expr) {
        const ast::Identifier* first_named = nullptr;
        for (std::size_t i = 0; i < expr.args().size(); ++i) {
            const ast::Identifier* name = expr.arg_name(i);
            if (name != nullptr) {
                if (first_named == nullptr) {
                    first_named = name;
                }
            } else if (first_named != nullptr) {
                report(
                    Diagnostic::error(Code::InvalidNamedArgument,
                                      i18n::tr("名前付き引数より後ろに、名前のない引数は書けない"))
                        .primary(expr.arg(i)->span(), i18n::tr("名前のない引数"))
                        .secondary(first_named->span, i18n::tr("ここから名前付き引数")));
                return false;
            }
        }
        return true;
    }

    // 名前付き引数を使えない呼び出し（組み込み関数、型変換）なら報告して false。
    bool reject_named_args(const ast::CallExpr& expr, std::string_view name) {
        for (std::size_t i = 0; i < expr.args().size(); ++i) {
            if (const ast::Identifier* arg_name = expr.arg_name(i)) {
                report(Diagnostic::error(Code::InvalidNamedArgument,
                                         i18n::format("`{}` には名前付き引数を使えない", name))
                           .primary(arg_name->span));
                return false;
            }
        }
        return true;
    }

    // 引数を fn の引数に割り当てる。割り当てられなければ（report なら報告して）std::nullopt。
    std::optional<Binding> bind_args(const ast::CallExpr& expr, const Function& fn,
                                     bool report_errors) {
        const std::span<const ast::Param> params = fn.decl().params();
        const auto args = expr.args();
        const bool has_defaults = std::ranges::any_of(
            params, [](const ast::Param& p) { return p.default_value != nullptr; });
        if (!has_defaults && !expr.has_named_args()) {
            if (args.size() != params.size()) {
                if (report_errors) {
                    check_arg_count(expr, fn.name(), params.size(), fn.decl().name().span);
                }
                return std::nullopt;
            }
            Binding binding;
            for (std::uint32_t i = 0; i < args.size(); ++i) {
                binding.emplace_back(i);
            }
            return binding;
        }

        Binding binding(params.size());
        bool ok = true;
        for (std::uint32_t i = 0; i < args.size(); ++i) {
            const ast::Identifier* name = expr.arg_name(i);
            if (name == nullptr) {
                if (i >= params.size()) {
                    if (report_errors) {
                        report(
                            Diagnostic::error(Code::ArgumentCountMismatch,
                                              i18n::format("`{}` の引数は最大 {} 個だが、{} "
                                                           "個渡している",
                                                           fn.name(), params.size(), args.size()))
                                .primary(expr.span(), i18n::tr("引数が多すぎる"))
                                .secondary(fn.decl().name().span,
                                           i18n::tr("関数はここで宣言している")));
                    }
                    return std::nullopt;
                }
                binding.at(i) = i;
                continue;
            }
            const auto param = std::ranges::find_if(
                params, [&](const ast::Param& p) { return p.name.name == name->name; });
            if (param == params.end()) {
                if (report_errors) {
                    report(Diagnostic::error(Code::InvalidNamedArgument,
                                             i18n::format("`{}` に `{}` という名前の引数はない",
                                                          fn.name(), name->name))
                               .primary(name->span, i18n::tr("この名前の引数はない"))
                               .secondary(fn.decl().name().span,
                                          i18n::tr("関数はここで宣言している")));
                }
                ok = false;
                continue;
            }
            auto& slot = binding.at(static_cast<std::size_t>(param - params.begin()));
            if (slot) {
                if (report_errors) {
                    report(
                        Diagnostic::error(Code::InvalidNamedArgument,
                                          i18n::format("引数 `{}` を 2 回渡している", name->name))
                            .primary(name->span, i18n::tr("2 回目"))
                            .secondary(expr.arg(*slot)->span(), i18n::tr("1 回目")));
                }
                ok = false;
                continue;
            }
            slot = i;
        }
        if (!ok) {
            return std::nullopt;
        }
        std::size_t j = 0;
        for (const ast::Param& param : params) {
            if (!binding.at(j) && param.default_value == nullptr) {
                if (report_errors) {
                    report(Diagnostic::error(Code::ArgumentCountMismatch,
                                             i18n::format("`{}` の引数 `{}` を渡していない",
                                                          fn.name(), param.name.name))
                               .primary(expr.span(), i18n::tr("引数が足りない"))
                               .secondary(param.span, i18n::tr("デフォルト引数のない引数")));
                }
                return std::nullopt;
            }
            ++j;
        }
        return binding;
    }

    // 割り当てた引数を、引数の型を期待される型として調べる（書かれた順に）。
    // binding がなければ（割り当てに失敗した）期待される型なしで調べる。
    //
    // subst があれば引数の型の中の型引数を置き換え、値の決まっていない型引数は引数から決める。
    // そのときは、型の決まる引数を先に調べ、次に置かれた場所の型 hint を戻り値の型と突き合わせ、
    // 最後に置かれた場所で型の決まる引数（is_flexible_arg）を調べる。
    void check_bound_args(const ast::CallExpr& expr, const Function& fn,
                          const std::optional<Binding>& binding, Subst* subst = nullptr,
                          std::optional<Type> hint = std::nullopt,
                          Type return_type = TypeKind::Error) {
        const auto args = expr.args();
        std::vector<std::optional<std::size_t>> param_of(args.size());
        if (binding) {
            for (std::size_t j = 0; j < binding->size(); ++j) {
                if (const auto slot = binding->at(j)) {
                    param_of.at(*slot) = j;
                }
            }
        }
        const bool infers = subst != nullptr &&
                            std::ranges::any_of(subst->values, [](const auto& v) { return !v; });
        const auto check_one = [&](std::size_t i) {
            const ast::Expr* arg = expr.arg(i);
            if (const auto j = param_of.at(i)) {
                check_arg(arg, *fn.params().at(*j), fn.decl().params().subspan(*j, 1).front(),
                          subst);
            } else {
                check_arg_without_type(arg);
            }
        };
        if (!infers) {
            for (std::size_t i = 0; i < args.size(); ++i) {
                check_one(i);
            }
        } else {
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (!is_flexible_arg(expr.arg(i))) {
                    check_one(i);
                }
            }
            if (hint && has_unbound(return_type, *subst)) {
                unify(return_type, *hint, *subst);
            }
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (is_flexible_arg(expr.arg(i))) {
                    check_one(i);
                }
            }
        }
        if (binding) {
            result_.call_args_.insert_or_assign(&expr, *binding);
        }
    }

    // T の値を `T?` の引数に渡すときのコスト（リテラルの型の違いより大きくする）。
    static constexpr int kOptionalWrapCost = 4;

    // 呼ぶ場所の型に合わせて型が決まるリテラル（サフィックスのない `1`, `-1`, `2.5`, `null`）。
    struct LiteralArg {
        const ast::IntegerLiteralExpr* integer = nullptr;
        const ast::FloatLiteralExpr* floating = nullptr;
        bool negated = false;
        bool is_null = false;
    };

    static std::optional<LiteralArg> literal_arg(const ast::Expr* expr) {
        LiteralArg lit;
        expr = strip_parens(expr);
        if (ast::isa<ast::NullLiteralExpr>(*expr)) {
            lit.is_null = true;
            return lit;
        }
        if (const auto* unary = ast::dyn_cast<ast::UnaryExpr>(expr);
            unary != nullptr && unary->op() == ast::UnaryOp::Neg) {
            lit.negated = true;
            expr = strip_parens(unary->operand());
        }
        if (const auto* i = ast::dyn_cast<ast::IntegerLiteralExpr>(expr);
            i != nullptr && i->suffix() == lexer::NumericSuffix::None) {
            lit.integer = i;
            return lit;
        }
        if (const auto* f = ast::dyn_cast<ast::FloatLiteralExpr>(expr);
            f != nullptr && f->suffix() == lexer::NumericSuffix::None) {
            lit.floating = f;
            return lit;
        }
        return std::nullopt;
    }

    // リテラルを param 型の引数に渡すときのコスト（小さいほど優先）。渡せなければ std::nullopt。
    static std::optional<int> literal_cost(const LiteralArg& lit, Type param) {
        if (lit.is_null) {
            return param.is_optional() ? std::optional<int>{0} : std::nullopt;
        }
        if (param.is_optional()) {
            // T のリテラルを `T?` の引数に渡すときは、変換する分だけコストを上げる
            const std::optional<int> cost = literal_cost(lit, param.element());
            return cost ? std::optional<int>{*cost + kOptionalWrapCost} : std::nullopt;
        }
        if (lit.integer != nullptr) {
            if (param.is_integer() && integer_fits(lit.integer->value(), lit.negated, param)) {
                return param.kind() == TypeKind::I32 ? 0 : 1;
            }
            if (param.is_float()) {
                return 2;
            }
            return std::nullopt;
        }
        if (param.is_float() && float_fits(lit.floating->value(), param)) {
            return param.kind() == TypeKind::F64 ? 0 : 1;
        }
        return std::nullopt;
    }

    static std::string signature(const Function& fn) {
        std::string s = std::format("{}(", fn.name());
        bool first = true;
        for (const Variable* param : fn.params()) {
            if (!first) {
                s += ", ";
            }
            first = false;
            s += param->type().name();
        }
        return s + ')';
    }

    // 呼び出す関数を primary と同じ名前のオーバーロードから選び、引数を調べる。
    // 選べなければ（報告して）nullptr。オーバーロードしていなければ、引数が合わなくても
    // primary を返す（戻り値の型で検査を続けるため）。
    //
    // subst は引数の型の中の型引数の置き換え（ジェネリックな型のメソッド、ジェネリックな関数）。
    // 値の決まっていない型引数は引数から決める（ジェネリックな関数はオーバーロードできないので、
    // そのときの候補は primary だけ）。hint は置かれた場所の型（型引数を決めるのに使う）。
    const Function* resolve_call(const ast::CallExpr& expr, const Function& primary,
                                 Subst* subst = nullptr, std::optional<Type> hint = std::nullopt) {
        if (!check_named_arg_order(expr)) {
            check_args_without_types(expr);
            return nullptr;
        }
        const std::vector<const Function*> candidates = overloads_of(primary);
        if (candidates.size() == 1) {
            check_bound_args(expr, primary, bind_args(expr, primary, true), subst, hint,
                             primary.return_type());
            return &primary;
        }
        const auto param_type = [&](const Variable& param) {
            return subst != nullptr ? substitute(param.type(), *subst) : param.type();
        };

        std::vector<std::pair<const Function*, Binding>> viable;
        for (const Function* candidate : candidates) {
            if (auto binding = bind_args(expr, *candidate, false)) {
                viable.emplace_back(candidate, std::move(*binding));
            }
        }
        if (viable.empty()) {
            auto d =
                Diagnostic::error(Code::NoMatchingOverload,
                                  i18n::format("引数の数や名前が合う `{}` がない", primary.name()))
                    .primary(expr.span(),
                             i18n::format("引数を {} 個渡している", expr.args().size()));
            for (const Function* candidate : candidates) {
                d.secondary(candidate->decl().name().span,
                            i18n::format("候補: {}", signature(*candidate)));
            }
            report(std::move(d));
            check_args_without_types(expr);
            return nullptr;
        }
        if (viable.size() == 1) {
            check_bound_args(expr, *viable.front().first, viable.front().second, subst);
            return viable.front().first;
        }

        // 引数の型で選ぶ。リテラルは、どの型の引数に渡せるかで選ぶ
        const auto args = expr.args();
        std::vector<std::optional<LiteralArg>> literals(args.size());
        std::vector<Type> types(args.size(), TypeKind::Error);
        bool has_error = false;
        for (std::size_t i = 0; i < args.size(); ++i) {
            literals.at(i) = literal_arg(expr.arg(i));
            if (const auto* ref = ast::dyn_cast<ast::RefExpr>(expr.arg(i))) {
                types.at(i) = check_ref_inner(*ref);
                has_error = has_error || types.at(i).is_error();
            } else if (!literals.at(i)) {
                types.at(i) = check_expr(expr.arg(i), std::nullopt);
                has_error = has_error || types.at(i).is_error();
            }
        }
        const auto check_literals_without_types = [&] {
            for (std::size_t i = 0; i < args.size(); ++i) {
                // null は型を決められないことを重ねて報告しない
                if (literals.at(i) && !literals.at(i)->is_null) {
                    check_expr(expr.arg(i), std::nullopt);
                }
            }
        };
        if (has_error) {
            check_literals_without_types();
            return nullptr;
        }

        std::optional<int> best_cost;
        std::vector<std::size_t> best;
        for (std::size_t c = 0; c < viable.size(); ++c) {
            const auto& [candidate, binding] = viable.at(c);
            int cost = 0;
            bool ok = true;
            for (std::size_t j = 0; j < binding.size() && ok; ++j) {
                const auto slot = binding.at(j);
                if (!slot) {
                    continue;
                }
                const Variable& param_var = *candidate->params().at(j);
                const Type param = param_type(param_var);
                if (param_var.is_ref() != ast::isa<ast::RefExpr>(*expr.arg(*slot))) {
                    ok = false;
                } else if (const auto& lit = literals.at(*slot)) {
                    const std::optional<int> lit_cost = literal_cost(*lit, param);
                    ok = lit_cost.has_value();
                    cost += lit_cost.value_or(0);
                } else if (types.at(*slot) != param) {
                    // 派生 class → 基底 class、T → `T?` の変換をする（ref 引数は型が同じこと）
                    const std::optional<int> conv = conversion_cost(types.at(*slot), param);
                    ok = conv.has_value() && !param_var.is_ref();
                    cost += conv.value_or(0);
                }
            }
            if (!ok) {
                continue;
            }
            if (!best_cost || cost < *best_cost) {
                best_cost = cost;
                best.clear();
            }
            if (cost == *best_cost) {
                best.push_back(c);
            }
        }

        const auto arg_types = [&] {
            std::string s;
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (i > 0) {
                    s += ", ";
                }
                if (!literals.at(i)) {
                    s += types.at(i).name();
                } else if (literals.at(i)->is_null) {
                    s += "null";
                } else if (literals.at(i)->integer != nullptr) {
                    s += i18n::tr("整数リテラル");
                } else {
                    s += i18n::tr("浮動小数リテラル");
                }
            }
            return s;
        };
        if (best.size() != 1) {
            auto d =
                best.empty()
                    ? Diagnostic::error(Code::NoMatchingOverload,
                                        i18n::format("引数の型が合う `{}` がない", primary.name()))
                    : Diagnostic::error(
                          Code::AmbiguousCall,
                          i18n::format("どの `{}` を呼ぶか決められない", primary.name()));
            d.primary(expr.span(), i18n::format("引数の型は ({})", arg_types()));
            if (best.empty()) {
                for (const auto& [candidate, binding] : viable) {
                    d.secondary(candidate->decl().name().span,
                                i18n::format("候補: {}", signature(*candidate)));
                }
            } else {
                for (const std::size_t c : best) {
                    const Function& candidate = *viable.at(c).first;
                    d.secondary(candidate.decl().name().span,
                                i18n::format("候補: {}", signature(candidate)));
                }
                d.help(i18n::tr("`i64(1)` のように型変換を書くと、呼ぶ関数を決められる"));
            }
            report(std::move(d));
            check_literals_without_types();
            return nullptr;
        }

        const auto& [chosen, binding] = viable.at(best.front());
        for (std::size_t j = 0; j < binding.size(); ++j) {
            const auto slot = binding.at(j);
            if (!slot) {
                continue;
            }
            const Type param = param_type(*chosen->params().at(j));
            if (literals.at(*slot)) {
                require_type(expr.arg(*slot), check_expr(expr.arg(*slot), param), param,
                             std::nullopt);
            } else if (!ast::isa<ast::RefExpr>(*expr.arg(*slot))) {
                require_type(expr.arg(*slot), types.at(*slot), param,
                             std::nullopt); // `T?` への変換
            }
        }
        result_.call_args_.insert_or_assign(&expr, binding);
        return chosen;
    }

    // 型変換 `T(x)`。数値型どうし、char と整数型の間で変換できる。
    Type check_conversion(const ast::CallExpr& expr, Type target) {
        result_.conversions_.insert_or_assign(&expr, target);
        const std::string_view name =
            ast::cast<ast::NameExpr>(strip_parens(expr.callee()))->name().name;
        if (!reject_named_args(expr, name) || !check_arg_count(expr, name, 1, std::nullopt)) {
            check_args_without_types(expr);
            return record(&expr, TypeKind::Error);
        }
        const ast::Expr* arg = expr.args().front();
        // `u8(300)` のリテラルは u8 として範囲を検査する
        const Type from = check_expr(arg, target);
        if (from.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        const bool ok = from == target || (from.is_numeric() && target.is_numeric()) ||
                        (from.is_char() && target.is_integer()) ||
                        (from.is_integer() && target.is_char());
        if (!ok) {
            auto d = Diagnostic::error(
                         Code::InvalidConversion,
                         i18n::format("{} は {} に変換できない", quoted(from), quoted(target)))
                         .primary(arg->span(), i18n::format("この式の型は {}", quoted(from)))
                         .note(i18n::tr("変換できるのは数値型どうしと、`char` と整数型の間だけ"));
            if (from.is_bool() && target.is_numeric()) {
                d.help(i18n::tr("`b ? 1 : 0` のように条件で書き分ける"));
            }
            if (from.is_pointer() || target.is_pointer()) {
                d.help(i18n::tr("ポインタの変換は、unsafe の中で `cast<型>(x)` と書く"));
            }
            report(std::move(d));
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, target);
    }

    // リストリテラル。要素の型は、期待される型（`List<i64> xs = [1, 2]`）か、最初の要素の型。
    // `[]` / `[1, 2]`。hint が辞書なら空の辞書（`[]` だけ）、集合なら集合のリテラルにする。
    // タプルのリテラル `(1, "a")`。hint がタプル型なら、要素ごとにその型にする。
    Type check_tuple_literal(const ast::TupleLiteralExpr& expr, std::optional<Type> hint) {
        const auto elements = expr.elements();
        const bool use_hint =
            hint && hint->is_tuple() && hint->elements().size() == elements.size();
        std::vector<Type> types;
        bool ok = true;
        for (std::size_t i = 0; i < elements.size(); ++i) {
            const ast::Expr* e = nth(elements, i);
            if (use_hint) {
                const Type expected = nth(hint->elements(), i);
                const Type type = check_expr(e, expected);
                require_type(e, type, expected, std::nullopt);
                types.push_back(expected);
                continue;
            }
            const Type type = require_copyable_part(check_expr(e, std::nullopt), e->span());
            if (type.is_void()) {
                report(Diagnostic::error(Code::InvalidVoidType,
                                         i18n::tr("タプルの要素に `void` の値は置けない"))
                           .primary(e->span()));
                ok = false;
            }
            ok = ok && !type.is_error();
            types.push_back(type);
        }
        if (use_hint) {
            return record(&expr, *hint);
        }
        return record(&expr, ok ? result_.tuple_type(types) : Type{TypeKind::Error});
    }

    Type check_list_literal(const ast::ListLiteralExpr& expr, std::optional<Type> hint) {
        const auto elements = expr.elements();
        if (hint && hint->is_error()) {
            for (const ast::Expr* e : elements) {
                check_expr(e, std::nullopt);
            }
            return record(&expr, TypeKind::Error);
        }
        if (hint && hint->is_map()) {
            if (elements.empty()) {
                return record(&expr, *hint);
            }
            report(Diagnostic::error(
                       Code::TypeMismatch,
                       i18n::format("{} が必要だが、リストのリテラルを書いている", quoted(*hint)))
                       .primary(expr.span())
                       .help(i18n::tr("辞書のリテラルは `[\"a\": 1, \"b\": 2]` のように書く")));
            for (const ast::Expr* e : elements) {
                check_expr(e, std::nullopt);
            }
            return record(&expr, TypeKind::Error);
        }
        if (hint && hint->is_set()) {
            for (const ast::Expr* e : elements) {
                const Type type = check_expr(e, hint->element());
                require_type(e, type, hint->element(), std::nullopt);
            }
            return record(&expr, *hint);
        }
        if (hint && hint->is_array()) {
            // 固定長の配列のリテラル。要素の数が合わなければエラー（`[]` はすべて 0）
            for (const ast::Expr* e : elements) {
                const Type type = check_expr(e, hint->element());
                require_type(e, type, hint->element(), std::nullopt);
            }
            if (!elements.empty() && elements.size() != hint->array_size()) {
                report(Diagnostic::error(Code::TypeMismatch,
                                         i18n::format("{} の要素は {} 個だが、{} 個書いている",
                                                      quoted(*hint), hint->array_size(),
                                                      elements.size()))
                           .primary(expr.span())
                           .help(i18n::tr("すべて 0 にするなら `[]` と書く")));
                return record(&expr, TypeKind::Error);
            }
            return record(&expr, *hint);
        }
        std::optional<Type> element = hint ? std::optional<Type>{hint->element()} : std::nullopt;
        if (elements.empty()) {
            if (!element) {
                report(Diagnostic::error(Code::CannotInferType,
                                         i18n::tr("空のリストの要素の型を決められない"))
                           .primary(expr.span())
                           .help(i18n::tr("`List<int> xs = [];` のように型を書く")));
                return record(&expr, TypeKind::Error);
            }
            return record(&expr, *hint);
        }
        if (!element) {
            const Type first = check_expr(elements.front(), std::nullopt);
            if (first.is_error() || first.is_void()) {
                for (const ast::Expr* e : elements.subspan(1)) {
                    check_expr(e, std::nullopt);
                }
                return record(&expr, TypeKind::Error);
            }
            consume(elements.front(), first);
            element = first;
            for (const ast::Expr* e : elements.subspan(1)) {
                const Type type = check_expr(e, element);
                require_type(e, type, *element, elements.front()->span());
            }
        } else {
            for (const ast::Expr* e : elements) {
                const Type type = check_expr(e, element);
                require_type(e, type, *element, std::nullopt);
            }
        }
        return record(&expr, result_.list_type(*element));
    }

    // 辞書リテラル `["a": 1]`。hint（辞書の型）がなければ、最初の組からキーと値の型を決める。
    Type check_map_literal(const ast::MapLiteralExpr& expr, std::optional<Type> hint) {
        const auto entries = expr.entries();
        if (hint && hint->is_error()) {
            for (const ast::MapEntry& entry : entries) {
                check_expr(entry.key, std::nullopt);
                check_expr(entry.value, std::nullopt);
            }
            return record(&expr, TypeKind::Error);
        }
        if (hint && hint->is_map()) {
            for (const ast::MapEntry& entry : entries) {
                require_type(entry.key, check_expr(entry.key, hint->key()), hint->key(),
                             std::nullopt);
                require_type(entry.value, check_expr(entry.value, hint->element()), hint->element(),
                             std::nullopt);
            }
            return record(&expr, *hint);
        }
        const Type key = check_expr(entries.front().key, std::nullopt);
        const Type value = check_expr(entries.front().value, std::nullopt);
        bool ok = !key.is_error() && !value.is_error();
        if (ok && !is_key_type(key)) {
            report(
                Diagnostic::error(Code::InvalidKeyType,
                                  i18n::format("{} は辞書のキーにできない", quoted(key)))
                    .primary(entries.front().key->span())
                    .note(i18n::tr("使えるのは整数・`char`・`bool`・`string` と、値を持たないケース"
                                   "だけの enum")));
            ok = false;
        }
        if (ok && value.is_void()) {
            report(Diagnostic::error(Code::InvalidVoidType,
                                     i18n::tr("辞書の値の型に `void` は使えない"))
                       .primary(entries.front().value->span()));
            ok = false;
        }
        for (const ast::MapEntry& entry : entries.subspan(1)) {
            const Type k = check_expr(entry.key, ok ? std::optional{key} : std::nullopt);
            const Type v = check_expr(entry.value, ok ? std::optional{value} : std::nullopt);
            if (ok) {
                require_type(entry.key, k, key, entries.front().key->span());
                require_type(entry.value, v, value, entries.front().value->span());
            }
        }
        return record(&expr, ok ? result_.map_type(key, value) : Type{TypeKind::Error});
    }

    // 添字アクセス `xs[i]` / `m[k]`。リストの添字はどの整数型でもよい。辞書はキーの型の値。
    Type check_index(const ast::IndexExpr& expr) {
        const Type object = check_expr(expr.object(), std::nullopt);
        if (object.is_map()) {
            const Type key = check_expr(expr.index(), object.key());
            if (key.is_error()) {
                return record(&expr, TypeKind::Error);
            }
            require_type(expr.index(), key, object.key(), std::nullopt);
            return record(&expr, object.element());
        }
        const Type index = check_expr(expr.index(), std::nullopt);
        if (object.is_error() || index.is_error()) {
            return record(&expr, TypeKind::Error);
        }
        if (!object.is_list() && !object.is_array() && !object.is_view()) {
            auto d = Diagnostic::error(Code::InvalidOperandType,
                                       i18n::format("{} の値は添字で読めない", quoted(object)))
                         .primary(expr.object()->span(),
                                  i18n::format("この式の型は {}", quoted(object)));
            if (object.is_string()) {
                d.note(i18n::tr("文字列の添字アクセスにはまだ対応していない"));
            }
            report(std::move(d));
            return record(&expr, TypeKind::Error);
        }
        if (!index.is_integer()) {
            report(Diagnostic::error(
                       Code::InvalidOperandType,
                       i18n::format("添字は整数でなければならないが、{} の値", quoted(index)))
                       .primary(expr.index()->span()));
            return record(&expr, TypeKind::Error);
        }
        return record(&expr, object.element());
    }

    // 文字列補間。値は数値・bool・char・string のどれか。
    Type check_interpolated_string(const ast::InterpolatedStringExpr& expr) {
        for (const ast::Interpolation& hole : expr.holes()) {
            const Type type = check_expr(hole.value, std::nullopt);
            if (type.is_error()) {
                continue;
            }
            if (!type.is_numeric() && !type.is_bool() && !type.is_char() &&
                type.kind() != TypeKind::String) {
                report(
                    Diagnostic::error(Code::InvalidInterpolation,
                                      i18n::format("{} の値は文字列に補間できない", quoted(type)))
                        .primary(hole.value->span(), i18n::format("この式の型は {}", quoted(type)))
                        .note(i18n::tr("補間できるのは数値・`bool`・`char`・`string` だけ")));
                continue;
            }
            if (const std::optional<std::string> error = format_spec_error(hole.spec, type)) {
                report(
                    Diagnostic::error(Code::InvalidFormatSpec,
                                      i18n::format("書式指定 `{}` が正しくない", hole.spec))
                        .primary(hole.spec_span, *error)
                        .note(i18n::tr("書式指定は `[[埋める文字]揃え][符号][0][幅][.精度][型]`。"
                                       "揃えは `<` `>` `^`、型は整数なら `d` `x` `X` `b` `o`、"
                                       "浮動小数なら `f` `e` `E` `g` `G`")));
            }
        }
        return record(&expr, TypeKind::String);
    }

    // 書式指定 spec を type の値に使えなければ、その理由。
    static std::optional<std::string> format_spec_error(std::string_view spec, Type type) {
        const auto is_align = [](char c) { return c == '<' || c == '>' || c == '^'; };
        const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
        std::size_t i = 0;
        // 埋める文字と揃え
        // 埋める文字は 1 文字（UTF-8 で 1〜4 バイト）
        std::size_t fill_length = 0;
        if (!spec.empty()) {
            const auto lead = static_cast<unsigned char>(spec.front());
            if (lead < 0x80) {
                fill_length = 1;
            } else if (lead < 0xE0) {
                fill_length = 2;
            } else if (lead < 0xF0) {
                fill_length = 3;
            } else {
                fill_length = 4;
            }
        }
        if (fill_length > 0 && fill_length < spec.size() && is_align(spec.at(fill_length))) {
            const std::string_view fill = spec.substr(0, fill_length);
            if (fill == "{" || fill == "}") {
                return i18n::tr("`{` と `}` は埋める文字にできない");
            }
            i = fill_length + 1;
        } else if (!spec.empty() && is_align(spec.front())) {
            i = 1;
        }
        const bool numeric = type.is_numeric();
        if (i < spec.size() && (spec.at(i) == '+' || spec.at(i) == '-' || spec.at(i) == ' ')) {
            if (!numeric) {
                return i18n::format("符号の指定は数値にだけ使える（値の型は {}）", quoted(type));
            }
            ++i;
        }
        if (i < spec.size() && spec.at(i) == '0') {
            if (!numeric) {
                return i18n::format("`0` 埋めは数値にだけ使える（値の型は {}）", quoted(type));
            }
            ++i;
        }
        const auto digits = [&] {
            const std::size_t begin = i;
            while (i < spec.size() && is_digit(spec.at(i))) {
                ++i;
            }
            return i - begin;
        };
        constexpr std::size_t kMaxDigits = 3;
        if (digits() > kMaxDigits) {
            return i18n::tr("幅は 3 桁まで");
        }
        if (i < spec.size() && spec.at(i) == '.') {
            ++i;
            const std::size_t n = digits();
            if (n == 0) {
                return i18n::tr("`.` の後に精度の数字が必要");
            }
            if (n > kMaxDigits) {
                return i18n::tr("精度は 3 桁まで");
            }
            if (!type.is_float()) {
                return i18n::format("精度は浮動小数にだけ使える（値の型は {}）", quoted(type));
            }
        }
        if (i < spec.size()) {
            const char t = spec.at(i);
            std::string_view allowed;
            if (type.is_integer()) {
                allowed = "dxXbo";
            } else if (type.is_float()) {
                allowed = "feEgG";
            }
            if (!allowed.contains(t)) {
                if (allowed.empty()) {
                    return i18n::format("{} の値には型の指定を使えない", quoted(type));
                }
                return i18n::format("型の指定 `{}` は {} に使えない", spec.substr(i, 1),
                                    quoted(type));
            }
            ++i;
        }
        if (i != spec.size()) {
            return i18n::format("`{}` を書式指定として読めない", spec.substr(i));
        }
        return std::nullopt;
    }

    Type check_println(const ast::CallExpr& expr, std::string_view name) {
        const bool count_ok =
            reject_named_args(expr, name) && check_arg_count(expr, name, 1, std::nullopt);
        for (const ast::Expr* arg : expr.args()) {
            const Type type = check_expr(arg, std::nullopt);
            if (count_ok && !type.is_error() && !type.is_numeric() && !type.is_bool() &&
                !type.is_char() && type.kind() != TypeKind::String) {
                report(
                    Diagnostic::error(Code::InvalidOperandType,
                                      i18n::format("`{}` に {} の値は渡せない", name, quoted(type)))
                        .primary(arg->span(), i18n::format("この式の型は {}", quoted(type)))
                        .note(i18n::format("`{}` に渡せるのは数値・`bool`・`char`・`string` だけ",
                                           name)));
            }
        }
        return record(&expr, TypeKind::Void);
    }
};

std::vector<BuiltinMemberName> builtin_member_names(Type object) {
    return Analyzer::member_names(object);
}

Analysis analyze(std::span<const ModuleInput> modules, diag::DiagnosticEngine& diagnostics) {
    Analysis result;
    Analyzer{result, diagnostics}.run(modules);
    return result;
}

Analysis analyze(const ast::File& file, diag::DiagnosticEngine& diagnostics) {
    const std::array modules{ModuleInput{.file = &file, .path = {}, .imports = {}}};
    return analyze(modules, diagnostics);
}

} // namespace kirx::sema
