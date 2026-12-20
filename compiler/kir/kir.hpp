#pragma once

// KIR（kirx の型付き中間表現。docs/spec.md §2、docs/tech-stack.md §2.3）。
//
// 意味解析を通った AST を、バックエンド（今は C++ 生成。将来は LLVM なども）が扱いやすい形に
// したもの。AST との違いは次のとおり。
//
//   - すべての式が型を持つ。名前は解決済みで、変数は Local、関数は Function を直接指す。
//   - 構文だけの情報を落とす。括弧（ParenExpr）はなく、`-128` のような負のリテラルは
//     1 つの定数（IntConstExpr）になる。
//   - 形をそろえる。if の枝とループの本体は必ず BlockStmt。while と C スタイルの for は
//     LoopStmt 1 つで表す（for の初期化部は、LoopStmt を囲む BlockStmt の中に置く）。
//   - 代入と複合代入、前置・後置の ++ / -- を別の種類に分ける。
//   - match は if の連なりにする。式として書いた match は、変換の途中では SeqExpr（文を
//     実行してから値を求める式）で表し、lower() の最後に flatten()（kir/flatten.hpp）で
//     式の外の文に展開する。lower() の返す Module の式には文が入っていない。
//
// 制御の流れは構造のまま（if / ループ / break / continue）で持ち、基本ブロックには分けない。
// C++ 生成ではこの方が読みやすいコードになるため。制御フローグラフが必要になったら
// （M6 の「最後の使用」の解析など）、KIR から作る。
//
// 各ノードはソース上の範囲（span()）を持つ。C++ 生成で `#line` を出すのに使う。
//
// ノードは Module が持つ Arena に作り、Module と一緒にまとめて解放する（AST と同じく、
// どのノードも trivially destructible に保つ）。名前と文字列は Module の Arena にコピーするので、
// Module は AST や意味解析の結果より長く生きてよい（ただし span() の指すソースファイルは別）。
//
// 種類の判定と変換は AST と同じく isa<T>() / dyn_cast<T>() / cast<T>() を使う。
//
// 今は M1 の範囲（関数、整数・bool、演算子、ローカル変数、if / ループ、return、関数呼び出し、
// println）だけを表す。

#include "ast/arena.hpp"
#include "ast/ast.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kirx::kir {

using ast::cast;
using ast::dyn_cast;
using ast::isa;
using sema::Type;
using sema::TypeKind;

class Function;
class Struct;
class Field;
class Stmt;
class BlockStmt;
class Flattener;

// ---------------------------------------------------------------------------
// ローカル変数
// ---------------------------------------------------------------------------

// 関数の引数か、ローカル変数。
class Local {
public:
    Local(std::string_view name, Type type, bool is_param, std::uint32_t index, source::Span span,
          bool is_const = false, bool is_ref = false, bool is_const_ref = false)
        : name_(name), type_(type), is_param_(is_param), is_const_(is_const), is_ref_(is_ref),
          is_const_ref_(is_const_ref), index_(index), span_(span) {}

    // `const` の変数なら true。
    [[nodiscard]] bool is_const() const { return is_const_; }

    // ref 引数（呼び出し元の変数を指す）なら true。
    [[nodiscard]] bool is_ref() const { return is_ref_; }

    // const ref 引数（呼び出し元の値を借りて読むだけ）なら true。
    [[nodiscard]] bool is_const_ref() const { return is_const_ref_; }

    // ソースに書かれた名前。同じ関数の中に同じ名前の Local がいくつもありうる（内側の
    // スコープで隠した場合）ので、バックエンドで名前を付けるときは index() で区別すること。
    [[nodiscard]] std::string_view name() const { return name_; }

    [[nodiscard]] Type type() const { return type_; }

    [[nodiscard]] bool is_param() const { return is_param_; }

    // 関数の中での通し番号（0 から。引数が先で、ローカル変数は宣言した順）。
    // Function::locals() の添字と同じ。
    [[nodiscard]] std::uint32_t index() const { return index_; }

    // 宣言したところの名前の範囲。
    [[nodiscard]] source::Span span() const { return span_; }

private:
    std::string_view name_;
    Type type_;
    bool is_param_;
    bool is_const_;
    bool is_ref_;
    bool is_const_ref_;
    std::uint32_t index_;
    source::Span span_;
};

// ---------------------------------------------------------------------------
// 式
// ---------------------------------------------------------------------------

enum class ExprKind : std::uint8_t {
    IntConst,
    FloatConst,
    CharConst,
    BoolConst,
    StringConst,
    LocalRef,
    Unary,
    Binary,
    IncDec,
    Assign,
    CompoundAssign,
    Call,
    BuiltinCall,
    Convert,
    Field,
    StaticField,
    This,
    MethodCall,
    StructLiteral,
    New,
    Chain,
    ChainValue,
    Interpolate,
    ListLiteral,
    Index,
    EnumCase,
    CaseTest,
    CaseField,
    Seq,
    Lambda,
    Invoke,
    FunctionRef,
    TupleField,
    AddrOf,
    Deref,
};

enum class UnaryOp : std::uint8_t {
    Neg,    // -x
    Not,    // !x
    BitNot, // ~x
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
    LogicalAnd, // && （右辺は左辺が true のときだけ評価する）
    LogicalOr,  // || （右辺は左辺が false のときだけ評価する）
};

// 演算子の綴り（"-", "+" など）。
[[nodiscard]] std::string_view op_spelling(UnaryOp op);
[[nodiscard]] std::string_view op_spelling(BinaryOp op);

// 比較演算子（==, !=, <, <=, >, >=）なら true。結果は bool で、両辺は同じ型。
[[nodiscard]] bool is_comparison(BinaryOp op);

// 論理演算子（&&, ||）なら true。
[[nodiscard]] bool is_logical(BinaryOp op);

// シフト（<<, >>）なら true。右辺（シフトする量）だけは左辺と違う整数型でありうる。
[[nodiscard]] bool is_shift(BinaryOp op);

class Expr {
public:
    [[nodiscard]] ExprKind kind() const { return kind_; }

    // 式の型。TypeKind::Error になることはない（意味解析でエラーがあれば KIR は作らない）。
    [[nodiscard]] Type type() const { return type_; }

    [[nodiscard]] source::Span span() const { return span_; }

protected:
    Expr(ExprKind kind, Type type, source::Span span) : kind_(kind), type_(type), span_(span) {}

private:
    ExprKind kind_;
    Type type_;
    source::Span span_;
};

// 整数の定数。型は決まっていて、値はその型の範囲に収まる。
class IntConstExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::IntConst;

    // bits は値を 2 の補数で 64 ビットに表したもの（`-1` の i32 なら 0xFFFF'FFFF'FFFF'FFFF）。
    IntConstExpr(source::Span span, Type type, std::uint64_t bits)
        : Expr(kKind, type, span), bits_(bits) {}

    // 値を 2 の補数で 64 ビットに表したもの。
    [[nodiscard]] std::uint64_t bits() const { return bits_; }

    // 符号付きの型のときの値。
    [[nodiscard]] std::int64_t signed_value() const { return static_cast<std::int64_t>(bits_); }

    // 符号なしの型のときの値。
    [[nodiscard]] std::uint64_t unsigned_value() const { return bits_; }

    // 負の値なら true（符号なしの型では常に false）。
    [[nodiscard]] bool is_negative() const {
        return type().is_signed_integer() && signed_value() < 0;
    }

