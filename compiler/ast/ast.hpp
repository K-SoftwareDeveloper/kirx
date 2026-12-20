#pragma once

// 抽象構文木（AST）の定義。
//
// 構文解析の結果を表す木。ノードは 4 つの系統に分かれ、それぞれ基底クラスを持つ。
//
//   TypeExpr  型の書き方（`int` など）
//   Expr      式
//   Stmt      文
//   Decl      宣言（関数など）
//
// 各ノードは種類（kind()）と、ソース上の範囲（span()）を持つ。具体的な種類への変換は
// isa<T>() / dyn_cast<T>() / cast<T>() を使う（仮想関数は使わない）。
//
// ノードは ast::Arena に作り、Arena と一緒にまとめて解放する。そのため、どのノードも
// trivially destructible に保つ（子ノードの列は std::span、文字列は std::string_view で持ち、
// 中身は Arena か SourceFile::text() にある）。
//
// 今は M1 の範囲（関数、整数・bool、四則演算・比較・論理演算、変数、if / while /
// C スタイルの for、return、関数呼び出し）だけを表す。種類を追加するときは、
// 対応する XxxKind に値を足し、dump.cpp にも出力を足す。

#include "lexer/literal.hpp"
#include "source/source_manager.hpp"

#include <concepts>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace kirx::ast {

class BlockStmt;

// 名前と、それが書かれた位置。name は SourceFile::text() の一部を指す。
struct Identifier {
    std::string_view name;
    source::Span span;
};

// ---------------------------------------------------------------------------
// 種類の判定と変換
// ---------------------------------------------------------------------------

// T は Base から派生したノードの種類で、static constexpr kKind を持つこと。
template <typename T, typename Base>
concept NodeOf = std::derived_from<T, std::remove_const_t<Base>> && requires {
    { T::kKind } -> std::convertible_to<decltype(std::declval<const Base&>().kind())>;
};

// node が T の種類なら true。
template <typename T, typename Base>
    requires NodeOf<T, Base>
[[nodiscard]] bool isa(const Base& node) {
    return node.kind() == T::kKind;
}

// node が T の種類なら T* に変換する。違えば（node が nullptr のときも）nullptr。
template <typename T, typename Base>
    requires NodeOf<T, Base>
[[nodiscard]] auto dyn_cast(Base* node) -> std::conditional_t<std::is_const_v<Base>, const T*, T*> {
    if (node == nullptr || !isa<T>(*node)) {
        return nullptr;
    }
    return static_cast<std::conditional_t<std::is_const_v<Base>, const T*, T*>>(node);
}

// node を T* に変換する。node は nullptr でなく、T の種類であること
// （満たさなければプログラムを異常終了する）。
template <typename T, typename Base>
    requires NodeOf<T, Base>
[[nodiscard]] auto cast(Base* node) -> std::conditional_t<std::is_const_v<Base>, const T*, T*> {
    if (node == nullptr || !isa<T>(*node)) {
        std::abort(); // 前提条件の違反
    }
    return static_cast<std::conditional_t<std::is_const_v<Base>, const T*, T*>>(node);
}

// ---------------------------------------------------------------------------
// 型の書き方
// ---------------------------------------------------------------------------

enum class TypeExprKind : std::uint8_t {
    // 名前だけの型（`int`, `i64`, `bool`, `void`）。組み込み型かどうかは意味解析で判断する。
    Named,
    // 型引数のある型（`List<int>`）。
    Generic,
    // `auto`（初期化式の型にする。変数の宣言と範囲 for にだけ書ける）。
    Auto,
    // `T?`（値がないこともある型）。
    Optional,
    // 関数型 `fn(int, string) -> bool`。
    Function,
    // タプル型 `(int, string)`（要素は 2 個以上）。
    Tuple,
    // 生ポインタ `*T` / `*const T`（docs/spec.md §5.8）。
    Pointer,
    // 固定長の配列 `T[N]`。
    Array,
    // 構文エラーで型を読めなかったところ（エラーは報告済み）。
    Error,
};

class TypeExpr {
public:
    [[nodiscard]] TypeExprKind kind() const { return kind_; }

    [[nodiscard]] source::Span span() const { return span_; }

protected:
    TypeExpr(TypeExprKind kind, source::Span span) : kind_(kind), span_(span) {}

private:
    TypeExprKind kind_;
    source::Span span_;
};

class NamedTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Named;

    explicit NamedTypeExpr(Identifier name) : TypeExpr(kKind, name.span), name_(name) {}

    [[nodiscard]] const Identifier& name() const { return name_; }

private:
    Identifier name_;
};

class GenericTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Generic;

    // args は Arena に置いたものであること。
    GenericTypeExpr(source::Span span, Identifier name, std::span<TypeExpr*> args)
        : TypeExpr(kKind, span), name_(name), args_(args) {}

    [[nodiscard]] const Identifier& name() const { return name_; }

    [[nodiscard]] std::span<TypeExpr* const> args() const { return args_; }

private:
    Identifier name_;
    std::span<TypeExpr*> args_;
};

class AutoTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Auto;

    explicit AutoTypeExpr(source::Span span) : TypeExpr(kKind, span) {}
};

// `T?`
class OptionalTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Optional;

    OptionalTypeExpr(source::Span span, TypeExpr* inner) : TypeExpr(kKind, span), inner_(inner) {}

    [[nodiscard]] TypeExpr* inner() const { return inner_; }

private:
    TypeExpr* inner_;
};

// 関数型 `fn(int, string) -> bool`。`-> 型` を省略すると戻り値は void。引数がなければ
// `fn()` か `fn(void)` と書く（どちらも params は空）。
class FunctionTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Function;

    // params は Arena に置いたものであること。return_type は省略したとき nullptr。
    // is_extern なら C の関数ポインタの型 `extern fn(...)`。
    FunctionTypeExpr(source::Span span, std::span<TypeExpr*> params, TypeExpr* return_type,
                     bool is_extern = false)
        : TypeExpr(kKind, span), params_(params), return_type_(return_type),
          is_extern_(is_extern) {}

    // C の関数ポインタの型 `extern fn(i32) -> void` なら true。
    [[nodiscard]] bool is_extern() const { return is_extern_; }

    [[nodiscard]] std::span<TypeExpr* const> params() const { return params_; }

    [[nodiscard]] TypeExpr* return_type() const { return return_type_; }

