#pragma once

// 意味解析で使う型の表現。
//
// Type は種類（TypeKind）と、種類だけでは決まらない型の情報（TypeNode）へのポインタの組で、
// 小さな値として持ち回る。組み込み型は TypeNode を持たない。struct などの型は TypeNode を
// 持ち、TypeNode は意味解析の結果（sema::Analysis）が持つ。そのため、そうした型は Analysis が
// 生きている間だけ使える。同じ型の TypeNode は 1 つだけ作るので、ポインタを比べれば型を比べられる。
//
// `int` / `uint` は別名で、それぞれ i32 / u32 と同じ型になる（docs/spec.md §4.1）。
// isize / usize は対象プラットフォーム（今は Linux x86_64 だけ。docs/tech-stack.md §6）に
// 合わせて 64 ビットとして扱う。

#include "lexer/literal.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kirx::sema {

class Enum;
class Struct;
struct TypeNode;

enum class TypeKind : std::uint8_t {
    // 型が決められなかった式（エラーは報告済み）。同じ原因でエラーを重ねて出さないために使う。
    Error,
    Void,
    Bool,
    I8,
    I16,
    I32,
    I64,
    ISize,
    U8,
    U16,
    U32,
    U64,
    USize,
    F32,
    F64,
    // Unicode スカラ値（32 ビット）。
    Char,
    // ソースに書かれた struct。TypeNode::struct_decl が指す。
    Struct,
    // ソースに書かれた class（参照型）。TypeNode::struct_decl が指す（sema::Struct で表す）。
    Class,
    // 文字列（COW、UTF-8）。
    String,
    // 変更不可の JSON 値（std.json.Value）。
    Json,
    // リスト `List<T>`（COW）。要素の型は TypeNode::element。
    List,
    Slice,
    SpanView,
    // 値がないこともある型 `T?`（`std::optional<T>`）。中の型は TypeNode::element。
    Optional,
    // 辞書 `Map<K, V>`（COW）。キーの型は TypeNode::key、値の型は TypeNode::element。
    Map,
    // 集合 `Set<T>`（COW）。要素の型は TypeNode::element。
    Set,
    // ソースに書かれた enum（値型）。TypeNode::enum_decl が指す。
    Enum,
    // `Result<T, E>`（`std::expected<T, E>`）。成功の値の型 T は TypeNode::element（void のことも
    // ある）、エラーの値の型 E は TypeNode::key。
    Result,
    // ジェネリックな関数・struct・class の型引数 `T`（の宣言の中で使う型）。TypeNode::name が
    // 名前、TypeNode::param_index が宣言の中での位置、TypeNode::constraints が制約。
    Param,
    // 関数型 `fn(int, string) -> bool`（ラムダ・関数の値）。引数の型は TypeNode::args、戻り値の
    // 型は TypeNode::element。
    Function,
    // タプル型 `(int, string)`（`std::tuple`）。要素の型は TypeNode::args。
    Tuple,
    // 生ポインタ `*T` / `*const T`（docs/spec.md §5.8）。指す先の型は TypeNode::element（void の
    // こともある）、`*const T` なら TypeNode::const_pointee が true。
    Pointer,
    // 排他制御した値 `Mutex<T>`（docs/spec.md §14.1）。中の型は TypeNode::element。値は共有する
    // ハンドル（コピーすると同じ値を指す）。以下の 4 つも同じ。
    Mutex,
    // アトミックな値 `Atomic<T>`（T は整数か bool）。中の型は TypeNode::element。
    Atomic,
    // スレッドどうしの受け渡しの通り道 `Channel<T>`。要素の型は TypeNode::element。
    Channel,
    // `thread.scope` の中で使うスコープ `thread.Scope`（std.thread）。TypeNode を持たない。
    ThreadScope,
    // `s.spawn(f)` で起動したスレッド `thread.Handle<T>`。結果の型は TypeNode::element（void も）。
    ThreadHandle,
    // 固定長の配列 `T[N]`（値型）。要素の型は TypeNode::element、要素の数は TypeNode::array_size。
    Array,
    // C の関数ポインタの型 `extern fn(i32) -> void`。引数の型は TypeNode::args、戻り値の型は
    // TypeNode::element。値はキャプチャのないトップレベルの関数（か null）。
    CFunction,
};

class Type {
public:
    // `return TypeKind::Error;` のように書けるよう、暗黙に変換できるようにしておく
    // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
    constexpr Type(TypeKind kind) : kind_(kind) {}

    // TypeNode を持つ型（struct など）。node は Analysis が持つもの。
    constexpr Type(TypeKind kind, const TypeNode* node) : kind_(kind), node_(node) {}

    [[nodiscard]] constexpr TypeKind kind() const { return kind_; }

    [[nodiscard]] constexpr const TypeNode* node() const { return node_; }

    [[nodiscard]] constexpr bool is_error() const { return kind_ == TypeKind::Error; }

    [[nodiscard]] constexpr bool is_void() const { return kind_ == TypeKind::Void; }