private:
    std::uint64_t bits_;
};

class BoolConstExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::BoolConst;

    BoolConstExpr(source::Span span, bool value)
        : Expr(kKind, TypeKind::Bool, span), value_(value) {}

    [[nodiscard]] bool value() const { return value_; }

private:
    bool value_;
};

// 浮動小数の定数。f32 の定数も、f32 で表せる値を double で持つ。
class FloatConstExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::FloatConst;

    FloatConstExpr(source::Span span, Type type, double value)
        : Expr(kKind, type, span), value_(value) {}

    [[nodiscard]] double value() const { return value_; }

private:
    double value_;
};

// 文字の定数（Unicode スカラ値）。
class CharConstExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::CharConst;

    CharConstExpr(source::Span span, char32_t value)
        : Expr(kKind, TypeKind::Char, span), value_(value) {}

    [[nodiscard]] char32_t value() const { return value_; }

private:
    char32_t value_;
};

// 文字列の定数（M1 では println に渡すことしかできない）。
class StringConstExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::StringConst;

    // value はエスケープを解いた中身（UTF-8）で、Module の Arena に置いたものであること。
    StringConstExpr(source::Span span, std::string_view value)
        : Expr(kKind, TypeKind::String, span), value_(value) {}

    // エスケープを解いた中身。NUL 文字を含むこともある。
    [[nodiscard]] std::string_view value() const { return value_; }

private:
    std::string_view value_;
};

// ローカル変数（引数を含む）の参照。値として読むときにも、代入先としても使う。
class LocalRefExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::LocalRef;

    LocalRefExpr(source::Span span, const Local& local)
        : Expr(kKind, local.type(), span), local_(&local) {}

    [[nodiscard]] const Local& local() const { return *local_; }

    // 変数の最後の使用で、値をコピーせずに移してよい（C++ では std::move する）なら true。
    // mark_last_uses() が決める。
    [[nodiscard]] bool is_move() const { return is_move_; }

    void set_move() { is_move_ = true; }

private:
    const Local* local_;
    bool is_move_ = false;
};

// 単項演算。型はオペランドと同じ（Not は bool、Neg は符号付き整数、BitNot は整数）。
class UnaryExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Unary;

    UnaryExpr(source::Span span, UnaryOp op, Expr* operand)
        : Expr(kKind, operand->type(), span), op_(op), operand_(operand) {}

    [[nodiscard]] UnaryOp op() const { return op_; }

    [[nodiscard]] Expr* operand() const { return operand_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    UnaryOp op_;
    Expr* operand_;
};

// 二項演算。比較と論理演算の型は bool、それ以外は左辺と同じ型。
class BinaryExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Binary;

    BinaryExpr(source::Span span, Type type, BinaryOp op, Expr* lhs, Expr* rhs)
        : Expr(kKind, type, span), op_(op), lhs_(lhs), rhs_(rhs) {}

    [[nodiscard]] BinaryOp op() const { return op_; }

    [[nodiscard]] Expr* lhs() const { return lhs_; }

    [[nodiscard]] Expr* rhs() const { return rhs_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    BinaryOp op_;
    Expr* lhs_;
    Expr* rhs_;
};

// `++x` / `--x` / `x++` / `x--`。型は代入先と同じ（整数）。
class IncDecExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::IncDec;

    IncDecExpr(source::Span span, bool increment, bool prefix, Expr* target)
        : Expr(kKind, target->type(), span), increment_(increment), prefix_(prefix),
          target_(target) {}

    // ++ なら true、-- なら false。
    [[nodiscard]] bool is_increment() const { return increment_; }

    // 前置（`++x`。式の値は書き換えた後の値）なら true、後置（`x++`。書き換える前の値）なら false。
    [[nodiscard]] bool is_prefix() const { return prefix_; }

    // 書き換える場所（今は LocalRefExpr だけ）。
    [[nodiscard]] Expr* target() const { return target_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    bool increment_;
    bool prefix_;
    Expr* target_;
};

// 代入 `x = v`。型は代入先と同じで、式の値は代入した後の値。
class AssignExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Assign;

    AssignExpr(source::Span span, Expr* target, Expr* value)
        : Expr(kKind, target->type(), span), target_(target), value_(value) {}

    // 代入先（今は LocalRefExpr だけ）。
    [[nodiscard]] Expr* target() const { return target_; }

    [[nodiscard]] Expr* value() const { return value_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* target_;
    Expr* value_;
};

// 複合代入 `x += v` など。`x = x op v` と同じ意味（ただし x は 1 回だけ評価する）。
// 型は代入先と同じで、式の値は代入した後の値。
class CompoundAssignExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::CompoundAssign;

    // op は算術・ビット演算・シフトのどれか（比較と論理演算は使えない）。
    CompoundAssignExpr(source::Span span, BinaryOp op, Expr* target, Expr* value)
        : Expr(kKind, target->type(), span), op_(op), target_(target), value_(value) {}

    [[nodiscard]] BinaryOp op() const { return op_; }

    // 代入先（今は LocalRefExpr だけ）。
    [[nodiscard]] Expr* target() const { return target_; }

    // シフトのときは、target と違う整数型でありうる。
    [[nodiscard]] Expr* value() const { return value_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    BinaryOp op_;
    Expr* target_;
    Expr* value_;
};