private:
    std::span<TypeExpr*> params_;
    TypeExpr* return_type_;
    bool is_extern_;
};

// タプル型 `(int, string)`。
class TupleTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Tuple;

    // elements は Arena に置いたものであること（2 個以上）。
    TupleTypeExpr(source::Span span, std::span<TypeExpr*> elements)
        : TypeExpr(kKind, span), elements_(elements) {}

    [[nodiscard]] std::span<TypeExpr* const> elements() const { return elements_; }

private:
    std::span<TypeExpr*> elements_;
};

// 生ポインタ `*T`（書き換えられる）/ `*const T`（読み取り専用）。
class PointerTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Pointer;

    PointerTypeExpr(source::Span span, TypeExpr* pointee, bool is_const)
        : TypeExpr(kKind, span), pointee_(pointee), is_const_(is_const) {}

    [[nodiscard]] TypeExpr* pointee() const { return pointee_; }

    // `*const T` なら true。
    [[nodiscard]] bool is_const() const { return is_const_; }

private:
    TypeExpr* pointee_;
    bool is_const_;
};

// 固定長の配列 `f32[4]`。
class ArrayTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Array;

    ArrayTypeExpr(source::Span span, TypeExpr* element, std::uint64_t size)
        : TypeExpr(kKind, span), element_(element), size_(size) {}

    [[nodiscard]] TypeExpr* element() const { return element_; }

    [[nodiscard]] std::uint64_t size() const { return size_; }

private:
    TypeExpr* element_;
    std::uint64_t size_;
};

class ErrorTypeExpr final : public TypeExpr {
public:
    static constexpr TypeExprKind kKind = TypeExprKind::Error;

    explicit ErrorTypeExpr(source::Span span) : TypeExpr(kKind, span) {}
};

// ---------------------------------------------------------------------------
// 式
// ---------------------------------------------------------------------------

enum class ExprKind : std::uint8_t {
    IntegerLiteral,
    FloatLiteral,
    BoolLiteral,
    NullLiteral,
    StringLiteral,
    CharLiteral,
    Name,
    Paren,
    Unary,
    Binary,
    Assign,
    Call,
    Member,
    This,
    Super,
    StructLiteral,
    Ref,
    InterpolatedString,
    ListLiteral,
    MapLiteral,
    TupleLiteral,
    Index,
    Match,
    Try,
    Lambda,
    // 構文エラーで式を読めなかったところ（エラーは報告済み）。
    Error,
};

enum class UnaryOp : std::uint8_t {
    Neg,     // -x
    Not,     // !x
    BitNot,  // ~x
    PreInc,  // ++x
    PreDec,  // --x
    PostInc, // x++
    PostDec, // x--
    AddrOf,  // &x（unsafe の中だけ。docs/spec.md §5.8）
    Deref,   // *p（unsafe の中だけ）
};

enum class BinaryOp : std::uint8_t {
    Add,        // +
    Sub,        // -
    Mul,        // *
    Div,        // /
    Rem,        // %
    Shl,        // <<
    Shr,        // >>
    BitAnd,     // &
    BitOr,      // |
    BitXor,     // ^
    Eq,         // ==
    Ne,         // !=
    Lt,         // <
    Le,         // <=
    Gt,         // >
    Ge,         // >=
    LogicalAnd, // &&
    LogicalOr,  // ||
    Coalesce,   // ??
};

enum class AssignOp : std::uint8_t {
    Assign,    // =
    AddAssign, // +=
    SubAssign, // -=
    MulAssign, // *=
    DivAssign, // /=
    RemAssign, // %=
    ShlAssign, // <<=
    ShrAssign, // >>=
    AndAssign, // &=
    OrAssign,  // |=
    XorAssign, // ^=
};

// 演算子の綴り（"-", "+=" など）。UnaryOp の後置の ++ / -- も "++" / "--"。
[[nodiscard]] std::string_view op_spelling(UnaryOp op);
[[nodiscard]] std::string_view op_spelling(BinaryOp op);
[[nodiscard]] std::string_view op_spelling(AssignOp op);

// 後置の演算子（x++ / x--）なら true。
[[nodiscard]] bool is_postfix(UnaryOp op);

// 比較演算子（==, !=, <, <=, >, >=）なら true。
[[nodiscard]] bool is_comparison(BinaryOp op);

// 複合代入（`+=` など）が表す二項演算。単純な代入（`=`）には使わないこと。
[[nodiscard]] BinaryOp compound_binary_op(AssignOp op);

class Expr {
public:
    [[nodiscard]] ExprKind kind() const { return kind_; }

    [[nodiscard]] source::Span span() const { return span_; }

protected:
    Expr(ExprKind kind, source::Span span) : kind_(kind), span_(span) {}

private:
    ExprKind kind_;
    source::Span span_;
};

// 整数リテラル（42, 0xFF, 10u8）。値は u64 に収まることを字句解析で確認済み。
// 負の数は UnaryOp::Neg と組み合わせて表す。
class IntegerLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::IntegerLiteral;

    IntegerLiteralExpr(source::Span span, std::uint64_t value, lexer::NumericSuffix suffix)
        : Expr(kKind, span), value_(value), suffix_(suffix) {}

    [[nodiscard]] std::uint64_t value() const { return value_; }

    // F32 / F64 のこともある（`10f32`）。
    [[nodiscard]] lexer::NumericSuffix suffix() const { return suffix_; }

private:
    std::uint64_t value_;
    lexer::NumericSuffix suffix_;
};

// 浮動小数リテラル（3.14, 1e-9, 2.0f32）。
class FloatLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::FloatLiteral;

    FloatLiteralExpr(source::Span span, double value, lexer::NumericSuffix suffix)
        : Expr(kKind, span), value_(value), suffix_(suffix) {}

    [[nodiscard]] double value() const { return value_; }

    // None / F32 / F64 のどれか。
    [[nodiscard]] lexer::NumericSuffix suffix() const { return suffix_; }

private:
    double value_;
    lexer::NumericSuffix suffix_;
};