    [[nodiscard]] constexpr bool is_bool() const { return kind_ == TypeKind::Bool; }

    [[nodiscard]] bool is_integer() const;

    [[nodiscard]] bool is_signed_integer() const;

    [[nodiscard]] bool is_unsigned_integer() const;

    [[nodiscard]] constexpr bool is_float() const {
        return kind_ == TypeKind::F32 || kind_ == TypeKind::F64;
    }

    // 整数か浮動小数。
    [[nodiscard]] bool is_numeric() const { return is_integer() || is_float(); }

    [[nodiscard]] constexpr bool is_char() const { return kind_ == TypeKind::Char; }

    [[nodiscard]] constexpr bool is_struct() const { return kind_ == TypeKind::Struct; }

    // 参照型（class）なら true。
    [[nodiscard]] constexpr bool is_class() const { return kind_ == TypeKind::Class; }

    [[nodiscard]] constexpr bool is_string() const { return kind_ == TypeKind::String; }

    [[nodiscard]] constexpr bool is_view() const {
        return kind_ == TypeKind::Slice || kind_ == TypeKind::SpanView;
    }

    [[nodiscard]] constexpr bool is_list() const { return kind_ == TypeKind::List; }

    [[nodiscard]] constexpr bool is_optional() const { return kind_ == TypeKind::Optional; }

    [[nodiscard]] constexpr bool is_map() const { return kind_ == TypeKind::Map; }

    [[nodiscard]] constexpr bool is_set() const { return kind_ == TypeKind::Set; }

    [[nodiscard]] constexpr bool is_enum() const { return kind_ == TypeKind::Enum; }

    [[nodiscard]] constexpr bool is_result() const { return kind_ == TypeKind::Result; }

    // 型引数 `T` なら true。
    [[nodiscard]] constexpr bool is_param() const { return kind_ == TypeKind::Param; }

    // 関数型なら true。
    [[nodiscard]] constexpr bool is_function() const { return kind_ == TypeKind::Function; }

    // タプル型なら true。
    [[nodiscard]] constexpr bool is_tuple() const { return kind_ == TypeKind::Tuple; }

    // 生ポインタの型なら true。
    [[nodiscard]] constexpr bool is_pointer() const { return kind_ == TypeKind::Pointer; }

    // 固定長の配列の型なら true。
    [[nodiscard]] constexpr bool is_array() const { return kind_ == TypeKind::Array; }

    // C の関数ポインタの型なら true。
    [[nodiscard]] constexpr bool is_c_function() const { return kind_ == TypeKind::CFunction; }

    // 固定長の配列の要素の数。配列でなければ 0。
    [[nodiscard]] std::uint64_t array_size() const;

    // `Mutex<T>` / `Atomic<T>` / `Channel<T>` なら true（別のスレッドと共有できる入れ物）。
    [[nodiscard]] constexpr bool is_sync() const {
        return kind_ == TypeKind::Mutex || kind_ == TypeKind::Atomic || kind_ == TypeKind::Channel;
    }

    // `*const T` なら true。
    [[nodiscard]] bool is_const_pointer() const;

    // タプル型の要素の型。タプル型でなければ空。
    [[nodiscard]] std::span<const Type> elements() const;

    // 関数型の引数の型。関数型でなければ空。
    [[nodiscard]] std::span<const Type> params() const;

    // 関数型の戻り値の型。関数型でなければ TypeKind::Error。
    [[nodiscard]] Type return_type() const;

    // ジェネリックな struct / class の型（`Stack<int>`）の型引数。ジェネリックな struct / class の
    // 宣言の中で使う自分自身の型（`Stack<T>`）では、型引数は自分の型引数そのもの。
    // ジェネリックでなければ空。
    [[nodiscard]] std::span<const Type> args() const;

    // リスト・集合の要素の型、辞書の値の型、`T?` の T、`Result<T, E>` の T、ポインタの指す先の
    // 型。どれでもなければ TypeKind::Error。
    [[nodiscard]] Type element() const;

    // 辞書のキーの型、`Result<T, E>` の E。どちらでもなければ TypeKind::Error。
    [[nodiscard]] Type key() const;

    // struct / class の型なら、その struct / class。そうでなければ nullptr。
    [[nodiscard]] const Struct* as_struct() const;

    // enum の型なら、その enum。そうでなければ nullptr。
    [[nodiscard]] const Enum* as_enum() const;

    // 整数型のビット数。整数型でなければ 0。
    [[nodiscard]] unsigned bit_width() const;

    // 整数型の最大値。整数型でなければ 0。
    [[nodiscard]] std::uint64_t max_value() const;

    // 表示用の名前（`i32` など。別名は使わない）。
    [[nodiscard]] std::string_view name() const;

    friend constexpr bool operator==(Type, Type) = default;

private:
    TypeKind kind_;
    const TypeNode* node_ = nullptr;
};