// ソースに書かれた関数の呼び出し。引数は書かれた順（左から右）に評価する。
class CallExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Call;

    // args と order は Module の Arena に置いたものであること。args は引数の順に並べる。
    // order は引数を評価する順（args の位置）で、空なら左から順に評価する。
    // type は呼び出しの型（ジェネリックな関数なら、戻り値の型の型引数を置き換えたもの）。
    // 省略すると callee の戻り値の型。
    CallExpr(source::Span span, const Function& callee, std::span<Expr*> args,
             std::span<std::uint32_t> order = {}, std::optional<Type> type = std::nullopt);

    [[nodiscard]] const Function& callee() const { return *callee_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

    // 引数を評価する順（args の位置）。空なら左から順に評価する。名前付き引数を引数の順と
    // 違う順に書いたときに使う。
    [[nodiscard]] std::span<const std::uint32_t> order() const { return order_; }

    // ジェネリックな関数なら、型引数の値（Function::type_params() の順）。
    [[nodiscard]] std::span<const Type> type_args() const { return type_args_; }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_type_args(std::span<const Type> type_args) { type_args_ = type_args; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    const Function* callee_;
    std::span<Expr*> args_;
    std::span<std::uint32_t> order_;
    std::span<const Type> type_args_;
};

// メソッドの呼び出し `obj.f(args)`。static メソッドなら object は nullptr（`Vec2.zero()`）。
// 演算子オーバーロード（`a + b` → `a.operator+(b)`）もこれで表す。
class MethodCallExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::MethodCall;

    // args と order は Module の Arena に置いたものであること（CallExpr と同じ）。
    // type は CallExpr と同じ（ジェネリックな型のメソッドなら、型引数を置き換えた戻り値の型）。
    MethodCallExpr(source::Span span, Expr* object, const Function& method, std::span<Expr*> args,
                   std::span<std::uint32_t> order = {}, std::optional<Type> type = std::nullopt);

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] const Function& method() const { return *method_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

    // 引数を評価する順（CallExpr::order() と同じ）。呼ぶ値は引数より先に評価する。
    [[nodiscard]] std::span<const std::uint32_t> order() const { return order_; }

    // メソッド自身がジェネリックなら、その型引数の値（Function::type_params() の順）。
    [[nodiscard]] std::span<const Type> type_args() const { return type_args_; }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_type_args(std::span<const Type> type_args) { type_args_ = type_args; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* object_;
    const Function* method_;
    std::span<Expr*> args_;
    std::span<std::uint32_t> order_;
    std::span<const Type> type_args_;
};

// 組み込み関数。
enum class Builtin : std::uint8_t {
    // `println(x)`: 引数は 1 つで、数値・bool・char・文字列。改行を付けて標準出力に書く。型は
    // void。
    Println,
    // `print(x)`: println と同じだが、改行を付けない。
    Print,
    // 標準ライブラリの関数（BuiltinCallExpr::native() がランタイムの関数の名前）。メソッドなら
    // 受け手が最初の引数。
    Native,
    // `s.len`: 引数は文字列 1 つ。バイト数を i32 で返す。
    StringLen,
    // `s.split(sep)`: 引数は文字列と区切り。List<string> を返す。
    StringSplit,
    // `s.chars()`: 引数は文字列。List<char> を返す。
    StringChars,
    // `s.contains(part)`: bool を返す。
    StringContains,
    // `xs.len`: 引数はリスト 1 つ。要素の数を i32 で返す。
    ListLen,
    ListCapacity,
    // `xs.push(v)`: リストを書き換える（最初の引数は代入先として使える式）。
    ListPush,
    // `xs.pop()`: リストを書き換え、最後の要素を返す。
    ListPop,
    // `xs.clear()`: リストを書き換える。
    WithSlice,
    WithSpan,
    ListReserve,
    ListSetAllocator,
    ListClear,
    ListClearKeepCapacity,
    // `xs.contains(v)`: bool を返す。
    ListContains,
    // `xs.map(f)`: 引数はリストと関数。各要素に f を適用した新しいリストを返す。
    ListMap,
    // `xs.filter(f)`: f が true を返す要素だけの新しいリストを返す。
    ListFilter,
    // `xs.reduce(init, f)`: 引数はリスト・初期値・関数。init から始めて f(acc, x) を順に
    // 適用した値を返す。
    ListReduce,
    // `xs.sort()`: 小さい順に並べた新しいリストを返す（安定）。
    ListSort,
    // `xs.sort(less)`: less(a, b) が true なら a を前に並べた新しいリストを返す（安定）。
    ListSortBy,
    // `xs.find(f)`: f が true を返す最初の要素（`T?`）。
    ListFind,
    // `xs.any(f)` / `xs.all(f)`: bool を返す。
    ListAny,
    ListAll,
    // `xs.zip(ys)`: 引数は 2 つのリスト。組のリスト `List<(T, U)>`（短い方に合わせる）。
    ListZip,
    // `xs.enumerate()`: 添字と要素の組のリスト `List<(int, T)>`。
    ListEnumerate,
    // `xs.for_each(f)`: 要素ごとに f を呼ぶ。void。
    ListForEach,
    // `m.len`: 組の数を i32 で返す。
    MapLen,
    // `m.get(k)`: `V?` を返す。
    MapGet,
    // `m.contains(k)`: bool を返す。
    MapContains,
    // `m.remove(k)`: 辞書を書き換え、あったかを bool で返す。
    MapRemove,
    // `m.clear()`: 辞書を書き換える。
    MapClear,
    // `m.keys()`: List<K> を返す。
    MapKeys,
    // `m.values()`: List<V> を返す。
    MapValues,
    // `m[k] = v`: 引数は辞書（代入先として使える式）・キー・値。値・辞書・キーの順に評価する
    // （代入と同じく右辺が先）。型は V で、式の値は代入した値。
    MapSet,
    // `s.len`: 要素の数を i32 で返す。
    SetLen,
    // `s.contains(v)`: bool を返す。
    SetContains,
    // `s.insert(v)`: 集合を書き換え、加えたかを bool で返す。
    SetInsert,
    // `s.remove(v)`: 集合を書き換え、あったかを bool で返す。
    SetRemove,
    // `s.clear()`: 集合を書き換える。
    SetClear,
    // `s.items()`: List<T> を返す。
    SetItems,
    // `null`: 引数なし。式の型（`T?`）の値がないこと。
    OptionalNone,
    // T の値（引数 1 つ）を `T?`（式の型）の値にする。
    OptionalWrap,
    // `T?` の値（引数 1 つ）に値があれば true。
    OptionalHasValue,
    // `T?` の値（引数 1 つ。値があるローカル変数）の中の値。
    OptionalValue,
    // `a ?? b`: a（`T?`）に値があれば中の値、なければ b。b は a に値がないときだけ評価する。
    OptionalCoalesce,
    // `weak` のフィールドを値として読む（引数は FieldExpr / StaticFieldExpr）。型は `T?`。
    WeakLock,
    // struct の値（引数 1 つ）をヒープの箱にコピーして、それが実装した
    // interface（式の型）の値にする。
    Box,
    // `r.is_ok()`: Ok なら true。
    ResultIsOk,
    // `r.is_err()`: Err なら true。
    ResultIsErr,
    // `r.unwrap()`: Ok の値。Err なら panic。
    ResultUnwrap,
    // `r.unwrap_err()`: Err の値。Ok なら panic。
    ResultUnwrapErr,
    // `r.expect(msg)`: Ok の値。Err なら msg を表示して panic。
    ResultExpect,
    // `r.unwrap_or(v)`: Ok の値。Err なら v。
    ResultUnwrapOr,
    // `o.unwrap()`: 中の値。null なら panic。
    OptionalUnwrap,
    // `o.expect(msg)`: 中の値。null なら msg を表示して panic。
    OptionalExpect,
    // 並行・並列処理（docs/spec.md §14、kirx/thread.hpp）。`Mutex<T>(v)` / `Atomic<T>(v)` /
    // `Channel<T>()` で作る（型は作る値の型）。メソッドの最初の引数は呼ぶ値。
    MutexNew,
    MutexGet,
    MutexSet,
    MutexUpdate,
    AtomicNew,
    AtomicLoad,
    AtomicStore,
    AtomicFetchAdd,
    AtomicFetchSub,
    AtomicExchange,
    AtomicCompareExchange,
    ChannelNew,
    ChannelSend,
    ChannelReceive,
    ChannelClose,
    // `thread.scope(f)`: 引数は f。型は f の戻り値の型。
    ThreadScope,
    // `s.spawn(f)` / `h.join()`
    ScopeAsync,
    HandleAwait,
    ScopeSpawn,
    HandleThen,
    HandleJoin,
    HandleReady,
    // `xs.as_ptr()` / `xs.as_mut_ptr()`（リストと固定長の配列）、`p.read_c_string()`。
    ListAsPtr,
    ListAsMutPtr,
    PointerReadCString,
    // リストの並列版のメソッド（引数はリストと関数。par_reduce はリスト・初期値・関数）。
    ListParMap,
    ListParFilter,
    ListParForEach,
    ListParReduce,
};

// 最初の引数（リスト）を書き換える組み込み関数なら true。
[[nodiscard]] bool builtin_mutates(Builtin builtin);

[[nodiscard]] std::string_view builtin_name(Builtin builtin);

// 組み込み関数の呼び出し。
class BuiltinCallExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::BuiltinCall;

    // args は Module の Arena に置いたものであること。
    BuiltinCallExpr(source::Span span, Type type, Builtin builtin, std::span<Expr*> args)
        : Expr(kKind, type, span), builtin_(builtin), args_(args) {}

    // 標準ライブラリの関数（Builtin::Native）。native はランタイムの関数の名前（kirx::rt の
    // 中。プログラムの終わりまで残る文字列）。
    BuiltinCallExpr(source::Span span, Type type, std::string_view native, std::span<Expr*> args)
        : Expr(kKind, type, span), builtin_(Builtin::Native), native_(native), args_(args) {}

    [[nodiscard]] Builtin builtin() const { return builtin_; }

    // Builtin::Native のときの、ランタイムの関数の名前。
    [[nodiscard]] std::string_view native() const { return native_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Builtin builtin_;
    std::string_view native_;
    std::span<Expr*> args_;
};

// 明示的な型変換 `T(x)`（kirx/convert.hpp の規則に従う）。式の型が変換先の型。
class ConvertExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Convert;

    ConvertExpr(source::Span span, Type target, Expr* operand)
        : Expr(kKind, target, span), operand_(operand) {}

    [[nodiscard]] Expr* operand() const { return operand_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* operand_;
};

// フィールドの参照 `obj.x`。メソッドの中で名前だけで書いたフィールドは、object が ThisExpr。
class FieldExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Field;

    // type はフィールドの値の型（ジェネリックな型のフィールドなら、型引数を置き換えたもの）。
    // 省略するとフィールドの型。
    FieldExpr(source::Span span, Expr* object, const Field& field,
              std::optional<Type> type = std::nullopt);

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] const Field& field() const { return *field_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* object_;
    const Field* field_;
};