// true / false
class BoolLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::BoolLiteral;

    BoolLiteralExpr(source::Span span, bool value) : Expr(kKind, span), value_(value) {}

    [[nodiscard]] bool value() const { return value_; }

private:
    bool value_;
};

// `null`（`T?` の値がないこと）。
class NullLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::NullLiteral;

    explicit NullLiteralExpr(source::Span span) : Expr(kKind, span) {}
};

// 文字列リテラル "..."。
class StringLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::StringLiteral;

    // value はエスケープを解いた中身（UTF-8）で、Arena に置いたものであること。
    StringLiteralExpr(source::Span span, std::string_view value)
        : Expr(kKind, span), value_(value) {}

    // エスケープを解いた中身（前後の `"` は含まない）。
    [[nodiscard]] std::string_view value() const { return value_; }

private:
    std::string_view value_;
};

// 文字リテラル 'a'。
class CharLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::CharLiteral;

    CharLiteralExpr(source::Span span, char32_t value) : Expr(kKind, span), value_(value) {}

    // Unicode スカラ値。
    [[nodiscard]] char32_t value() const { return value_; }

private:
    char32_t value_;
};

// 名前の参照（変数・関数）。何を指すかは意味解析で決める。
class NameExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Name;

    // type_args は Arena に置いたものであること。
    explicit NameExpr(Identifier name, std::span<TypeExpr* const> type_args = {},
                      std::optional<source::Span> span = std::nullopt)
        : Expr(kKind, span.value_or(name.span)), name_(name), type_args_(type_args) {}

    [[nodiscard]] const Identifier& name() const { return name_; }

    // 型引数 `max<int>` / `Stack<int>` の `<...>` の中（書かれた順）。なければ空。
    [[nodiscard]] std::span<TypeExpr* const> type_args() const { return type_args_; }

private:
    Identifier name_;
    std::span<TypeExpr* const> type_args_;
};

// 括弧で囲んだ式 `(x)`。エラーメッセージの範囲と、将来の `kirx fmt` のために残しておく。
class ParenExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Paren;

    ParenExpr(source::Span span, Expr* inner) : Expr(kKind, span), inner_(inner) {}

    [[nodiscard]] Expr* inner() const { return inner_; }

private:
    Expr* inner_;
};

class UnaryExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Unary;

    UnaryExpr(source::Span span, UnaryOp op, Expr* operand)
        : Expr(kKind, span), op_(op), operand_(operand) {}

    [[nodiscard]] UnaryOp op() const { return op_; }

    [[nodiscard]] Expr* operand() const { return operand_; }

private:
    UnaryOp op_;
    Expr* operand_;
};

class BinaryExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Binary;

    BinaryExpr(source::Span span, BinaryOp op, Expr* lhs, Expr* rhs)
        : Expr(kKind, span), op_(op), lhs_(lhs), rhs_(rhs) {}

    [[nodiscard]] BinaryOp op() const { return op_; }

    [[nodiscard]] Expr* lhs() const { return lhs_; }

    [[nodiscard]] Expr* rhs() const { return rhs_; }

private:
    BinaryOp op_;
    Expr* lhs_;
    Expr* rhs_;
};

// 代入 `x = 1`、複合代入 `x += 1`。
class AssignExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Assign;

    AssignExpr(source::Span span, AssignOp op, Expr* target, Expr* value)
        : Expr(kKind, span), op_(op), target_(target), value_(value) {}

    [[nodiscard]] AssignOp op() const { return op_; }

    // 代入先。代入できる式かどうかは意味解析で検査する。
    [[nodiscard]] Expr* target() const { return target_; }

    [[nodiscard]] Expr* value() const { return value_; }

private:
    AssignOp op_;
    Expr* target_;
    Expr* value_;
};

// 関数呼び出し `f(a, b)`。
class CallExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Call;

    // args と names は Arena に置いたものであること。names は名前付き引数 `tls: true` の名前で、
    // 空でなければ args と同じ長さ（名前のない引数は name が空）。名前付き引数がなければ空。
    CallExpr(source::Span span, Expr* callee, std::span<Expr*> args,
             std::span<Identifier> names = {})
        : Expr(kKind, span), callee_(callee), args_(args), names_(names) {}

    [[nodiscard]] Expr* callee() const { return callee_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

    [[nodiscard]] Expr* arg(std::size_t i) const { return args_.subspan(i, 1).front(); }

    // i 番目の引数の名前。名前のない引数なら nullptr。
    [[nodiscard]] const Identifier* arg_name(std::size_t i) const {
        if (i >= names_.size()) {
            return nullptr;
        }
        const Identifier& name = names_.subspan(i, 1).front();
        return name.name.empty() ? nullptr : &name;
    }

    [[nodiscard]] bool has_named_args() const { return !names_.empty(); }

private:
    Expr* callee_;
    std::span<Expr*> args_;
    std::span<Identifier> names_;
};

// メンバの参照 `a.b`（フィールド、メソッド、`Vec2.zero` のような static メンバ）。
// 何を指すかは意味解析で決める。
class MemberExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Member;

    MemberExpr(source::Span span, Expr* object, Identifier member, bool is_optional = false)
        : Expr(kKind, span), object_(object), member_(member), is_optional_(is_optional) {}

    [[nodiscard]] Expr* object() const { return object_; }

    // 構文エラーで名前を読めなかったときは member().name が空（エラーは報告済み）。
    // タプルの要素 `t.0` では、member().name が数字の並び（"0"）。
    [[nodiscard]] const Identifier& member() const { return member_; }

    // `a?.b`（a が null なら全体が null になる）なら true。
    [[nodiscard]] bool is_optional() const { return is_optional_; }

private:
    Expr* object_;
    Identifier member_;
    bool is_optional_;
};

// `this`（メソッドの中で、メソッドを呼んだ値を指す）。
class ThisExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::This;

    explicit ThisExpr(source::Span span) : Expr(kKind, span) {}
};

// `super`（派生 class のコンストラクタの最初の文 `super(...);` で、基底 class の
// コンストラクタを呼ぶ）。
class SuperExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Super;

    explicit SuperExpr(source::Span span) : Expr(kKind, span) {}
};

// struct のリテラルの 1 つのフィールドの値。名前付き（`y: 1.0`）なら name が空でない。
struct FieldInit {
    Identifier name;
    Expr* value = nullptr;
};