// 種類だけでは決まらない型の情報。
struct TypeNode {
    // 表示用の名前。
    std::string name;
    // TypeKind::Struct / Class / Enum のとき、C++ の名前の前に付ける、宣言したモジュールを表す
    // 文字列（入口のモジュールなら空。Analysis::module_prefix()）。
    std::string cpp_prefix;
    // TypeKind::Struct / Class のとき、その struct / class。
    const Struct* struct_decl = nullptr;
    // TypeKind::Enum のとき、その enum。
    const Enum* enum_decl = nullptr;
    // TypeKind::List / Set のとき要素の型、Map のとき値の型、Optional のとき中の型、Result の
    // とき成功の値の型、Function のとき戻り値の型。
    Type element = TypeKind::Error;
    // TypeKind::Map のときキーの型、Result のときエラーの値の型。
    Type key = TypeKind::Error;
    // TypeKind::Struct / Class のとき、ジェネリックな struct / class の型引数。Function のとき
    // 引数の型。Tuple のとき要素の型。
    std::vector<Type> args;
    // TypeKind::Param のとき、宣言の中での位置（`<K, V>` の V なら 1）と制約。
    std::uint32_t param_index = 0;
    // 制約の interface（`T: Drawable`）。
    std::vector<const Struct*> constraints;
    // 組み込みの制約 `Equatable`（`==` / `!=` で比べられる）・`Comparable`（`<` などでも比べ
    // られる。Equatable も含む）。
    bool equatable = false;
    bool comparable = false;
    // TypeKind::Pointer のとき、`*const T` なら true。
    bool const_pointee = false;
    // TypeKind::Array のとき、要素の数。
    std::uint64_t array_size = 0;
};

inline std::span<const Type> Type::args() const {
    if ((kind_ == TypeKind::Struct || kind_ == TypeKind::Class) && node_ != nullptr) {
        return node_->args;
    }
    return {};
}

inline std::span<const Type> Type::params() const {
    if ((kind_ == TypeKind::Function || kind_ == TypeKind::CFunction) && node_ != nullptr) {
        return node_->args;
    }
    return {};
}

inline std::span<const Type> Type::elements() const {
    if (kind_ == TypeKind::Tuple && node_ != nullptr) {
        return node_->args;
    }
    return {};
}

inline Type Type::return_type() const {
    return (kind_ == TypeKind::Function || kind_ == TypeKind::CFunction) && node_ != nullptr
               ? node_->element
               : Type{TypeKind::Error};
}

inline std::uint64_t Type::array_size() const {
    return kind_ == TypeKind::Array && node_ != nullptr ? node_->array_size : 0;
}

inline bool Type::is_const_pointer() const {
    return kind_ == TypeKind::Pointer && node_ != nullptr && node_->const_pointee;
}

inline Type Type::element() const {
    return (is_view() || kind_ == TypeKind::List || kind_ == TypeKind::Optional ||
            kind_ == TypeKind::Map || kind_ == TypeKind::Set || kind_ == TypeKind::Result ||
            kind_ == TypeKind::Pointer || kind_ == TypeKind::Mutex || kind_ == TypeKind::Atomic ||
            kind_ == TypeKind::Channel || kind_ == TypeKind::ThreadHandle ||
            kind_ == TypeKind::Array) &&
                   node_ != nullptr
               ? node_->element
               : Type{TypeKind::Error};
}

inline Type Type::key() const {
    return (kind_ == TypeKind::Map || kind_ == TypeKind::Result) && node_ != nullptr
               ? node_->key
               : Type{TypeKind::Error};
}

inline const Struct* Type::as_struct() const {
    return (kind_ == TypeKind::Struct || kind_ == TypeKind::Class) && node_ != nullptr
               ? node_->struct_decl
               : nullptr;
}

inline const Enum* Type::as_enum() const {
    return kind_ == TypeKind::Enum && node_ != nullptr ? node_->enum_decl : nullptr;
}

// 型の名前（`int`, `i64`, `f64`, `bool`, `char`, `void` など）から組み込み型を引く。
// 組み込み型の名前でなければ nullopt。まだ対応していない組み込み型（string）も nullopt。
[[nodiscard]] std::optional<Type> builtin_type(std::string_view name);

// 仕様にはあるが、まだ型として書けない組み込み型の名前（`f64`, `string` など）なら true。
[[nodiscard]] bool is_unsupported_builtin_type_name(std::string_view name);

// 数値リテラルのサフィックスが表す整数型。None と浮動小数のサフィックスは nullopt。
[[nodiscard]] std::optional<Type> integer_type_of_suffix(lexer::NumericSuffix suffix);

// 数値リテラルのサフィックスが表す型（整数型か浮動小数型）。None は nullopt。
[[nodiscard]] std::optional<Type> type_of_suffix(lexer::NumericSuffix suffix);

// 浮動小数の値 value が浮動小数型 type で表せる（無限大にならない）なら true。
[[nodiscard]] bool float_fits(double value, Type type);

// 整数リテラルの値 value（negated なら -value）が整数型 type に収まれば true。
[[nodiscard]] bool integer_fits(std::uint64_t value, bool negated, Type type);

} // namespace kirx::sema