// static フィールドの参照 `Vec2.count`。
class StaticFieldExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::StaticField;

    StaticFieldExpr(source::Span span, const Field& field, Type receiver_type, Type type);

    [[nodiscard]] const Field& field() const { return *field_; }

    // Box<int>.count なら Box<int>。型引数ごとに別の記憶領域を持つ。
    [[nodiscard]] Type receiver_type() const { return receiver_type_; }

private:
    const Field* field_;
    Type receiver_type_;
};

// `this`（メソッドを呼んだ値）。
class ThisExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::This;

    ThisExpr(source::Span span, Type type) : Expr(kKind, type, span) {}
};

// struct のリテラルの 1 つの値。
struct FieldValue {
    const Field* field = nullptr;
    Expr* value = nullptr;
};

// struct のリテラル `Vec2{...}`。値は書かれた順（その順に評価する）。書かれていないフィールドは
// デフォルト値になる。
class StructLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::StructLiteral;

    // values は Module の Arena に置いたものであること。
    StructLiteralExpr(source::Span span, Type type, std::span<FieldValue> values)
        : Expr(kKind, type, span), values_(values) {}

    [[nodiscard]] std::span<const FieldValue> values() const { return values_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    std::span<FieldValue> values_;
};

// class のオブジェクトを作る `Node(1)`。constructor が nullptr なら暗黙のコンストラクタで、
// values のフィールドに値を書かれた順に入れる（書かれていないフィールドはデフォルト値）。
// そうでなければ args をコンストラクタに渡す（CallExpr と同じ）。
class NewExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::New;

    // args・order・values は Module の Arena に置いたものであること。
    NewExpr(source::Span span, Type type, const Function* constructor, std::span<Expr*> args,
            std::span<std::uint32_t> order, std::span<FieldValue> values)
        : Expr(kKind, type, span), constructor_(constructor), args_(args), order_(order),
          values_(values) {}

    [[nodiscard]] const Function* constructor() const { return constructor_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

    [[nodiscard]] std::span<const std::uint32_t> order() const { return order_; }

    [[nodiscard]] std::span<const FieldValue> values() const { return values_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    const Function* constructor_;
    std::span<Expr*> args_;
    std::span<std::uint32_t> order_;
    std::span<FieldValue> values_;
};

// `a?.b` / `a?.f(x)`。object（`T?` の値）を評価し、値がなければ全体が null（void なら何もしない）。
// 値があれば、その値を ChainValueExpr（同じ id）として inner を評価する。inner の型が `T?` か
// void でなければ、結果は inner の値を `T?` に包んだもの。
class ChainExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Chain;

    ChainExpr(source::Span span, Type type, std::uint32_t id, Expr* object, Expr* inner)
        : Expr(kKind, type, span), id_(id), object_(object), inner_(inner) {}

    // 関数の中で ChainExpr ごとに違う番号。
    [[nodiscard]] std::uint32_t id() const { return id_; }

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] Expr* inner() const { return inner_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    std::uint32_t id_;
    Expr* object_;
    Expr* inner_;
};

// ChainExpr の中で、取り出した値（ChainExpr::object() の中の値）を指す。
class ChainValueExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::ChainValue;

    ChainValueExpr(source::Span span, Type type, std::uint32_t id)
        : Expr(kKind, type, span), id_(id) {}

    [[nodiscard]] std::uint32_t id() const { return id_; }

private:
    std::uint32_t id_;
};

// リストリテラル `[1, 2, 3]`。要素は左から順に評価する。型が集合なら集合のリテラル、辞書なら
// 辞書のリテラル（elements はキーと値を交互に並べたもの。同じキーは後ろの値を使う）。
// リスト・集合・辞書（キーと値を交互に並べる）・タプルのリテラル。
class ListLiteralExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::ListLiteral;

    // elements は Module の Arena に置いたものであること。
    ListLiteralExpr(source::Span span, Type type, std::span<Expr*> elements)
        : Expr(kKind, type, span), elements_(elements) {}

    [[nodiscard]] std::span<Expr* const> elements() const { return elements_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    std::span<Expr*> elements_;
};

// タプルの要素 `t.0`（読むだけ）。タプルのリテラル `(1, "a")` は ListLiteralExpr で表す（型が
// タプル型）。
class TupleFieldExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::TupleField;

    TupleFieldExpr(source::Span span, Type type, Expr* object, std::uint32_t index)
        : Expr(kKind, type, span), object_(object), index_(index) {}

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] std::uint32_t index() const { return index_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* object_;
    std::uint32_t index_;
};