// 文字列補間の `{値:書式}` の 1 つ。
struct Interpolation {
    Expr* value = nullptr;
    // 書式指定（`:` の後ろ）。なければ空。
    std::string_view spec;
    // 書式指定の範囲（`:` を含む）。なければ値の直後の空の範囲。
    source::Span spec_span;
};

// 補間のある文字列リテラル `"x = {x}, pi = {pi:.2}"`。
class InterpolatedStringExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::InterpolatedString;

    // texts と holes は Arena に置いたものであること。texts は holes より 1 つ多く、
    // texts[0] holes[0] texts[1] holes[1] ... texts[n] の順に並ぶ（エスケープを解いた中身）。
    InterpolatedStringExpr(source::Span span, std::span<std::string_view> texts,
                           std::span<Interpolation> holes)
        : Expr(kKind, span), texts_(texts), holes_(holes) {}

    [[nodiscard]] std::span<const std::string_view> texts() const { return texts_; }

    [[nodiscard]] std::span<const Interpolation> holes() const { return holes_; }

private:
    std::span<std::string_view> texts_;
    std::span<Interpolation> holes_;
};

// リストリテラル `[1, 2, 3]`。
class ListLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::ListLiteral;

    // elements は Arena に置いたものであること。
    ListLiteralExpr(source::Span span, std::span<Expr*> elements)
        : Expr(kKind, span), elements_(elements) {}

    [[nodiscard]] std::span<Expr* const> elements() const { return elements_; }

private:
    std::span<Expr*> elements_;
};

// タプルのリテラル `(1, "a")`（要素は 2 個以上）。
class TupleLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::TupleLiteral;

    // elements は Arena に置いたものであること。
    TupleLiteralExpr(source::Span span, std::span<Expr*> elements)
        : Expr(kKind, span), elements_(elements) {}

    [[nodiscard]] std::span<Expr* const> elements() const { return elements_; }

private:
    std::span<Expr*> elements_;
};

// 辞書リテラルの 1 組 `キー: 値`。
struct MapEntry {
    Expr* key = nullptr;
    Expr* value = nullptr;
};

// 辞書リテラル `["a": 1, "b": 2]`（空の辞書は `[]` と書き、ListLiteralExpr になる）。
class MapLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::MapLiteral;

    // entries は Arena に置いたものであること。
    MapLiteralExpr(source::Span span, std::span<MapEntry> entries)
        : Expr(kKind, span), entries_(entries) {}

    [[nodiscard]] std::span<const MapEntry> entries() const { return entries_; }

private:
    std::span<MapEntry> entries_;
};

// 添字アクセス `xs[i]`。
class IndexExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Index;

    IndexExpr(source::Span span, Expr* object, Expr* index)
        : Expr(kKind, span), object_(object), index_(index) {}

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] Expr* index() const { return index_; }

private:
    Expr* object_;
    Expr* index_;
};

// ref 引数に渡す値 `ref x`。構文上は呼び出しの引数にだけ現れる。
class RefExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Ref;

    RefExpr(source::Span span, Expr* inner) : Expr(kKind, span), inner_(inner) {}

    [[nodiscard]] Expr* inner() const { return inner_; }

private:
    Expr* inner_;
};

// `x?`。x が Result で Err なら、その Err をそのまま関数から返す。Ok なら中の値。x が `T?` で
// null なら null を返し、値があれば中の値。
class TryExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Try;

    TryExpr(source::Span span, Expr* operand) : Expr(kKind, span), operand_(operand) {}

    [[nodiscard]] Expr* operand() const { return operand_; }

private:
    Expr* operand_;
};

// ラムダの引数 `int x` / `x`（型を省略すると、置かれた場所の関数型から決める）。
struct LambdaParam {
    // 省略したときは nullptr。
    TypeExpr* type = nullptr;
    Identifier name;
    source::Span span;
};

// ラムダの `[ref x, ref y]` で書いたキャプチャ。
struct LambdaCapture {
    Identifier name;
    source::Span span;
};

// ラムダ `(int x) => x * 2` / `(x) => x * 2` / `(string msg) { ... }`。
// 式の本体（`=> 式`）なら body_expr、ブロックの本体なら body_block を持つ（もう一方は nullptr）。
class LambdaExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Lambda;

    // params と captures は Arena に置いたものであること。
    LambdaExpr(source::Span span, std::span<LambdaCapture> captures, std::span<LambdaParam> params,
               Expr* body_expr, BlockStmt* body_block)
        : Expr(kKind, span), captures_(captures), params_(params), body_expr_(body_expr),
          body_block_(body_block) {}

    [[nodiscard]] std::span<const LambdaCapture> captures() const { return captures_; }

    [[nodiscard]] std::span<const LambdaParam> params() const { return params_; }

    [[nodiscard]] Expr* body_expr() const { return body_expr_; }

    [[nodiscard]] BlockStmt* body_block() const { return body_block_; }

private:
    std::span<LambdaCapture> captures_;
    std::span<LambdaParam> params_;
    Expr* body_expr_;
    BlockStmt* body_block_;
};

// struct のリテラル `Vec2{3.0, 4.0}` / `Vec2{y: 1.0}`。
class StructLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::StructLiteral;

    // inits は Arena に置いたものであること。
    StructLiteralExpr(source::Span span, Identifier type_name, std::span<FieldInit> inits,
                      std::span<TypeExpr* const> type_args = {})
        : Expr(kKind, span), type_name_(type_name), inits_(inits), type_args_(type_args) {}

    [[nodiscard]] const Identifier& type_name() const { return type_name_; }

    // 型引数 `Pair<int, string>{...}` の `<...>` の中（書かれた順）。なければ空。
    [[nodiscard]] std::span<TypeExpr* const> type_args() const { return type_args_; }

    // 書かれた順。
    [[nodiscard]] std::span<const FieldInit> inits() const { return inits_; }

private:
    Identifier type_name_;
    std::span<FieldInit> inits_;
    std::span<TypeExpr* const> type_args_;
};

class ErrorExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Error;

    explicit ErrorExpr(source::Span span) : Expr(kKind, span) {}
};

// ---------------------------------------------------------------------------
// パターン（match の腕）
// ---------------------------------------------------------------------------