// アドレスの取得 `&x`（docs/spec.md §5.8）。型は `*T` か `*const T`。place は変数・
// フィールド・DerefExpr（書き換えられる場所を指す式）。
class AddrOfExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::AddrOf;

    AddrOfExpr(source::Span span, Type type, Expr* place)
        : Expr(kKind, type, span), place_(place) {}

    [[nodiscard]] Expr* place() const { return place_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* place_;
};

// 参照外し `*p`。型はポインタの指す先の型。代入先にもなる。
class DerefExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Deref;

    DerefExpr(source::Span span, Type type, Expr* pointer)
        : Expr(kKind, type, span), pointer_(pointer) {}

    [[nodiscard]] Expr* pointer() const { return pointer_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* pointer_;
};

// 添字アクセス `xs[i]`。範囲外なら panic。is_write なら代入先・書き換えるメソッドの対象として
// 使う（ほかと共有しているリストは、先に複製する）。
class IndexExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Index;

    IndexExpr(source::Span span, Type type, Expr* object, Expr* index, bool is_write)
        : Expr(kKind, type, span), object_(object), index_(index), is_write_(is_write) {}

    [[nodiscard]] Expr* object() const { return object_; }

    [[nodiscard]] Expr* index() const { return index_; }

    [[nodiscard]] bool is_write() const { return is_write_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* object_;
    Expr* index_;
    bool is_write_;
};

// enum の値を作る `Color.Red` / `Shape.Circle(1.0)`。型は enum で、case_index はケースの位置。
// 値は args を左から順に評価したもの（ケースが持つ値の数と同じ）。
class EnumCaseExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::EnumCase;

    // args は Module の Arena に置いたものであること。
    EnumCaseExpr(source::Span span, Type type, std::uint32_t case_index, std::span<Expr*> args)
        : Expr(kKind, type, span), case_index_(case_index), args_(args) {}

    [[nodiscard]] std::uint32_t case_index() const { return case_index_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    std::uint32_t case_index_;
    std::span<Expr*> args_;
};

// enum の値 value が case_index のケースなら true（match の照合に使う）。型は bool。
class CaseTestExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::CaseTest;

    CaseTestExpr(source::Span span, Expr* value, std::uint32_t case_index)
        : Expr(kKind, TypeKind::Bool, span), value_(value), case_index_(case_index) {}

    [[nodiscard]] Expr* value() const { return value_; }

    [[nodiscard]] std::uint32_t case_index() const { return case_index_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* value_;
    std::uint32_t case_index_;
};

// enum の値 value（case_index のケースであること）が持つ field_index 番目の値。
class CaseFieldExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::CaseField;

    CaseFieldExpr(source::Span span, Type type, Expr* value, std::uint32_t case_index,
                  std::uint32_t field_index)
        : Expr(kKind, type, span), value_(value), case_index_(case_index),
          field_index_(field_index) {}

    // 照合する値（LocalRefExpr か、それに CaseFieldExpr を重ねたもの）。
    [[nodiscard]] Expr* value() const { return value_; }

    [[nodiscard]] std::uint32_t case_index() const { return case_index_; }

    [[nodiscard]] std::uint32_t field_index() const { return field_index_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* value_;
    std::uint32_t case_index_;
    std::uint32_t field_index_;
};

// stmts を順に実行してから result を評価した値（match を式として書いたもの）。result が
// nullptr なら値はなく、型は void。flatten() で文に展開するので、コード生成には現れない。
class SeqExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Seq;

    // stmts は Module の Arena に置いたものであること。
    SeqExpr(source::Span span, Type type, std::span<Stmt*> stmts, Expr* result)
        : Expr(kKind, type, span), stmts_(stmts), result_(result) {}

    [[nodiscard]] std::span<Stmt* const> stmts() const { return stmts_; }

    [[nodiscard]] Expr* result() const { return result_; }

private:
    std::span<Stmt*> stmts_;
    Expr* result_;
};

// ラムダのキャプチャ 1 つ。
struct Capture {
    const Local* local = nullptr;
    // 変数そのものを共有する（`[ref x]`）なら true。そうでなければ値をコピーする。
    bool by_ref = false;
    // コピーできない値の所有権をラムダに移すなら true（値はラムダのすべてのコピーで共有する）。
    bool owns = false;
};

// ラムダ。型は関数型。params はラムダを書いた関数の Local（本体の中でだけ使う）。
// 本体の中では、params・本体で宣言した Local・captures の Local・（captures_this なら）自身を
// 使える。本体の return はラムダから返る。
class LambdaExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Lambda;

    // params と captures は Module の Arena に置いたものであること。
    LambdaExpr(source::Span span, Type type, std::span<const Local*> params,
               std::span<Capture> captures, bool captures_this, BlockStmt* body)
        : Expr(kKind, type, span), params_(params), captures_(captures),
          captures_this_(captures_this), body_(body) {}

    [[nodiscard]] std::span<const Local* const> params() const { return params_; }

    [[nodiscard]] std::span<const Capture> captures() const { return captures_; }

    [[nodiscard]] bool captures_this() const { return captures_this_; }

    [[nodiscard]] BlockStmt* body() const { return body_; }

private:
    // flatten() が本体を置き換える。
    friend class Flattener;

    std::span<const Local*> params_;
    std::span<Capture> captures_;
    bool captures_this_;
    BlockStmt* body_;
};

// 関数型の値を呼ぶ `f(1)`。callee を先に評価し、引数は左から順に評価する。
class InvokeExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Invoke;

    // args は Module の Arena に置いたものであること。
    InvokeExpr(source::Span span, Expr* callee, std::span<Expr*> args)
        : Expr(kKind, callee->type().return_type(), span), callee_(callee), args_(args) {}

    [[nodiscard]] Expr* callee() const { return callee_; }

    [[nodiscard]] std::span<Expr* const> args() const { return args_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    Expr* callee_;
    std::span<Expr*> args_;
};

// トップレベルの関数を値として使う式（`list.map(square)` の `square`）。型は関数型。
class FunctionRefExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::FunctionRef;

    FunctionRefExpr(source::Span span, Type type, const Function& function)
        : Expr(kKind, type, span), function_(&function) {}

    [[nodiscard]] const Function& function() const { return *function_; }

private:
    const Function* function_;
};

// 文字列補間の値 1 つ。
struct InterpolatedValue {
    Expr* value = nullptr;
    // 書式指定（意味解析で検査済み。std::format の `{:...}` の中身と同じ書き方）。なければ空。
    std::string_view spec;
};

// 文字列補間 `"x = {x}"`。値は左から順に評価する。型は string。
class InterpolateExpr final : public Expr {
public:
    static constexpr ExprKind kKind = ExprKind::Interpolate;

    // texts と values は Module の Arena に置いたものであること。texts は values より 1 つ多く、
    // texts[0] values[0] texts[1] ... texts[n] の順につなぐ。
    InterpolateExpr(source::Span span, Type type, std::span<std::string_view> texts,
                    std::span<InterpolatedValue> values)
        : Expr(kKind, type, span), texts_(texts), values_(values) {}

    [[nodiscard]] std::span<const std::string_view> texts() const { return texts_; }