enum class PatternKind : std::uint8_t {
    // `_`（何にでも当てはまり、値を捨てる）。
    Wildcard,
    // 名前 1 つ `x`。値を変数に取り出すか、値を持たないケース（`Red`）か。どちらかは意味解析で
    // 決める（照合する値の型の enum に、その名前の値を持たないケースがあればケース）。
    Name,
    // リテラル `1` / `-1` / `'a'` / `"text"` / `true`。
    Literal,
    // ケース `Circle(r)` / `Shape.Circle(r)` / `Color.Red`。
    Case,
    // 構文エラーで読めなかったところ（エラーは報告済み）。
    Error,
};

class Pattern {
public:
    [[nodiscard]] PatternKind kind() const { return kind_; }

    [[nodiscard]] source::Span span() const { return span_; }

protected:
    Pattern(PatternKind kind, source::Span span) : kind_(kind), span_(span) {}

private:
    PatternKind kind_;
    source::Span span_;
};

class WildcardPattern final : public Pattern {
public:
    static constexpr PatternKind kKind = PatternKind::Wildcard;

    explicit WildcardPattern(source::Span span) : Pattern(kKind, span) {}
};

class NamePattern final : public Pattern {
public:
    static constexpr PatternKind kKind = PatternKind::Name;

    explicit NamePattern(Identifier name) : Pattern(kKind, name.span), name_(name) {}

    [[nodiscard]] const Identifier& name() const { return name_; }

private:
    Identifier name_;
};

class LiteralPattern final : public Pattern {
public:
    static constexpr PatternKind kKind = PatternKind::Literal;

    // value は IntegerLiteralExpr / FloatLiteralExpr / CharLiteralExpr / StringLiteralExpr /
    // BoolLiteralExpr か、数値リテラルに `-` を付けた UnaryExpr。
    LiteralPattern(source::Span span, Expr* value) : Pattern(kKind, span), value_(value) {}

    [[nodiscard]] Expr* value() const { return value_; }

private:
    Expr* value_;
};

class CasePattern final : public Pattern {
public:
    static constexpr PatternKind kKind = PatternKind::Case;

    // args は Arena に置いたものであること。
    CasePattern(source::Span span, std::optional<Identifier> enum_name, Identifier name,
                std::span<Pattern*> args, bool has_parens)
        : Pattern(kKind, span), enum_name_(enum_name), name_(name), args_(args),
          has_parens_(has_parens) {}

    // `Shape.Circle(r)` の Shape。書かなければ std::nullopt。
    [[nodiscard]] const std::optional<Identifier>& enum_name() const { return enum_name_; }

    [[nodiscard]] const Identifier& name() const { return name_; }

    // 括弧の中のパターン（書かれた順）。
    [[nodiscard]] std::span<Pattern* const> args() const { return args_; }

    // `(...)` を書いたなら true（`Color.Red` なら false）。
    [[nodiscard]] bool has_parens() const { return has_parens_; }

private:
    std::optional<Identifier> enum_name_;
    Identifier name_;
    std::span<Pattern*> args_;
    bool has_parens_;
};

class ErrorPattern final : public Pattern {
public:
    static constexpr PatternKind kKind = PatternKind::Error;

    explicit ErrorPattern(source::Span span) : Pattern(kKind, span) {}
};

// match の腕 1 つ `パターン => 式` / `パターン => { ... }`。
struct MatchArm {
    Pattern* pattern = nullptr;
    // 腕の値の式。ブロックを書いたときは nullptr。
    Expr* value = nullptr;
    // 腕のブロック。式を書いたときは nullptr。
    BlockStmt* block = nullptr;
    // パターンから腕の終わりまで。
    source::Span span;
};

// `match (値) { パターン => 式, ... }`。
class MatchExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Match;

    // arms は Arena に置いたものであること。
    MatchExpr(source::Span span, Expr* subject, std::span<MatchArm> arms)
        : Expr(kKind, span), subject_(subject), arms_(arms) {}

    // 照合する値。
    [[nodiscard]] Expr* subject() const { return subject_; }

    // 腕（書かれた順。上から順に照合する）。
    [[nodiscard]] std::span<const MatchArm> arms() const { return arms_; }

private:
    Expr* subject_;
    std::span<MatchArm> arms_;
};

// ---------------------------------------------------------------------------
// 文
// ---------------------------------------------------------------------------

enum class StmtKind : std::uint8_t {
    Block,
    Expr,
    VarDecl,
    If,
    While,
    For,
    ForIn,
    Return,
    Break,
    Continue,
    Defer,
    Unsafe,
};

class Stmt {
public:
    [[nodiscard]] StmtKind kind() const { return kind_; }

    [[nodiscard]] source::Span span() const { return span_; }

protected:
    Stmt(StmtKind kind, source::Span span) : kind_(kind), span_(span) {}

private:
    StmtKind kind_;
    source::Span span_;
};

// `{ ... }`
class BlockStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Block;

    // stmts は Arena に置いたものであること。
    BlockStmt(source::Span span, std::span<Stmt*> stmts) : Stmt(kKind, span), stmts_(stmts) {}

    [[nodiscard]] std::span<Stmt* const> stmts() const { return stmts_; }

private:
    std::span<Stmt*> stmts_;
};

// `式;`
class ExprStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Expr;

    ExprStmt(source::Span span, Expr* expr) : Stmt(kKind, span), expr_(expr) {}

    [[nodiscard]] Expr* expr() const { return expr_; }

private:
    Expr* expr_;
};

// 変数の宣言 `int x = 1;` / `int x;` / `const int x = 1;`。
class VarDeclStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::VarDecl;

    VarDeclStmt(source::Span span, bool is_const, TypeExpr* type, Identifier name, Expr* init)
        : Stmt(kKind, span), is_const_(is_const), type_(type), name_(name), init_(init) {}

    // `const` が付いていれば true（再代入できない）。
    [[nodiscard]] bool is_const() const { return is_const_; }

    [[nodiscard]] TypeExpr* type() const { return type_; }

    [[nodiscard]] const Identifier& name() const { return name_; }

    // 初期化式。`int x;` のように省略したときは nullptr。
    [[nodiscard]] Expr* init() const { return init_; }