    [[nodiscard]] std::span<const InterpolatedValue> values() const { return values_; }

private:
    // flatten() が子の式を置き換える。
    friend class Flattener;

    std::span<std::string_view> texts_;
    std::span<InterpolatedValue> values_;
};

// ---------------------------------------------------------------------------
// 文
// ---------------------------------------------------------------------------

enum class StmtKind : std::uint8_t {
    Block,
    Expr,
    Let,
    If,
    Loop,
    Return,
    Break,
    Continue,
    Defer,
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

// 文の並び。1 つのスコープになる（中で宣言した Local はブロックの終わりまで有効）。
class BlockStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Block;

    // stmts は Module の Arena に置いたものであること。
    BlockStmt(source::Span span, std::span<Stmt*> stmts) : Stmt(kKind, span), stmts_(stmts) {}

    [[nodiscard]] std::span<Stmt* const> stmts() const { return stmts_; }

private:
    std::span<Stmt*> stmts_;
};

// 式を評価して、値は捨てる。
class ExprStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Expr;

    ExprStmt(source::Span span, Expr* expr) : Stmt(kKind, span), expr_(expr) {}

    [[nodiscard]] Expr* expr() const { return expr_; }

private:
    Expr* expr_;
};

// ローカル変数の宣言。
class LetStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Let;

    LetStmt(source::Span span, const Local& local, Expr* init)
        : Stmt(kKind, span), local_(&local), init_(init) {}

    [[nodiscard]] const Local& local() const { return *local_; }

    // 初期値。省略したとき（`int x;`）は nullptr。このとき、値を読む前に必ず代入されることを
    // 意味解析で確かめてある。
    [[nodiscard]] Expr* init() const { return init_; }

private:
    const Local* local_;
    Expr* init_;
};

// `if (cond) then else else_branch`。cond は bool。
class IfStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::If;

    IfStmt(source::Span span, Expr* cond, BlockStmt* then_branch, BlockStmt* else_branch)
        : Stmt(kKind, span), cond_(cond), then_branch_(then_branch), else_branch_(else_branch) {}

    [[nodiscard]] Expr* cond() const { return cond_; }

    [[nodiscard]] BlockStmt* then_branch() const { return then_branch_; }

    // else がなければ nullptr。`else if` は、IfStmt を 1 つだけ含む BlockStmt になる。
    [[nodiscard]] BlockStmt* else_branch() const { return else_branch_; }

private:
    Expr* cond_;
    BlockStmt* then_branch_;
    BlockStmt* else_branch_;
};

// ループ。次の順に実行する。
//
//   1. cond を評価し、false ならループを抜ける（cond がなければ抜けない）。
//   2. body を実行する。
//   3. step を評価する（あれば）。1 に戻る。
//
// body の中の continue は 3 へ、break はループの後へ進む。
// while (c) b は「cond = c, step なし」、for (init; c; s) b は「init を置いた BlockStmt の中の、
// cond = c, step = s のループ」になる。
class LoopStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Loop;

    LoopStmt(source::Span span, Expr* cond, BlockStmt* body, Expr* step)
        : Stmt(kKind, span), cond_(cond), body_(body), step_(step) {}

    // bool。省略したとき（`for (;;)`）は nullptr。`while (true)` はリテラルの true のまま残る。
    [[nodiscard]] Expr* cond() const { return cond_; }

    [[nodiscard]] BlockStmt* body() const { return body_; }

    // 省略したとき（while、step のない for）は nullptr。
    [[nodiscard]] Expr* step() const { return step_; }

private:
    Expr* cond_;
    BlockStmt* body_;
    Expr* step_;
};

// `return;` / `return value;`
class ReturnStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Return;

    ReturnStmt(source::Span span, Expr* value) : Stmt(kKind, span), value_(value) {}

    // 戻り値が void の関数では nullptr。それ以外では関数の戻り値と同じ型の式。
    [[nodiscard]] Expr* value() const { return value_; }

private:
    Expr* value_;
};

// 囲むブロックを抜けるときに body を実行する（同じブロックの defer は、後に書いたものから
// 実行する）。body から外へ抜ける return / break / continue はない。
class DeferStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Defer;

    DeferStmt(source::Span span, BlockStmt* body) : Stmt(kKind, span), body_(body) {}

    [[nodiscard]] BlockStmt* body() const { return body_; }

private:
    BlockStmt* body_;
};

// 一番内側のループを抜ける。
class BreakStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Break;

    explicit BreakStmt(source::Span span) : Stmt(kKind, span) {}
};

// 一番内側のループの step へ進む。
class ContinueStmt final : public Stmt {
public:
    static constexpr StmtKind kKind = StmtKind::Continue;

    explicit ContinueStmt(source::Span span) : Stmt(kKind, span) {}
};

// ---------------------------------------------------------------------------
// 関数・モジュール
// ---------------------------------------------------------------------------

// ソースに書かれた関数。
//
// 関数どうしは互いに呼び合えるので、AST → KIR の変換では先にすべての Function を作り、
// その後で set_body() などで中身を入れる。
class Function {
public:
    Function(std::string_view name, Type return_type, source::Span span,
             std::uint32_t overload_index = 0)
        : name_(name), return_type_(return_type), span_(span), overload_index_(overload_index) {}

    // ソースに書かれた名前（演算子は `operator+` のような綴り）。オーバーロードした関数は
    // 同じ名前になる。
    [[nodiscard]] std::string_view name() const { return name_; }

    // 同じ名前でオーバーロードした関数の中での通し番号（宣言した順に 0 から）。
    // 名前と通し番号の組は、トップレベルの関数は同じ Module の中で、メソッドは同じ struct の
    // 中で重複しない。
    [[nodiscard]] std::uint32_t overload_index() const { return overload_index_; }

    // メソッドなら、それを持つ struct。
    [[nodiscard]] const Struct* owner() const { return owner_; }

    [[nodiscard]] bool is_static() const { return is_static_; }

    [[nodiscard]] bool is_const() const { return is_const_; }

    // コンストラクタ・デストラクタか、普通の関数・メソッドか。
    [[nodiscard]] ast::FunctionKind kind() const { return kind_; }

    [[nodiscard]] bool is_constructor() const { return kind_ == ast::FunctionKind::Constructor; }

    [[nodiscard]] bool is_destructor() const { return kind_ == ast::FunctionKind::Destructor; }

    // AST → KIR の変換で使う。
    void set_kind(ast::FunctionKind kind) { kind_ = kind; }

    // 動的ディスパッチするメソッド（virtual か override）なら true。
    [[nodiscard]] bool is_virtual() const { return is_virtual_; }

    // 基底 class のメソッドをオーバーライドするなら true。
    [[nodiscard]] bool is_override() const { return is_override_; }

    void set_virtual(bool is_virtual, bool is_override) {
        is_virtual_ = is_virtual;
        is_override_ = is_override;
    }

    // 派生 class のコンストラクタの `super(...)`。has_super() が false なら、基底 class は
    // 引数なしで作る。super_constructor() が nullptr なら基底 class の暗黙のコンストラクタで、
    // super_values() のフィールドに値を入れる。そうでなければ super_args() を渡す。
    [[nodiscard]] bool has_super() const { return has_super_; }