private:
    bool is_const_;
    TypeExpr* type_;
    Identifier name_;
    Expr* init_;
};

// `if (cond) then else else_branch`
class IfStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::If;

    IfStmt(source::Span span, Expr* cond, Stmt* then_branch, Stmt* else_branch,
           VarDeclStmt* binding = nullptr)
        : Stmt(kKind, span), cond_(cond), then_branch_(then_branch), else_branch_(else_branch),
          binding_(binding) {}

    // 条件。`if (T x = opt)` なら取り出す `T?` の値（opt）。
    [[nodiscard]] Expr* cond() const { return cond_; }

    // `if (T x = opt)` の `T x`（初期化式は持たず、cond が初期化式になる）。なければ nullptr。
    [[nodiscard]] VarDeclStmt* binding() const { return binding_; }

    [[nodiscard]] Stmt* then_branch() const { return then_branch_; }

    // else がなければ nullptr。`else if` は IfStmt になる。
    [[nodiscard]] Stmt* else_branch() const { return else_branch_; }

private:
    Expr* cond_;
    Stmt* then_branch_;
    Stmt* else_branch_;
    VarDeclStmt* binding_;
};

// `while (cond) body`
class WhileStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::While;

    WhileStmt(source::Span span, Expr* cond, Stmt* body)
        : Stmt(kKind, span), cond_(cond), body_(body) {}

    [[nodiscard]] Expr* cond() const { return cond_; }

    [[nodiscard]] Stmt* body() const { return body_; }

private:
    Expr* cond_;
    Stmt* body_;
};

// C スタイルの for `for (init; cond; step) body`。
class ForStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::For;

    ForStmt(source::Span span, Stmt* init, Expr* cond, Expr* step, Stmt* body)
        : Stmt(kKind, span), init_(init), cond_(cond), step_(step), body_(body) {}

    // VarDeclStmt か ExprStmt。省略したときは nullptr。
    [[nodiscard]] Stmt* init() const { return init_; }

    // 省略したとき（無限ループ）は nullptr。
    [[nodiscard]] Expr* cond() const { return cond_; }

    // 省略したときは nullptr。
    [[nodiscard]] Expr* step() const { return step_; }

    [[nodiscard]] Stmt* body() const { return body_; }

private:
    Stmt* init_;
    Expr* cond_;
    Expr* step_;
    Stmt* body_;
};

// 範囲 for `for (auto x in xs) body` / `for (int i in 0..10) body`。
class ForInStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::ForIn;

    // range_end が nullptr でなければ範囲 `iterable..range_end`（iterable は範囲の始まり）。
    // value_name があれば分割代入 `auto (k, v)`（name がキー、value_name が値）。
    ForInStmt(source::Span span, TypeExpr* type, Identifier name,
              std::optional<Identifier> value_name, Expr* iterable, Expr* range_end, Stmt* body)
        : Stmt(kKind, span), type_(type), name_(name), value_name_(value_name), iterable_(iterable),
          range_end_(range_end), body_(body) {}

    // ループ変数の型（`auto` なら AutoTypeExpr）。
    [[nodiscard]] TypeExpr* type() const { return type_; }

    [[nodiscard]] const Identifier& name() const { return name_; }

    // 分割代入 `auto (k, v)` の 2 つ目の名前。分割代入でなければ std::nullopt。
    [[nodiscard]] const std::optional<Identifier>& value_name() const { return value_name_; }

    // 要素を順に取り出す値（リスト）か、範囲の始まり。
    [[nodiscard]] Expr* iterable() const { return iterable_; }

    // 範囲 `a..b` の終わり（b は含まない）。範囲でなければ nullptr。
    [[nodiscard]] Expr* range_end() const { return range_end_; }

    [[nodiscard]] Stmt* body() const { return body_; }

private:
    TypeExpr* type_;
    Identifier name_;
    std::optional<Identifier> value_name_;
    Expr* iterable_;
    Expr* range_end_;
    Stmt* body_;
};

// `return;` / `return value;`
class ReturnStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Return;

    ReturnStmt(source::Span span, Expr* value) : Stmt(kKind, span), value_(value) {}

    // `return;` のときは nullptr。
    [[nodiscard]] Expr* value() const { return value_; }

private:
    Expr* value_;
};

// `defer body`。body（式文かブロック）を、囲むスコープを抜けるときに実行する。
class DeferStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Defer;

    DeferStmt(source::Span span, Stmt* body) : Stmt(kKind, span), body_(body) {}

    [[nodiscard]] Stmt* body() const { return body_; }

private:
    Stmt* body_;
};

// `unsafe { ... }`。中では生ポインタの参照外しなど、安全検査を外す操作ができる
// （docs/spec.md §5.8）。
class UnsafeStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Unsafe;

    UnsafeStmt(source::Span span, BlockStmt* body) : Stmt(kKind, span), body_(body) {}

    [[nodiscard]] BlockStmt* body() const { return body_; }

private:
    BlockStmt* body_;
};

class BreakStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Break;

    explicit BreakStmt(source::Span span) : Stmt(kKind, span) {}
};

class ContinueStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Continue;

    explicit ContinueStmt(source::Span span) : Stmt(kKind, span) {}
};

// ---------------------------------------------------------------------------
// 宣言
// ---------------------------------------------------------------------------

enum class DeclKind : std::uint8_t {
    Function,
    Struct,
    Enum,
};

// `extern cpp "名前空間" { ... }`（docs/spec.md §9.1 の Phase 1）の中に書いた宣言の情報。
struct ExternCpp {
    // C++ の名前空間（`"fmt"`、`"mylib::detail"`）。書かなければ空（グローバル名前空間）。
    std::string_view ns;
    std::string_view specialization{};
    // `extern` から `{` の前まで。
    source::Span span;
};

class Decl {
public:
    [[nodiscard]] DeclKind kind() const { return kind_; }

    [[nodiscard]] source::Span span() const { return span_; }

    // トップレベルの宣言に `public` を付けていれば true（ほかのモジュールから使える）。
    [[nodiscard]] bool is_public() const { return is_public_; }

    // 構文解析が `public` を読んだときに呼ぶ。
    void set_public() { is_public_ = true; }