    [[nodiscard]] const Function* super_constructor() const { return super_constructor_; }

    [[nodiscard]] std::span<Expr* const> super_args() const { return super_args_; }

    [[nodiscard]] std::span<const FieldValue> super_values() const { return super_values_; }

    // AST → KIR の変換で使う。args と values は Module の Arena に置いたものであること。
    void set_super(const Function* constructor, std::span<Expr*> args,
                   std::span<FieldValue> values) {
        has_super_ = true;
        super_constructor_ = constructor;
        super_args_ = args;
        super_values_ = values;
    }

    // 演算子オーバーロードなら、その演算子。
    [[nodiscard]] std::optional<ast::OverloadableOp> op() const { return op_; }

    // AST → KIR の変換で使う。
    void set_method(const Struct& owner, bool is_static, bool is_const,
                    std::optional<ast::OverloadableOp> op) {
        owner_ = &owner;
        is_static_ = is_static;
        is_const_ = is_const;
        op_ = op;
    }

    [[nodiscard]] Type return_type() const { return return_type_; }

    // 関数の宣言全体の範囲。
    [[nodiscard]] source::Span span() const { return span_; }

    // 引数（書かれた順）。locals() の先頭と同じもの。
    [[nodiscard]] std::span<const Local* const> params() const {
        return locals().first(param_count_);
    }

    // 引数とローカル変数のすべて（Local::index() の順）。
    [[nodiscard]] std::span<const Local* const> locals() const { return locals_; }

    // 本体。AST → KIR の変換が終わっていれば nullptr ではない。
    [[nodiscard]] BlockStmt* body() const { return body_; }

    // AST → KIR の変換で使う。locals は Module の Arena に置いたもので、先頭の param_count 個が
    // 引数であること。
    void set_locals(std::span<const Local*> locals, std::size_t param_count) {
        locals_ = locals;
        param_count_ = param_count;
    }

    // AST → KIR の変換で使う。
    void set_body(BlockStmt* body) { body_ = body; }

    // 関数自身の型引数（TypeKind::Param）。ジェネリックでなければ空。ジェネリックな struct の
    // 型引数は Struct::type_params()。
    [[nodiscard]] std::span<const Type> type_params() const { return type_params_; }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_type_params(std::span<const Type> type_params) { type_params_ = type_params; }

    // 宣言したモジュール（Module::module_paths() の添字。メソッドは持ち主の struct と同じ）。
    [[nodiscard]] std::uint32_t module() const { return module_; }

    void set_module(std::uint32_t module) { module_ = module; }

    // `extern cpp` で宣言した C++ の関数なら、その C++ の名前（`::std::sqrt`。C++ の型の
    // メソッドならメンバの名前 `step`）。そうでなければ空。C++ の関数には本体がなく、C++ 生成で
    // 例外を捕まえるラッパーを作る（docs/spec.md §9.2）。
    [[nodiscard]] std::string_view cpp_name() const { return cpp_name_; }

    [[nodiscard]] bool is_extern() const { return !cpp_name_.empty(); }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_cpp_name(std::string_view name) { cpp_name_ = name; }

    // `extern cpp` の定数（cpp_name() の値を読む。ラッパーを作らない）なら true。
    [[nodiscard]] bool is_constant() const { return is_constant_; }

    [[nodiscard]] bool noalloc() const { return noalloc_; }
    void set_noalloc(bool value) { noalloc_ = value; }

    void set_constant(bool value) { is_constant_ = value; }

private:
    std::string_view name_;
    std::string_view cpp_name_;
    bool is_constant_ = false;
    bool noalloc_ = false;
    std::span<const Type> type_params_;
    std::uint32_t module_ = 0;
    Type return_type_;
    source::Span span_;
    std::uint32_t overload_index_;
    std::span<const Local*> locals_;
    std::size_t param_count_ = 0;
    BlockStmt* body_ = nullptr;
    const Struct* owner_ = nullptr;
    bool is_static_ = false;
    bool is_const_ = false;
    ast::FunctionKind kind_ = ast::FunctionKind::Normal;
    bool is_virtual_ = false;
    bool is_override_ = false;
    bool has_super_ = false;
    const Function* super_constructor_ = nullptr;
    std::span<Expr*> super_args_;
    std::span<FieldValue> super_values_;
    std::optional<ast::OverloadableOp> op_;
};

// struct のフィールド（static フィールドも含む）。
class Field {
public:
    Field(std::string_view name, Type type, bool is_static, std::uint32_t index, source::Span span,
          bool is_weak = false)
        : name_(name), type_(type), is_static_(is_static), is_weak_(is_weak), index_(index),
          span_(span) {}

    // `weak T?` なら true。type() は `T?`。値として読むときは Builtin::WeakLock を通す。
    [[nodiscard]] bool is_weak() const { return is_weak_; }

    [[nodiscard]] std::string_view name() const { return name_; }

    [[nodiscard]] Type type() const { return type_; }

    [[nodiscard]] bool is_static() const { return is_static_; }

    // Struct::fields() か Struct::static_fields() の中での位置。
    [[nodiscard]] std::uint32_t index() const { return index_; }

    [[nodiscard]] source::Span span() const { return span_; }

    [[nodiscard]] const Struct& owner() const { return *owner_; }

    // デフォルト値（static フィールドなら初期値）。なければ nullptr。
    [[nodiscard]] Expr* default_value() const { return default_value_; }

    // AST → KIR の変換で使う。
    void set_owner(const Struct& owner) { owner_ = &owner; }

    void set_default_value(Expr* value) { default_value_ = value; }

private:
    std::string_view name_;
    Type type_;
    bool is_static_;
    bool is_weak_;
    std::uint32_t index_;
    source::Span span_;
    const Struct* owner_ = nullptr;
    Expr* default_value_ = nullptr;
};

// ソースに書かれた struct。class（type() が TypeKind::Class）もこれで表す。
class Struct {
public:
    Struct(std::string_view name, Type type, bool is_interface, source::Span span)
        : name_(name), type_(type), is_interface_(is_interface), span_(span) {}

    [[nodiscard]] std::string_view name() const { return name_; }

    [[nodiscard]] Type type() const { return type_; }

    // 型引数（TypeKind::Param）。ジェネリックでなければ空。type() は自分自身の型
    // （`Stack<T>`）で、type().args() と同じもの。
    [[nodiscard]] std::span<const Type> type_params() const { return type_.args(); }

    [[nodiscard]] bool is_generic() const { return !type_params().empty(); }

    // type_params() と同じ長さで、その型引数の値をフィールドに値として持つなら 0 でない
    // （sema::Struct::value_params()）。`Pair<Vec2, int>` は Vec2 を値として含むので、Vec2 を
    // 先に定義しなければならない。
    [[nodiscard]] std::span<const std::uint8_t> value_params() const { return value_params_; }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_value_params(std::span<const std::uint8_t> flags) { value_params_ = flags; }

    // class なら true（interface は false）。
    [[nodiscard]] bool is_class() const { return type_.is_class() && !is_interface_; }