    // `extern cpp { ... }` の中の宣言（C++ の関数・型の宣言）なら、その情報。そうでなければ
    // nullptr。struct のメソッドにも、持ち主の struct と同じものを付ける。
    [[nodiscard]] const ExternCpp* extern_cpp() const { return extern_cpp_; }

    // 構文解析が使う。info は Arena に置いたものであること。
    void set_extern_cpp(const ExternCpp* info) { extern_cpp_ = info; }

protected:
    Decl(DeclKind kind, source::Span span) : kind_(kind), span_(span) {}

private:
    DeclKind kind_;
    source::Span span_;
    bool is_public_ = false;
    const ExternCpp* extern_cpp_ = nullptr;
};

// 型引数の宣言 `T` / `T: Comparable`（ジェネリックな関数・struct・class の `<...>` の中）。
struct TypeParam {
    Identifier name;
    // 制約（`T: A + B` の A, B。書かれた順）。Arena に置いたもの。
    std::span<Identifier> constraints;
};

// 関数の引数 `int a`。
struct Param {
    TypeExpr* type = nullptr;
    // 構文エラーで名前を読めなかったときは name.name が空（エラーは報告済み）。
    Identifier name;
    // デフォルト引数 `int port = 80` の値。なければ nullptr。
    Expr* default_value = nullptr;
    // `ref int x`（呼び出し元の変数を書き換える引数）なら true。
    bool is_ref = false;
    // `const ref Handle h`（呼び出し元の値を借りて読むだけの引数）なら true。
    bool is_const_ref = false;
    // `escaping fn(int) f`（関数の外に持ち出してよい関数型の引数）なら true。
    bool is_escaping = false;
    // 型から名前まで（デフォルト引数があればその値まで）の範囲。
    source::Span span;
};

// 演算子オーバーロードで定義できる演算子（`Vec2 operator+(Vec2 o) const`）。
// `-` は引数がなければ単項の符号反転、1 つあれば二項の減算。
enum class OverloadableOp : std::uint8_t {
    Add, // +
    Sub, // -
    Mul, // *
    Div, // /
    Rem, // %
    Eq,  // ==
    Ne,  // !=
    Lt,  // <
    Le,  // <=
    Gt,  // >
    Ge,  // >=
};

[[nodiscard]] std::string_view op_spelling(OverloadableOp op);

// メンバのアクセス修飾子。書かなければ Default（class では private、struct では public）。
enum class Access : std::uint8_t {
    Default,
    Public,
    Private,
    Protected,
};

// 関数の種類。コンストラクタ・デストラクタは class のメンバにだけ書ける。
enum class FunctionKind : std::uint8_t {
    Normal,
    // `Node(int v) { ... }`。名前は class の名前、戻り値の型は `void` として表す。
    Constructor,
    // `~Node() { ... }`。名前は class の名前、戻り値の型は `void` として表す。
    Destructor,
};

// 関数とメソッドに付く修飾。
struct FunctionModifiers {
    FunctionKind kind = FunctionKind::Normal;
    Access access = Access::Default;
    // `static`（struct の static メソッド）。
    bool is_static = false;
    // 引数の後ろの `const`（自身を書き換えないメソッド）。
    bool is_const = false;
    // `virtual`（派生 class でオーバーライドできるメソッド）。
    bool is_virtual = false;
    // `override`（基底 class の virtual メソッドをオーバーライドする）。
    bool is_override = false;
    // 演算子オーバーロード（`operator+`）なら、その演算子。
    std::optional<OverloadableOp> op;
    // `unsafe`（呼ぶ側も unsafe の中でなければならない関数。docs/spec.md §5.8）。
    bool is_unsafe = false;
    // `extern cpp` の中の定数 `const i32 GLFW_KEY_ESCAPE;`（引数のない関数として表す。
    // 名前だけで値として使う）。
    bool is_constant = false;
    bool noalloc = false;
};

// 関数の宣言 `int add(int a, int b) { ... }`。struct のメソッドもこれで表す。
class FunctionDecl final : public Decl {
public:
    static constexpr DeclKind kKind = DeclKind::Function;

    // params は Arena に置いたものであること。
    // type_params も Arena に置いたものであること。
    FunctionDecl(source::Span span, TypeExpr* return_type, Identifier name, std::span<Param> params,
                 BlockStmt* body, FunctionModifiers modifiers = FunctionModifiers(),
                 std::span<TypeParam> type_params = {})
        : Decl(kKind, span), return_type_(return_type), name_(name), params_(params), body_(body),
          modifiers_(modifiers), type_params_(type_params) {}

    // 型引数 `T max<T>(...)` の `<...>` の中（書かれた順）。ジェネリックでなければ空。
    [[nodiscard]] std::span<const TypeParam> type_params() const { return type_params_; }

    [[nodiscard]] const FunctionModifiers& modifiers() const { return modifiers_; }

    [[nodiscard]] bool is_static() const { return modifiers_.is_static; }

    [[nodiscard]] bool is_const() const { return modifiers_.is_const; }

    [[nodiscard]] FunctionKind function_kind() const { return modifiers_.kind; }

    [[nodiscard]] bool is_virtual() const { return modifiers_.is_virtual; }

    [[nodiscard]] bool is_override() const { return modifiers_.is_override; }

    [[nodiscard]] bool is_unsafe() const { return modifiers_.is_unsafe; }

    [[nodiscard]] bool is_constant() const { return modifiers_.is_constant; }

    [[nodiscard]] Access access() const { return modifiers_.access; }

    [[nodiscard]] TypeExpr* return_type() const { return return_type_; }

    [[nodiscard]] const Identifier& name() const { return name_; }

    [[nodiscard]] std::span<const Param> params() const { return params_; }

    // 本体。interface のメソッドの宣言（`void draw() const;`）では nullptr。
    [[nodiscard]] BlockStmt* body() const { return body_; }

private:
    TypeExpr* return_type_;
    Identifier name_;
    std::span<Param> params_;
    BlockStmt* body_;
    FunctionModifiers modifiers_;
    std::span<TypeParam> type_params_;
};