    // interface なら true。メソッドはどれも本体がない（Function::body() が nullptr）。
    [[nodiscard]] bool is_interface() const { return is_interface_; }

    // 実装すると書いた interface（書かれた順）。
    [[nodiscard]] std::span<const Struct* const> interfaces() const { return interfaces_; }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_interfaces(std::span<const Struct*> interfaces) { interfaces_ = interfaces; }

    // `unique struct`（コピーできない値型）なら true。
    [[nodiscard]] bool is_unique() const { return is_unique_; }

    void set_unique(bool value) { is_unique_ = value; }

    // `shared class`（参照カウントをアトミックに増減する）なら true。
    [[nodiscard]] bool is_shared() const { return is_shared_; }

    void set_shared(bool value) { is_shared_ = value; }

    // 宣言したモジュール（Module::module_paths() の添字）。
    [[nodiscard]] std::uint32_t module() const { return module_; }

    void set_module(std::uint32_t module) { module_ = module; }

    // `extern cpp` で宣言した C++ の型なら、その C++ の名前（`::mylib::Engine`）。そうでなければ
    // 空。C++ の型のフィールドは C++ のメンバの名前そのもので、メソッドには本体がない。
    [[nodiscard]] std::string_view cpp_name() const { return cpp_name_; }

    [[nodiscard]] bool is_extern() const { return !cpp_name_.empty(); }

    // AST → KIR の変換で使う。Module の Arena に置いたものであること。
    void set_cpp_name(std::string_view name) { cpp_name_ = name; }

    // 基底 class。なければ nullptr。
    [[nodiscard]] const Struct* base() const { return base_; }

    // AST → KIR の変換で使う。
    void set_base(const Struct* base) { base_ = base; }

    [[nodiscard]] source::Span span() const { return span_; }

    // インスタンスのフィールド（書かれた順）。
    [[nodiscard]] std::span<Field* const> fields() const { return fields_; }

    // static フィールド（書かれた順）。
    [[nodiscard]] std::span<Field* const> static_fields() const { return static_fields_; }

    // メソッド（コンストラクタ・デストラクタも含む。書かれた順）。
    [[nodiscard]] std::span<Function* const> methods() const { return methods_; }

    // AST → KIR の変換で使う。どれも Module の Arena に置いたものであること。
    void set_members(std::span<Field*> fields, std::span<Field*> static_fields,
                     std::span<Function*> methods) {
        fields_ = fields;
        static_fields_ = static_fields;
        methods_ = methods;
    }

private:
    std::string_view name_;
    Type type_;
    bool is_interface_;
    bool is_unique_ = false;
    bool is_shared_ = false;
    std::uint32_t module_ = 0;
    std::string_view cpp_name_;
    source::Span span_;
    std::span<const Struct*> interfaces_;
    std::span<Field*> fields_;
    std::span<Field*> static_fields_;
    std::span<Function*> methods_;
    const Struct* base_ = nullptr;
    std::span<const std::uint8_t> value_params_;
};

// enum のケースが持つ値 1 つ。
struct EnumField {
    Type type = TypeKind::Error;
    // 値として自分の enum を含むので、ヒープの箱に入れて持つなら true。
    bool boxed = false;
};

// enum のケース。
struct EnumCase {
    std::string_view name;
    // 持つ値（書かれた順）。Module の Arena に置いたもの。
    std::span<EnumField> fields;
};

// ソースに書かれた enum（値型）。
class Enum {
public:
    // cases は Module の Arena に置いたものであること。
    Enum(std::string_view name, Type type, std::span<EnumCase> cases, source::Span span)
        : name_(name), type_(type), cases_(cases), span_(span) {}

    [[nodiscard]] std::string_view name() const { return name_; }

    [[nodiscard]] Type type() const { return type_; }

    // ケース（書かれた順）。
    [[nodiscard]] std::span<const EnumCase> cases() const { return cases_; }

    // どのケースも値を持たないなら true。
    [[nodiscard]] bool is_simple() const {
        return std::ranges::all_of(cases_, [](const EnumCase& c) { return c.fields.empty(); });
    }

    [[nodiscard]] source::Span span() const { return span_; }

    // 宣言したモジュール（Module::module_paths() の添字）。
    [[nodiscard]] std::uint32_t module() const { return module_; }

    void set_module(std::uint32_t module) { module_ = module; }

private:
    std::string_view name_;
    Type type_;
    std::span<EnumCase> cases_;
    source::Span span_;
    std::uint32_t module_ = 0;
};

// プログラムを作るモジュール 1 つの情報。
struct ModuleInfo {
    // モジュールのパス（入口のモジュールは空）。
    std::vector<std::string> path;
    // 直接 import したモジュール（Module::modules() の添字）。
    std::vector<std::uint32_t> imports;
    // `import cpp "..."` のヘッダ（`<vector>` / `mylib.hpp`。書いた順）。
    std::vector<std::string> cpp_includes;
};

struct OwnershipUse {
    const LocalRefExpr* ref;
    bool borrowed;
};

// 1 つのソースファイルを変換した結果。すべてのノードを持つ。
class Module {
public:
    Module() : arena_(std::make_unique<ast::Arena>()) {}

    // ムーブしてもノードの場所は変わらない（Arena を unique_ptr で持つ）。
    Module(Module&&) = default;
    Module& operator=(Module&&) = default;
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;
    ~Module() = default;

    // 最終使用解析で見つけた、ローカル変数の値渡しと借用。
    std::vector<OwnershipUse> ownership_uses;

    // トップレベルの関数（ソースに書かれた順）。
    [[nodiscard]] std::span<Function* const> functions() const { return functions_; }

    // struct（ソースに書かれた順）。
    [[nodiscard]] std::span<Struct* const> structs() const { return structs_; }

    // enum（ソースに書かれた順）。
    [[nodiscard]] std::span<Enum* const> enums() const { return enums_; }

    // 型 type の enum。なければ nullptr。
    [[nodiscard]] const Enum* find_enum(Type type) const {
        for (const Enum* en : enums_) {
            if (en->type() == type) {
                return en;
            }
        }
        return nullptr;
    }

    // 名前で関数を探す。なければ nullptr。
    [[nodiscard]] const Function* find_function(std::string_view name) const;

    // ノードを置く Arena（AST → KIR の変換で使う）。
    [[nodiscard]] ast::Arena& arena() { return *arena_; }

    // AST → KIR の変換で使う。fn は arena() に作ったものであること。
    void add_function(Function* fn) { functions_.push_back(fn); }

    void add_struct(Struct* st) { structs_.push_back(st); }

    void add_enum(Enum* en) { enums_.push_back(en); }

    // プログラムを作るモジュール（0 が入口のモジュール。1 つのファイルだけなら 1 つ）。
    [[nodiscard]] const std::vector<ModuleInfo>& modules() const { return modules_; }

    void set_modules(std::vector<ModuleInfo> modules) { modules_ = std::move(modules); }

private:
    std::unique_ptr<ast::Arena> arena_;
    std::vector<ModuleInfo> modules_;
    std::vector<Function*> functions_;
    std::vector<Struct*> structs_;
    std::vector<Enum*> enums_;
};

} // namespace kirx::kir