// struct のフィールド `float x = 0.0;` / `static int count = 0;`。
struct FieldDecl {
    Access access = Access::Default;
    bool is_static = false;
    // `weak T? parent;`（弱い参照）なら true。
    bool is_weak = false;
    // `const int id;`（作った後で書き換えられないフィールド）なら true。
    bool is_const = false;
    TypeExpr* type = nullptr;
    // 構文エラーで名前を読めなかったときは name.name が空（エラーは報告済み）。
    Identifier name;
    // デフォルト値。なければ nullptr。
    Expr* default_value = nullptr;
    source::Span span;
};

// struct と class のどちらか。
enum class RecordKind : std::uint8_t {
    Struct,
    Class,
    // `interface Drawable { void draw() const; }`。メソッドは本体のない宣言だけ。
    Interface,
};

// struct の宣言 `struct Vec2 { ... };`。class の宣言 `class Node { ... };` もこれで表す。
class StructDecl final : public Decl {
public:
    static constexpr DeclKind kKind = DeclKind::Struct;

    // fields と methods は Arena に置いたものであること。
    // bases は Arena に置いたものであること。
    // type_params も Arena に置いたものであること。
    StructDecl(source::Span span, Identifier name, std::span<FieldDecl> fields,
               std::span<FunctionDecl*> methods, RecordKind record_kind = RecordKind::Struct,
               std::span<Identifier> bases = {}, std::span<TypeParam> type_params = {},
               bool is_unique = false, bool is_shared = false)
        : Decl(kKind, span), name_(name), fields_(fields), methods_(methods),
          record_kind_(record_kind), bases_(bases), type_params_(type_params),
          is_unique_(is_unique), is_shared_(is_shared) {}

    // `unique struct`（コピーできない値型。docs/spec.md §5.6）なら true。
    [[nodiscard]] bool is_unique() const { return is_unique_; }

    // `shared class`（別のスレッドに渡せる class。docs/spec.md §14.1）なら true。
    [[nodiscard]] bool is_shared() const { return is_shared_; }

    // 型引数 `class Stack<T>` の `<...>` の中（書かれた順）。ジェネリックでなければ空。
    [[nodiscard]] std::span<const TypeParam> type_params() const { return type_params_; }

    // `class Circle : Shape` の `:` の後ろに書いた名前（書かれた順）。
    [[nodiscard]] std::span<const Identifier> bases() const { return bases_; }

    [[nodiscard]] const Identifier& name() const { return name_; }

    [[nodiscard]] RecordKind record_kind() const { return record_kind_; }

    [[nodiscard]] bool is_class() const { return record_kind_ == RecordKind::Class; }

    [[nodiscard]] bool is_interface() const { return record_kind_ == RecordKind::Interface; }

    // フィールド（static のものも含む。書かれた順）。
    [[nodiscard]] std::span<const FieldDecl> fields() const { return fields_; }

    // メソッド（static のもの、演算子、コンストラクタ、デストラクタも含む。書かれた順）。
    [[nodiscard]] std::span<FunctionDecl* const> methods() const { return methods_; }

private:
    Identifier name_;
    std::span<FieldDecl> fields_;
    std::span<FunctionDecl*> methods_;
    RecordKind record_kind_;
    std::span<Identifier> bases_;
    std::span<TypeParam> type_params_;
    bool is_unique_;
    bool is_shared_;
};

// enum のケースが持つ値 1 つ `float radius`（名前は省略できる）。
struct EnumFieldDecl {
    TypeExpr* type = nullptr;
    // 名前。省略したときは name.name が空。
    Identifier name;
};

// enum のケース 1 つ `Red` / `Circle(float radius)`。
struct EnumCaseDecl {
    Identifier name;
    // ケースが持つ値（書かれた順）。Arena に置いたもの。
    std::span<EnumFieldDecl> fields;
    // ケースの名前から値の `)` まで。
    source::Span span;
};

// enum の宣言 `enum Color { Red, Green, Blue };` / `enum Shape { Circle(float r), ... };`。
class EnumDecl final : public Decl {
public:
    static constexpr DeclKind kKind = DeclKind::Enum;

    // cases は Arena に置いたものであること。
    EnumDecl(source::Span span, Identifier name, std::span<EnumCaseDecl> cases)
        : Decl(kKind, span), name_(name), cases_(cases) {}

    [[nodiscard]] const Identifier& name() const { return name_; }

    // ケース（書かれた順）。
    [[nodiscard]] std::span<const EnumCaseDecl> cases() const { return cases_; }

private:
    Identifier name_;
    std::span<EnumCaseDecl> cases_;
};

// ---------------------------------------------------------------------------
// ファイル
// ---------------------------------------------------------------------------

// `import geometry.vec;` / `import geometry.vec { Vec2, dot };`（docs/spec.md §10）。
//
// `{ ... }` のない import では、パスの最後の名前（`vec`）でモジュールの公開された名前を
// `vec.Vec2` のように使える。構文解析は、ファイルの残りの `vec . Vec2` を 1 つの名前
// `vec.Vec2`（Identifier）にまとめる。`{ ... }` のある import は、書いた名前をそのまま使える
// ようにする。
struct ImportDecl {
    // モジュールのパス（`geometry`, `vec`）。Arena に置いたもの。
    std::span<Identifier> path;
    // `{ Vec2, dot }` の名前。Arena に置いたもの。
    std::span<Identifier> names;
    // `{ ... }` を書いたなら true（空の `{}` でも true）。
    bool has_names = false;
    // `import` から `;` まで。
    source::Span span;
    // パスを書いた所（`geometry.vec`）。
    source::Span path_span;
};

// `import cpp "<vector>";` / `import cpp "mylib.hpp";`（C++ のヘッダのインクルード。
// docs/spec.md §9）。
struct CppInclude {
    // `<vector>`（`<...>` で囲めばシステムのヘッダ）か `mylib.hpp`。
    std::string_view header;
    source::Span span;
};

// 1 つのソースファイルを構文解析した結果。
struct File {
    source::FileId file{};
    // ファイルの先頭の import（書かれた順）。Arena に置いたもの。
    std::span<ImportDecl> imports;
    // ファイルの先頭の `import cpp "...";`（書かれた順）。Arena に置いたもの。
    std::span<CppInclude> cpp_includes;
    // トップレベルの宣言（書かれた順）。Arena に置いたもの。
    std::span<Decl*> decls;
};

} // namespace kirx::ast
