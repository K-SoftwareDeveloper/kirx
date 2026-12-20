#include "codegen/cpp.hpp"

#include "i18n/i18n.hpp"
#include "kir/last_use.hpp"
#include "sema/sema.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::codegen {

namespace {

using kir::BinaryOp;
using kir::ExprKind;
using kir::StmtKind;
using kir::Type;
using kir::TypeKind;
using kir::UnaryOp;

constexpr std::string_view kNamespace = "ks";
constexpr std::string_view kRuntime = "::kirx::rt::";

// 前提（KIR が正しいこと、入口の検査が済んでいること）が崩れていた。kirx のバグ。
[[noreturn]] void bug(std::string_view message) {
    const std::string text =
        i18n::tr("kirx の内部エラー（C++ 生成）: ") + std::string{message} + "\n";
    std::fputs(text.c_str(), stderr);
    std::abort();
}

std::string cpp_type(Type type);

// 読み取り専用の型 `const T`。ポインタは `T* const`（`const T*` は指す先が読み取り専用になる）。
std::string const_type(Type type) {
    if (type.is_pointer()) {
        return cpp_type(type) + " const";
    }
    return "const " + cpp_type(type);
}

// struct / class / enum の C++ の名前（型引数を付けない名前。ジェネリックな型のテンプレートの
// 名前、コンストラクタ・デストラクタの名前）。
// ほかのモジュールで宣言した型には、モジュールを表す文字列（TypeNode::cpp_prefix）を付ける。
std::string base_record_name(Type type) {
    const std::string_view name = type.name();
    const std::string_view prefix =
        type.node() != nullptr ? std::string_view{type.node()->cpp_prefix} : std::string_view{};
    return std::format("t_{}{}", prefix, name.substr(0, name.find('<')));
}

// struct / class の C++ の型の名前（class なら Rc で包む前の名前）。ジェネリックな型なら
// 型引数を付ける（`t_Stack<std::int32_t>`）。
std::string record_name(Type type) {
    if (type.args().empty()) {
        return base_record_name(type);
    }
    std::string s = base_record_name(type) + '<';
    bool first = true;
    for (const Type arg : type.args()) {
        s += first ? "" : ", ";
        s += cpp_type(arg);
        first = false;
    }
    return s + '>';
}

// テンプレートの頭 `template <typename P_T, typename P_U>`。
std::string template_header(std::span<const Type> params) {
    std::string s = "template <";
    bool first = true;
    for (const Type param : params) {
        s += first ? "" : ", ";
        s += std::format("typename {}", cpp_type(param));
        first = false;
    }
    return s + '>';
}

// 呼び出しに付ける型引数 `<std::int32_t>`（なければ空文字列）。
std::string template_args(std::span<const Type> args) {
    if (args.empty()) {
        return "";
    }
    std::string s = "<";
    bool first = true;
    for (const Type arg : args) {
        s += first ? "" : ", ";
        s += cpp_type(arg);
        first = false;
    }
    return s + '>';
}

std::string cpp_type(Type type) {
    switch (type.kind()) {
        case TypeKind::Void:
            return "void";
        case TypeKind::Bool:
            return "bool";
        case TypeKind::I8:
            return "std::int8_t";
        case TypeKind::I16:
            return "std::int16_t";
        case TypeKind::I32:
            return "std::int32_t";
        case TypeKind::I64:
            return "std::int64_t";
        case TypeKind::ISize:
            return "std::ptrdiff_t";
        case TypeKind::U8:
            return "std::uint8_t";
        case TypeKind::U16:
            return "std::uint16_t";
        case TypeKind::U32:
            return "std::uint32_t";
        case TypeKind::U64:
            return "std::uint64_t";
        case TypeKind::USize:
            return "std::size_t";
        case TypeKind::F32:
            return "float";
        case TypeKind::F64:
            return "double";
        case TypeKind::Char:
            return "char32_t";
        case TypeKind::String:
            return "::kirx::rt::String";
        case TypeKind::Json:
            return "::kirx::rt::Json";
        case TypeKind::Slice:
        case TypeKind::SpanView:
            return std::format("::kirx::rt::RangeView<{}, {}>", cpp_type(type.element()),
                               type.kind() == TypeKind::SpanView);
        case TypeKind::List:
            return std::format("::kirx::rt::List<{}>", cpp_type(type.element()));
        case TypeKind::Optional:
            return std::format("std::optional<{}>", cpp_type(type.element()));
        case TypeKind::Map:
            return std::format("::kirx::rt::Map<{}, {}>", cpp_type(type.key()),
                               cpp_type(type.element()));
        case TypeKind::Set:
            return std::format("::kirx::rt::Set<{}>", cpp_type(type.element()));
        case TypeKind::Result:
            return std::format("std::expected<{}, {}>", cpp_type(type.element()),
                               cpp_type(type.key()));
        case TypeKind::Struct:
        case TypeKind::Enum:
            return record_name(type);
        case TypeKind::Class:
            return std::format("::kirx::rt::Rc<{}>", record_name(type));
        case TypeKind::Param:
            return std::format("P_{}", type.name());
        case TypeKind::Function: {
            std::string params;
            for (const Type param : type.params()) {
                params += params.empty() ? "" : ", ";
                params += cpp_type(param);
            }
            return std::format("std::function<{}({})>", cpp_type(type.return_type()), params);
        }
        case TypeKind::Tuple: {
            std::string elements;
            for (const Type element : type.elements()) {
                elements += elements.empty() ? "" : ", ";
                elements += cpp_type(element);
            }
            return std::format("std::tuple<{}>", elements);
        }
        case TypeKind::Pointer:
            // `const` は後ろに書く（`*const *T` は `T* const*`）
            return std::format("{}{}*", cpp_type(type.element()),
                               type.is_const_pointer() ? " const" : "");
        case TypeKind::Mutex:
            return std::format("::kirx::rt::Mutex<{}>", cpp_type(type.element()));
        case TypeKind::Atomic:
            return std::format("::kirx::rt::Atomic<{}>", cpp_type(type.element()));
        case TypeKind::Channel:
            return std::format("::kirx::rt::Channel<{}>", cpp_type(type.element()));
        case TypeKind::ThreadScope:
            return "::kirx::rt::ThreadScope";
        case TypeKind::ThreadHandle:
            return std::format("::kirx::rt::ThreadHandle<{}>", cpp_type(type.element()));
        case TypeKind::Array:
            return std::format("::kirx::rt::Array<{}, {}>", cpp_type(type.element()),
                               type.array_size());
        case TypeKind::CFunction: {
            std::string params;
            for (const Type param : type.params()) {
                params += params.empty() ? "" : ", ";
                params += cpp_type(param);
            }
            return std::format("std::add_pointer_t<{}({})>", cpp_type(type.return_type()), params);
        }
        case TypeKind::Error:
            break;
    }
    bug(i18n::tr("型が決まっていない式がある"));
}

// 整数の算術・シフト・ビット演算をするランタイムの関数の名前。
std::string_view runtime_function(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add:
            return "add";
        case BinaryOp::Sub:
            return "sub";
        case BinaryOp::Mul:
            return "mul";
        case BinaryOp::Div:
            return "div";
        case BinaryOp::Rem:
            return "rem";
        case BinaryOp::Shl:
            return "shl";
        case BinaryOp::Shr:
            return "shr";
        case BinaryOp::BitAnd:
            return "bit_and";
        case BinaryOp::BitOr:
            return "bit_or";
        case BinaryOp::BitXor:
            return "bit_xor";
        default:
            break;
    }
    bug(i18n::tr("比較・論理演算にはランタイムの関数がない"));
}

// operand_type の値どうしの演算 op が panic しうる（オーバーフロー、0 での割り算、シフト量の
// 範囲外）なら true。浮動小数の演算は IEEE 754 に従い、panic しない。
// 型引数の値を比べるランタイムの関数の名前。
std::string_view generic_comparison(BinaryOp op) {
    switch (op) {
        case BinaryOp::Eq:
            return "eq";
        case BinaryOp::Ne:
            return "ne";
        case BinaryOp::Lt:
            return "lt";
        case BinaryOp::Le:
            return "le";
        case BinaryOp::Gt:
            return "gt";
        case BinaryOp::Ge:
            return "ge";
        default:
            break;
    }
    bug(i18n::tr("比較でない演算子"));
}

bool may_panic(BinaryOp op, Type operand_type) {
    if (operand_type.is_float() || operand_type.kind() == TypeKind::String ||
        operand_type.is_pointer()) {
        return false;
    }
    switch (op) {
        case BinaryOp::Add:
        case BinaryOp::Sub:
        case BinaryOp::Mul:
        case BinaryOp::Div:
        case BinaryOp::Rem:
        case BinaryOp::Shl:
        case BinaryOp::Shr:
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// 評価の順番
// ---------------------------------------------------------------------------

// 式を評価したときに起こりうること。2 つの式を C++ でどちらの順に評価しても結果が同じかを
// 判断するのに使う。
struct Effects {
    bool reads = false;  // 変数（フィールドを含む）を読む
    bool writes = false; // 変数（フィールドを含む）を書き換える
    bool calls =
        false; // 関数を呼ぶ（出力しうるし、panic しうるし、static フィールドを書き換えうる）
    bool panics = false;  // 演算が panic しうる
    bool statics = false; // static フィールドを読み書きする
};

Effects operator|(Effects a, Effects b) {
    return {
        .reads = a.reads || b.reads,
        .writes = a.writes || b.writes,
        .calls = a.calls || b.calls,
        .panics = a.panics || b.panics,
        .statics = a.statics || b.statics,
    };
}

bool has_ref_param(const kir::Function& fn) {
    return std::ranges::any_of(fn.params(), [](const kir::Local* p) { return p->is_ref(); });
}

Effects effects_of(const kir::Expr& expr) {
    switch (expr.kind()) {
        case ExprKind::IntConst:
        case ExprKind::FloatConst:
        case ExprKind::CharConst:
        case ExprKind::BoolConst:
        case ExprKind::StringConst:
            return {};
        case ExprKind::LocalRef:
            // 値を移す参照（is_move）も読むだけとみなす。移す変数は同じ式の中でほかに使わない
            // ので（kir/last_use.hpp）、評価の順を気にしなくてよい
            return {.reads = true};
        case ExprKind::Unary: {
            const auto* e = kir::cast<kir::UnaryExpr>(&expr);
            Effects result = effects_of(*e->operand());
            result.panics = result.panics || (e->op() == UnaryOp::Neg && e->type().is_integer());
            return result;
        }
        case ExprKind::Binary: {
            const auto* e = kir::cast<kir::BinaryExpr>(&expr);
            Effects result = effects_of(*e->lhs()) | effects_of(*e->rhs());
            result.panics = result.panics || may_panic(e->op(), e->lhs()->type());
            return result;
        }
        case ExprKind::IncDec: {
            const auto* e = kir::cast<kir::IncDecExpr>(&expr);
            return effects_of(*e->target()) | Effects{.writes = true, .panics = true};
        }
        case ExprKind::Assign: {
            const auto* e = kir::cast<kir::AssignExpr>(&expr);
            return effects_of(*e->target()) | effects_of(*e->value()) | Effects{.writes = true};
        }
        case ExprKind::CompoundAssign: {
            const auto* e = kir::cast<kir::CompoundAssignExpr>(&expr);
            return effects_of(*e->target()) | effects_of(*e->value()) |
                   Effects{.writes = true, .panics = may_panic(e->op(), e->type())};
        }
        case ExprKind::Call: {
            // ref 引数に渡した変数は書き換わりうる
            Effects result{
                .writes = has_ref_param(kir::cast<kir::CallExpr>(&expr)->callee()),
                .calls = true,
            };
            for (const kir::Expr* arg : kir::cast<kir::CallExpr>(&expr)->args()) {
                result = result | effects_of(*arg);
            }
            return result;
        }
        case ExprKind::BuiltinCall: {
            const auto* e = kir::cast<kir::BuiltinCallExpr>(&expr);
            Effects result{.writes = kir::builtin_mutates(e->builtin()), .calls = true};
            for (const kir::Expr* arg : e->args()) {
                result = result | effects_of(*arg);
            }
            return result;
        }
        case ExprKind::ListLiteral: {
            Effects result;
            for (const kir::Expr* element : kir::cast<kir::ListLiteralExpr>(&expr)->elements()) {
                result = result | effects_of(*element);
            }
            return result;
        }
        case ExprKind::Index: {
            const auto* e = kir::cast<kir::IndexExpr>(&expr);
            return effects_of(*e->object()) | effects_of(*e->index()) |
                   Effects{.writes = e->is_write(), .panics = true};
        }
        case ExprKind::Convert:
            return effects_of(*kir::cast<kir::ConvertExpr>(&expr)->operand()) |
                   Effects{.panics = true};
        case ExprKind::EnumCase: {
            Effects result;
            for (const kir::Expr* arg : kir::cast<kir::EnumCaseExpr>(&expr)->args()) {
                result = result | effects_of(*arg);
            }
            return result;
        }
        case ExprKind::CaseTest:
            return effects_of(*kir::cast<kir::CaseTestExpr>(&expr)->value());
        case ExprKind::CaseField:
            return effects_of(*kir::cast<kir::CaseFieldExpr>(&expr)->value());
        case ExprKind::TupleField:
            return effects_of(*kir::cast<kir::TupleFieldExpr>(&expr)->object());
        case ExprKind::AddrOf:
            return effects_of(*kir::cast<kir::AddrOfExpr>(&expr)->place());
        case ExprKind::Deref:
            return effects_of(*kir::cast<kir::DerefExpr>(&expr)->pointer()) |
                   Effects{.reads = true};
        case ExprKind::Seq:
            bug(i18n::tr("SeqExpr が展開されていない"));
        case ExprKind::Lambda:
            return {.reads = true}; // キャプチャする変数の値を読む
        case ExprKind::FunctionRef:
            return {};
        case ExprKind::Invoke: {
            // 呼んだ関数は何でもしうる（ref キャプチャした変数も書き換えうる）
            const auto* e = kir::cast<kir::InvokeExpr>(&expr);
            Effects result = effects_of(*e->callee()) | Effects{.writes = true, .calls = true};
            for (const kir::Expr* arg : e->args()) {
                result = result | effects_of(*arg);
            }
            return result;
        }
        case ExprKind::Field:
            return effects_of(*kir::cast<kir::FieldExpr>(&expr)->object());
        case ExprKind::StaticField:
            return {.reads = true, .statics = true};
        case ExprKind::This:
            return {.reads = true};
        case ExprKind::MethodCall: {
            const auto* e = kir::cast<kir::MethodCallExpr>(&expr);
            Effects result{.writes = has_ref_param(e->method()), .calls = true};
            if (e->object() != nullptr) {
                result = result | effects_of(*e->object());
                // const でないメソッドは、呼んだ値を書き換える
                result.writes = result.writes || !e->method().is_const();
            }
            for (const kir::Expr* arg : e->args()) {
                result = result | effects_of(*arg);
            }
            return result;
        }
        case ExprKind::StructLiteral: {
            Effects result;
            for (const kir::FieldValue& v : kir::cast<kir::StructLiteralExpr>(&expr)->values()) {
                result = result | effects_of(*v.value);
            }
            return result;
        }
        case ExprKind::Chain: {
            const auto* e = kir::cast<kir::ChainExpr>(&expr);
            return effects_of(*e->object()) | effects_of(*e->inner());
        }
        case ExprKind::ChainValue:
            return {.reads = true};
        case ExprKind::New: {
            // コンストラクタは何でもしうる（関数の呼び出しと同じ）
            const auto* e = kir::cast<kir::NewExpr>(&expr);
            Effects result{.calls = true};
            if (e->constructor() != nullptr) {
                result.writes = has_ref_param(*e->constructor());
            }
            for (const kir::Expr* arg : e->args()) {
                result = result | effects_of(*arg);
            }
            for (const kir::FieldValue& v : e->values()) {
                result = result | effects_of(*v.value);
            }
            return result;
        }
        case ExprKind::Interpolate: {
            Effects result;
            for (const kir::InterpolatedValue& v :
                 kir::cast<kir::InterpolateExpr>(&expr)->values()) {
                result = result | effects_of(*v.value);
            }
            return result;
        }
    }
    bug(i18n::tr("知らない種類の式"));
}

// a と b を評価する順番を入れ替えると、結果が変わりうるなら true。
//
//   - 両方が関数を呼ぶ: 出力の順番が変わりうる。
//   - 片方が関数を呼び、もう片方が panic しうる: panic の前に出力されるかが変わる。
//   - 片方が変数を書き換え、もう片方がその変数を読むか書き換える（変数までは区別しない）。
//
// 両方が panic しうるだけのとき（`a * b + c * d` など）は入れ替えてよいものとする。どちらに
// しても panic で止まり、それまでの出力も同じで、違うのはどちらの panic のメッセージが
// 出るかだけなので。M1 の関数は呼び出し元の変数を書き換えられない（ref 引数がない）ので、
// 関数呼び出しと変数の書き換えも入れ替えてよい。
bool order_matters(const Effects& a, const Effects& b) {
    if (a.calls && b.calls) {
        return true;
    }
    if ((a.calls && b.panics) || (a.panics && b.calls)) {
        return true;
    }
    // 関数は static フィールドを書き換えうる
    if ((a.calls && b.statics) || (a.statics && b.calls)) {
        return true;
    }
    return (a.writes && (b.reads || b.writes)) || (b.writes && (a.reads || a.writes));
}

// ---------------------------------------------------------------------------
// リテラル
// ---------------------------------------------------------------------------

std::string int_literal(const kir::IntConstExpr& e) {
    const std::string type = cpp_type(e.type());
    if (e.type().is_signed_integer()) {
        const std::int64_t value = e.signed_value();
        if (value == std::numeric_limits<std::int64_t>::min()) {
            // -9223372036854775808 は「9223372036854775808 の符号反転」と解釈され、
            // 9223372036854775808 が long long に収まらないので書けない
            return std::format("{}{{-9223372036854775807LL - 1}}", type);
        }
        const bool fits_int = value >= std::numeric_limits<std::int32_t>::min() &&
                              value <= std::numeric_limits<std::int32_t>::max();
        return std::format("{}{{{}{}}}", type, value, fits_int ? "" : "LL");
    }
    const std::uint64_t value = e.unsigned_value();
    const bool fits_int = value <= std::numeric_limits<std::int32_t>::max();
    return std::format("{}{{{}{}}}", type, value, fits_int ? "" : "ULL");
}

// 浮動小数の定数（`double{1.5}`、`float{1.5f}`）。元の値に戻せる最短の 10 進で書く。
std::string float_literal(const kir::FloatConstExpr& e) {
    const bool is_f32 = e.type().kind() == TypeKind::F32;
    std::string text =
        is_f32 ? std::format("{}", static_cast<float>(e.value())) : std::format("{}", e.value());
    if (text.find_first_of(".eE") == std::string::npos) {
        text += ".0";
    }
    if (is_f32) {
        return std::format("float{{{}f}}", text);
    }
    return std::format("double{{{}}}", text);
}

// C++ の文字列リテラル（`"..."`）。印字できる ASCII 以外は 8 進のエスケープにする
// （\x と違い、8 進は最大 3 桁で終わるので、次の文字と混ざらない）。
std::string string_literal(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte >= 0x20 && byte < 0x7F) {
            out += c;
        } else {
            out += std::format("\\{:03o}", byte);
        }
    }
    out += '"';
    return out;
}

// `#line` に書くパス。" と \ だけをエスケープする（UTF-8 のパスはそのまま）。
std::string line_directive_path(std::string_view path) {
    std::string out = "\"";
    for (const char c : path) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    out += '"';
    return out;
}

// 演算子オーバーロードのメソッドの C++ での名前。
std::string_view operator_name(ast::OverloadableOp op, bool unary) {
    switch (op) {
        case ast::OverloadableOp::Add:
            return "op_add";
        case ast::OverloadableOp::Sub:
            return unary ? "op_neg" : "op_sub";
        case ast::OverloadableOp::Mul:
            return "op_mul";
        case ast::OverloadableOp::Div:
            return "op_div";
        case ast::OverloadableOp::Rem:
            return "op_rem";
        case ast::OverloadableOp::Eq:
            return "op_eq";
        case ast::OverloadableOp::Ne:
            return "op_ne";
        case ast::OverloadableOp::Lt:
            return "op_lt";
        case ast::OverloadableOp::Le:
            return "op_le";
        case ast::OverloadableOp::Gt:
            return "op_gt";
        case ast::OverloadableOp::Ge:
            return "op_ge";
    }
    bug(i18n::tr("知らない演算子"));
}

std::string function_name(const kir::Function& fn) {
    if (const std::optional<ast::OverloadableOp> op = fn.op()) {
        return std::string{operator_name(*op, fn.params().empty())};
    }
    if (fn.overload_index() > 0) {
        // `f_名前` と重ならないように、通し番号は `f` の直後に置く
        return std::format("f{}_{}", fn.overload_index(), fn.name());
    }
    return std::format("f_{}", fn.name());
}

// フィールドの C++ の型。weak のフィールドは Weak<T>。
std::string field_type(const kir::Field& field) {
    if (field.is_weak()) {
        return std::format("::kirx::rt::Weak<{}>", record_name(field.type().element()));
    }
    return cpp_type(field.type());
}

std::string field_name(const kir::Field& field) {
    if (field.owner().is_extern()) {
        return std::string{field.name()}; // C++ の型のメンバの名前そのもの
    }
    return std::format("m_{}", field.name());
}

// C++ の関数のラッパーの名前（docs/spec.md §9.2）。トップレベルの関数は普通の関数と同じ名前、
// C++ の型のメソッドは `x_<型>_<メソッド>`、コンストラクタは `x_<型>_new<通し番号>`。
std::string extern_wrapper_name(const kir::Function& fn) {
    const kir::Struct* owner = fn.owner();
    if (owner == nullptr) {
        return function_name(fn);
    }
    const std::string record = record_name(owner->type());
    if (fn.is_constructor()) {
        return std::format("x_{}_new{}", record, fn.overload_index());
    }
    return std::format("x_{}_{}", record, function_name(fn));
}

// panic のメッセージに出す C++ の関数の名前（`std::sqrt`、`mylib::Engine::step`）。
std::string extern_display_name(const kir::Function& fn) {
    const auto strip = [](std::string_view name) {
        return std::string{name.starts_with("::") ? name.substr(2) : name};
    };
    const kir::Struct* owner = fn.owner();
    if (owner == nullptr) {
        return strip(fn.cpp_name());
    }
    if (fn.is_constructor()) {
        return strip(owner->cpp_name());
    }
    return std::format("{}::{}", strip(owner->cpp_name()), fn.name());
}

// C++ で定義する型（struct / class / interface か enum）。
using Definition = std::variant<const kir::Struct*, const kir::Enum*>;

// 値として持つ（ヒープを通さずに含む）struct / enum の型。`T?` の T も値として持つ。
void value_parts(const kir::Module& module, Type type, std::vector<Type>& out) {
    switch (type.kind()) {
        case TypeKind::Struct:
            out.push_back(type);
            // `Pair<Vec2, int>` は、値として持つ型引数の値（Vec2）も値として含む
            for (const kir::Struct* st : module.structs()) {
                if (st->type().as_struct() != type.as_struct()) {
                    continue;
                }
                const std::span<const Type> args = type.args();
                for (std::size_t i = 0; i < args.size() && i < st->value_params().size(); ++i) {
                    if (st->value_params().subspan(i, 1).front() != 0) {
                        value_parts(module, args.subspan(i, 1).front(), out);
                    }
                }
            }
            return;
        case TypeKind::Enum:
            out.push_back(type);
            return;
        case TypeKind::Optional:
        case TypeKind::Array:
            value_parts(module, type.element(), out);
            return;
        case TypeKind::Result:
            value_parts(module, type.element(), out);
            value_parts(module, type.key(), out);
            return;
        case TypeKind::Tuple:
            for (const Type element : type.elements()) {
                value_parts(module, element, out);
            }
            return;
        default:
            return;
    }
}

// struct と enum の定義を、値として含む型が先に来る順に並べる（C++ では、値として持つ型は
// 定義済みでなければならない）。class は Rc で、enum の箱に入れる値はヒープに持つので、
// 定義の順は問わない。循環がないことは意味解析で確かめてある。
std::vector<Definition> sorted_definitions(const kir::Module& module) {
    std::vector<Definition> result;
    std::vector<Definition> visiting;
    const auto find = [&](Type type) -> std::optional<Definition> {
        for (const kir::Struct* st : module.structs()) {
            if (st->type().as_struct() == type.as_struct() && type.as_struct() != nullptr) {
                return Definition{st};
            }
        }
        if (const kir::Enum* en = module.find_enum(type)) {
            return Definition{en};
        }
        return std::nullopt;
    };
    const auto visit = [&](const auto& self, Definition def) -> void {
        if (std::ranges::find(result, def) != result.end()) {
            return;
        }
        if (std::ranges::find(visiting, def) != visiting.end()) {
            bug(i18n::tr("struct が自分自身を値として含んでいる"));
        }
        visiting.push_back(def);
        std::vector<Type> parts;
        if (const auto* const* st = std::get_if<const kir::Struct*>(&def)) {
            if ((*st)->base() != nullptr) {
                // 基底 class は派生 class より先に定義する
                self(self, Definition{(*st)->base()});
            }
            for (const kir::Struct* iface : (*st)->interfaces()) {
                self(self, Definition{iface});
            }
            for (const kir::Field* field : (*st)->fields()) {
                value_parts(module, field->type(), parts);
            }
        } else {
            for (const kir::EnumCase& c : std::get<const kir::Enum*>(def)->cases()) {
                for (const kir::EnumField& field : c.fields) {
                    if (!field.boxed) {
                        value_parts(module, field.type, parts);
                    }
                }
            }
        }
        for (const Type part : parts) {
            if (const std::optional<Definition> inner = find(part)) {
                self(self, *inner);
            }
        }
        visiting.pop_back();
        result.push_back(def);
    };
    for (const kir::Struct* st : module.structs()) {
        visit(visit, Definition{st});
    }
    for (const kir::Enum* en : module.enums()) {
        visit(visit, Definition{en});
    }
    return result;
}

// enum のケースの C++ での名前。
std::string case_name(std::string_view name) {
    return std::format("c_{}", name);
}

std::string local_name(const kir::Local& local) {
    return std::format("v{}_{}", local.index(), local.name());
}

// stmt の中に defer があれば true。
bool contains_defer(const kir::Stmt& stmt) {
    switch (stmt.kind()) {
        case StmtKind::Block:
            return std::ranges::any_of(kir::cast<kir::BlockStmt>(&stmt)->stmts(),
                                       [](const kir::Stmt* s) { return contains_defer(*s); });
        case StmtKind::If: {
            const auto* s = kir::cast<kir::IfStmt>(&stmt);
            return contains_defer(*s->then_branch()) ||
                   (s->else_branch() != nullptr && contains_defer(*s->else_branch()));
        }
        case StmtKind::Loop:
            return contains_defer(*kir::cast<kir::LoopStmt>(&stmt)->body());
        case StmtKind::Defer:
            return true;
        case StmtKind::Expr:
        case StmtKind::Let:
        case StmtKind::Return:
        case StmtKind::Break:
        case StmtKind::Continue:
            return false;
    }
    return false;
}

// 文として書くとき、値を捨てることを明示しないと C++ コンパイラが「値を使っていない」と
// 警告する式なら true。
bool needs_void_cast(const kir::Expr& expr) {
    // std::expected は [[nodiscard]]
    if (expr.type().is_result()) {
        return true;
    }
    switch (expr.kind()) {
        case ExprKind::BuiltinCall:
            // ランタイムの関数の多くは [[nodiscard]]（`s.split(",");` など）
            return !expr.type().is_void();
        case ExprKind::Call:
        case ExprKind::Assign:
        case ExprKind::CompoundAssign:
        case ExprKind::IncDec:
            return false;
        default:
            return true;
    }
}

// ---------------------------------------------------------------------------
// 生成
// ---------------------------------------------------------------------------

// 書き出す部分（generate_cpp_files）。
enum class Part : std::uint8_t {
    // 1 つのソースファイルにすべて
    All,
    // モジュールのヘッダ（宣言、struct の定義、テンプレートの定義）
    Header,
    // モジュールのソース（テンプレートでない関数・メソッドの定義）
    Source,
    // C++ の関数を呼ぶラッパーの定義（例外を有効にしてコンパイルする。docs/spec.md §9.2）
    Bridge,
};

class Generator {
public:
    Generator(const kir::Module& module, const source::SourceManager& sources,
              const CppOptions& options, std::optional<std::uint32_t> only = std::nullopt,
              Part part = Part::All)
        : module_(module), sources_(sources), options_(options), only_(only), part_(part) {}

    std::string run() {
        line("// Generated by kirx. Do not edit.");
        if (part_ == Part::Bridge) {
            return bridge();
        }
        if (part_ == Part::Source) {
            line(std::format("#include \"{}.hpp\"", module_file_stem(only_.value_or(0))));
        } else {
            if (part_ == Part::Header) {
                line("#pragma once");
                line("");
            }
            line("#include <kirx/runtime.hpp>");
            line("");
            line("#include <cstddef>");
            line("#include <cstdint>");
            line("#include <string_view>");
            cpp_includes();
            if (part_ == Part::Header) {
                // import したモジュールの宣言（その先で import したものも、そのヘッダが含む）
                const auto& imports = module_.modules().at(only_.value_or(0)).imports;
                if (!imports.empty()) {
                    line("");
                }
                for (const std::uint32_t m : imports) {
                    line(std::format("#include \"{}.hpp\"", module_file_stem(m)));
                }
            }
        }
        const std::size_t include_at = out_.size();
        line("");
        line(std::format("namespace {} {{", kNamespace));
        line("");

        if (part_ != Part::Source) {
            declarations();
        }
        for (const kir::Struct* st : module_.structs()) {
            if (!mine(st->module()) || st->is_extern()) {
                continue;
            }
            for (const kir::Field* field : st->static_fields()) {
                if (field->default_value() == nullptr) {
                    bug(i18n::tr("static フィールドに初期値がない"));
                }
                if (!emit_definition(st->is_generic())) {
                    continue;
                }
                line_directive(field->span());
                line(std::format("{}{} {}::{} = {};", owner_template_prefix(*st),
                                 field_type(*field), record_name(st->type()), field_name(*field),
                                 expr(*field->default_value())));
            }
        }
        for (const kir::Function* fn : module_.functions()) {
            if (mine(fn->module()) && !fn->is_extern() &&
                emit_definition(!fn->type_params().empty())) {
                line("");
                function(*fn);
            }
        }
        for (const kir::Struct* st : module_.structs()) {
            if (st->is_interface() || st->is_extern() || !mine(st->module())) {
                continue;
            }
            for (const kir::Function* method : st->methods()) {
                if (emit_definition(st->is_generic() || !method->type_params().empty())) {
                    line("");
                    function(*method);
                }
            }
            if (!emit_definition(st->is_generic())) {
                continue;
            }
            for (const Forwarder& f : forwarders(*st)) {
                line("");
                forwarder_definition(*st, f);
            }
            if (!st->is_class() && !st->interfaces().empty()) {
                line("");
                line(std::format("{}{}::{}({} v) : value(std::move(v)) {{}}",
                                 owner_template_prefix(*st), box_name(st->type()),
                                 base_box_name(*st), record_name(st->type())));
            }
            if (st->is_class() && !has_constructor(*st)) {
                // 暗黙のコンストラクタ（フィールドの値は NewExpr で後から入れる）
                line("");
                line(std::format("{}{}::{}(){} {{}}", owner_template_prefix(*st),
                                 record_name(st->type()), base_record_name(st->type()),
                                 field_initializers(*st)));
            }
            if (st->is_class() && !has_destructor(*st)) {
                line("");
                line(std::format("{}{}::~{}() = default;", owner_template_prefix(*st),
                                 record_name(st->type()), base_record_name(st->type())));
            }
        }

        line("");
        line(std::format("}} // namespace {}", kNamespace));

        if ((options_.entry_point || options_.test_entry_point) &&
            (part_ == Part::All || (part_ == Part::Source && only_ == 0U))) {
            if (options_.test_entry_point) {
                test_entry_point();
            } else {
                entry_point();
            }
        }
        return finish_file(include_at);
    }

    // 書き出すモジュールに、C++ の関数のラッパーがあれば true（Part::Bridge のファイルが要る）。
    [[nodiscard]] bool has_bridge() const { return has_extern(); }

    // モジュール m のファイルの名前（拡張子なし）。入口のモジュールは `main`、ほかはパスを `/` で
    // つないだもの（`geometry/vec`）。
    [[nodiscard]] std::string module_file_stem(std::uint32_t m) const {
        const std::vector<std::string>& path = module_.modules().at(m).path;
        if (path.empty()) {
            return "main";
        }
        std::string stem;
        for (const std::string& part : path) {
            stem += stem.empty() ? "" : "/";
            stem += part;
        }
        return stem;
    }

private:
    // 書き出しているモジュールのものなら true（すべてを書き出しているときは常に true）。
    [[nodiscard]] bool mine(std::uint32_t module) const { return !only_ || *only_ == module; }

    // 定義（is_template ならテンプレートの定義）を、今書き出している部分に置くなら true。
    // テンプレートの定義はヘッダに、ほかはソースに置く。
    [[nodiscard]] bool emit_definition(bool is_template) const {
        switch (part_) {
            case Part::All:
                return true;
            case Part::Header:
                return is_template;
            case Part::Source:
                return !is_template;
            case Part::Bridge:
                return false;
        }
        return true;
    }

    // `import cpp "..."` のヘッダのインクルード。ヘッダならそのモジュールの、1 つのファイルに
    // まとめるならすべてのモジュールのもの。
    void cpp_includes() {
        std::vector<std::string> headers;
        for (std::uint32_t m = 0; m < module_.modules().size(); ++m) {
            if (!mine(m)) {
                continue;
            }
            for (const std::string& header : module_.modules().at(m).cpp_includes) {
                if (std::ranges::find(headers, header) == headers.end()) {
                    headers.push_back(header);
                }
            }
        }
        if (!headers.empty()) {
            line("");
        }
        for (const std::string& header : headers) {
            line(header.starts_with('<') ? std::format("#include {}", header)
                                         : std::format("#include \"{}\"", header));
        }
    }

    // 書き出すモジュールに、C++ の関数のラッパーがあれば true。
    [[nodiscard]] bool has_extern() const {
        return std::ranges::any_of(module_.functions(),
                                   [&](const kir::Function* fn) {
                                       return mine(fn->module()) && fn->is_extern() &&
                                              !fn->is_constant();
                                   }) ||
               std::ranges::any_of(module_.structs(), [&](const kir::Struct* st) {
                   return mine(st->module()) && st->is_extern() && !st->methods().empty();
               });
    }

    // C++ の関数のラッパーのファイル（Part::Bridge）。
    std::string bridge() {
        in_bridge_ = true;
        line("// Wrappers that call C++ functions, catch C++ exceptions at the boundary and panic");
        line("// (docs/spec.md §9.2). Only this file is compiled with exceptions enabled.");
        if (only_) {
            line(std::format("#include \"{}.hpp\"", module_file_stem(*only_)));
        } else {
            line("#include <kirx/runtime.hpp>");
            line("");
            line("#include <cstddef>");
            line("#include <cstdint>");
            line("#include <string_view>");
            cpp_includes();
        }
        line("");
        line("#include <exception>");
        line("#include <source_location>");
        line("#include <utility>");
        const std::size_t include_at = out_.size();
        line("");
        line(std::format("namespace {} {{", kNamespace));
        if (!only_) {
            line("");
            declarations();
        }
        for (const kir::Function* fn : module_.functions()) {
            if (mine(fn->module()) && fn->is_extern() && !fn->is_constant()) {
                line("");
                extern_definition(*fn);
            }
        }
        for (const kir::Struct* st : module_.structs()) {
            if (mine(st->module()) && st->is_extern()) {
                for (const kir::Function* method : st->methods()) {
                    line("");
                    extern_definition(*method);
                }
            }
        }
        line("");
        line(std::format("}} // namespace {}", kNamespace));
        return finish_file(include_at);
    }

    // C++ の関数のラッパーの宣言（definition なら定義の頭）。最後の引数は、呼んだ所の位置
    // （例外を捕まえて panic したときに表示する。生成コードは `#line` で .kirx
    // の行を指している）。
    static std::string extern_signature(const kir::Function& fn, bool definition) {
        std::vector<std::string> params;
        const kir::Struct* owner = fn.owner();
        if (owner != nullptr && !fn.is_static() && !fn.is_constructor()) {
            const std::string record = record_name(owner->type());
            params.push_back(fn.is_const() ? std::format("const {}& k_self", record)
                                           : std::format("{}& k_self", record));
        }
        for (const kir::Local* param : fn.params()) {
            if (param->is_ref()) {
                params.push_back(
                    std::format("{}& {}", cpp_type(param->type()), local_name(*param)));
            } else if (param->is_const_ref()) {
                params.push_back(
                    std::format("{}& {}", const_type(param->type()), local_name(*param)));
            } else {
                params.push_back(std::format("{} {}", cpp_type(param->type()), local_name(*param)));
            }
        }
        params.emplace_back(definition
                                ? "std::source_location k_loc"
                                : "std::source_location k_loc = std::source_location::current()");
        const std::string ret =
            fn.is_constructor() ? record_name(owner->type()) : cpp_type(fn.return_type());
        return std::format("{} {}({})", ret, extern_wrapper_name(fn), join(params));
    }

    // C++ の関数のラッパーの定義。C++ の関数を呼び、例外が飛んできたら panic する。kirx の値は
    // ランタイムの to_cpp / from_cpp で C++ の値に変える（kirx/cpp.hpp）。
    void extern_definition(const kir::Function& fn) {
        line(extern_signature(fn, true) + " {");
        ++indent_;
        line("try {");
        ++indent_;
        std::vector<std::string> args;
        for (const kir::Local* param : fn.params()) {
            if (param->is_ref()) {
                args.push_back(local_name(*param));
            } else if (param->is_const_ref()) {
                args.push_back(std::format("{}to_cpp({})", kRuntime, local_name(*param)));
            } else {
                args.push_back(
                    std::format("{}to_cpp(std::move({}))", kRuntime, local_name(*param)));
            }
        }
        const kir::Struct* owner = fn.owner();
        std::string call;
        if (owner == nullptr) {
            call = std::format("{}({})", fn.cpp_name(), join(args));
        } else if (fn.is_constructor()) {
            call = std::format("{}({})", record_name(owner->type()), join(args));
        } else if (const std::optional<ast::OverloadableOp> op = fn.op()) {
            call = args.empty()
                       ? std::format("(-k_self)")
                       : std::format("(k_self {} {})", ast::op_spelling(*op), args.front());
        } else if (fn.is_static()) {
            call = std::format("{}::{}({})", record_name(owner->type()), fn.cpp_name(), join(args));
        } else {
            call = std::format("k_self.{}({})", fn.cpp_name(), join(args));
        }
        if (fn.is_constructor()) {
            line(std::format("return {};", call));
        } else if (fn.return_type().is_void()) {
            line(call + ";");
        } else {
            line(std::format("return {}from_cpp<{}>({});", kRuntime, cpp_type(fn.return_type()),
                             call));
        }
        --indent_;
        const std::string name = extern_display_name(fn);
        line("} catch (const std::exception& k_e) {");
        line(std::format("    {}cpp_exception(\"{}\", k_e.what(), k_loc);", kRuntime, name));
        line("} catch (...) {");
        line(std::format("    {}cpp_exception(\"{}\", nullptr, k_loc);", kRuntime, name));
        line("}");
        --indent_;
        line("}");
    }

    // struct と関数の宣言、struct の定義（ヘッダに置くもの）。
    void declarations() {
        // struct と関数は互いに参照し合えるので、先にすべて宣言する
        bool declared = false;
        for (const kir::Struct* st : module_.structs()) {
            if (!mine(st->module())) {
                continue;
            }
            declared = true;
            if (st->is_extern()) {
                // C++ の型はそのまま使う（docs/spec.md §9.2）
                line(std::format("using {} = {};", record_name(st->type()), st->cpp_name()));
            } else if (st->is_generic()) {
                line(std::format("{} struct {};", template_header(st->type_params()),
                                 base_record_name(st->type())));
            } else {
                line(std::format("struct {};", record_name(st->type())));
            }
        }
        for (const kir::Enum* en : module_.enums()) {
            if (!mine(en->module())) {
                continue;
            }
            declared = true;
            if (en->is_simple()) {
                line(std::format("enum class {} : std::uint32_t;", record_name(en->type())));
            } else {
                line(std::format("struct {};", record_name(en->type())));
            }
        }
        if (declared) {
            line("");
        }
        for (const kir::Function* fn : module_.functions()) {
            if (mine(fn->module()) && !fn->is_constant()) {
                line(fn->is_extern() ? extern_signature(*fn, false) + ";"
                                     : template_prefix(*fn) + signature(*fn, false) + ";");
            }
        }
        // C++ の型のメソッド・コンストラクタのラッパー
        for (const kir::Struct* st : module_.structs()) {
            if (mine(st->module()) && st->is_extern()) {
                for (const kir::Function* method : st->methods()) {
                    line(extern_signature(*method, false) + ";");
                }
            }
        }
        // ほかのモジュールの定義は、import したモジュールのヘッダにある
        for (const Definition& def : sorted_definitions(module_)) {
            if (const auto* const* st = std::get_if<const kir::Struct*>(&def)) {
                if (mine((*st)->module())) {
                    line("");
                    struct_definition(**st);
                }
            } else if (const kir::Enum* en = std::get<const kir::Enum*>(def); mine(en->module())) {
                line("");
                enum_definition(*en);
            }
        }
        for (const kir::Struct* st : module_.structs()) {
            if (mine(st->module()) && !st->is_class() && !st->is_interface() &&
                !st->interfaces().empty()) {
                line("");
                box_definition(*st);
            }
        }
    }

    // Generator は generate_cpp() の間だけ使う短命なオブジェクトで、コピーも代入もしない
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const kir::Module& module_;
    const source::SourceManager& sources_;
    const CppOptions& options_;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    // 書き出すモジュール（ないならすべて）と、その部分。
    std::optional<std::uint32_t> only_;
    Part part_;

    std::string out_;
    bool needs_fs_ = false;
    bool needs_json_ = false;
    bool needs_process_ = false;
    int indent_ = 0;
    // 今の関数の defer の数（C++ の変数名に使う）と、関数が defer を含むか。
    int defer_count_ = 0;
    bool has_defer_ = false;
    bool coroutine_ = false;
    // 書き出している関数。
    const kir::Function* current_function_ = nullptr;
    // C++ の関数のラッパーのファイルを書き出している間 true（`#line` を出さない。C++ の
    // コンパイルエラーがラッパーの行を指すように）。
    bool in_bridge_ = false;

    // -----------------------------------------------------------------------
    // 出力
    // -----------------------------------------------------------------------

    std::string finish_file(std::size_t include_at) {
        if (needs_process_) {
            out_.insert(include_at, "#include <kirx/process.hpp>\n");
        }
        if (needs_json_) {
            out_.insert(include_at, "#include <kirx/json.hpp>\n");
        }
        if (needs_fs_) {
            out_.insert(include_at, "#include <kirx/fs.hpp>\n");
        }
        return std::move(out_);
    }

    void line(std::string_view text) {
        if (!text.empty()) {
            out_.append(static_cast<std::size_t>(indent_) * 4, ' ');
            out_ += text;
        }
        out_ += '\n';
    }

    void line_directive(source::Span span) {
        if (!options_.line_directives || in_bridge_) {
            return;
        }
        const source::SourceFile& file = sources_.file(span.file);
        const std::uint32_t line_number = file.line_column(span.begin).line;
        // プリプロセッサの指示は行頭に書く（字下げすると生成コードが読みにくくなるので）
        out_ += std::format("#line {} {}\n", line_number, line_directive_path(file.path()));
    }

    // -----------------------------------------------------------------------
    // 関数
    // -----------------------------------------------------------------------

    // struct の定義。メソッドは宣言だけ書き、定義は後ろにまとめて書く。
    //
    // class は参照カウントを持つ Object を継承する。デストラクタは、ほかの class がすべて定義
    // された後ろで定義する（フィールドの Rc<T> を壊すには T の定義が要るので）。
    void struct_definition(const kir::Struct& st) {
        if (st.is_extern()) {
            return; // C++ の型（declarations() で別名を付けてある）
        }
        line_directive(st.span());
        if (st.is_interface()) {
            interface_definition(st);
            return;
        }
        std::vector<std::string> bases;
        if (st.base() != nullptr) {
            bases.push_back(record_name(st.base()->type()));
        }
        if (st.is_class()) {
            // 基底 class が実装済みの interface は、基底 class を通して継承している
            for (const kir::Struct* iface : st.interfaces()) {
                if (st.base() == nullptr || !implements(*st.base(), *iface)) {
                    bases.push_back(record_name(iface->type()));
                }
            }
            if (bases.empty()) {
                bases.push_back(std::format("virtual {}Object", kRuntime));
            }
        }
        if (st.is_generic()) {
            line(template_header(st.type_params()));
        }
        const std::string name = base_record_name(st.type());
        if (bases.empty()) {
            line(std::format("struct {} {{", name));
        } else {
            line(std::format("struct {} : {} {{", name, join(bases)));
        }
        ++indent_;
        if (st.is_class()) {
            // デバッグビルドのリークの報告に出す名前（kirx/rc.hpp）
            const std::string_view type_name = st.type().name();
            line(std::format("static constexpr std::string_view kirx_type_name = \"{}\";",
                             type_name.substr(0, type_name.find('<'))));
            if (st.is_shared()) {
                // 参照カウントをアトミックに増減する（kirx/rc.hpp の make）
                line("static constexpr bool kirx_shared = true;");
            }
        }
        for (const kir::Field* field : st.fields()) {
            if (st.is_class()) {
                // デフォルト値はコンストラクタの初期化子で入れる（ほかの class の定義が要ることが
                // あるので）。デフォルト値のないフィールドには、コンストラクタで必ず代入することを
                // 意味解析で確かめてある
                line(std::format("{} {}{{}};", field_type(*field), field_name(*field)));
            } else if (field->default_value() != nullptr) {
                line(std::format("{} {} = {};", field_type(*field), field_name(*field),
                                 expr(*field->default_value())));
            } else {
                line(std::format("{} {};", field_type(*field), field_name(*field)));
            }
        }
        if (has_drop(st)) {
            // デストラクタを持つ unique struct: 所有権を移した値ではデストラクタの本体を実行しない
            // ように、生きている印を持つ（コピーもできなくなる。docs/spec.md §15）
            line(std::format("{}Live k_live{{}};", kRuntime));
            line(std::format("{}() = default;", name));
            line(std::format("{0}({0}&&) noexcept = default;", name));
            line(std::format("{0}& operator=({0}&& other) noexcept {{ {1}move_assign(*this, "
                             "std::move(other)); return *this; }}",
                             name, kRuntime));
        } else if (st.is_unique()) {
            // コピーできなくする（docs/spec.md §15）
            line(std::format("[[no_unique_address]] {}NoCopy k_no_copy{{}};", kRuntime));
        }
        for (const kir::Field* field : st.static_fields()) {
            line(std::format("static {} {};", field_type(*field), field_name(*field)));
        }
        for (const kir::Function* method : st.methods()) {
            const bool is_override =
                method->is_override() || (st.is_class() && overrides_interface(st, *method));
            const bool is_virtual = method->is_virtual() && !is_override;
            line(std::format("{}{}{}{}{}{};", template_prefix(*method),
                             method->is_static() ? "static " : "", is_virtual ? "virtual " : "",
                             signature(*method, false), method->is_const() ? " const" : "",
                             is_override ? " override" : ""));
        }
        if (st.is_class() && !has_constructor(st)) {
            line(std::format("{}();", name));
        }
        if (st.is_class() && !has_destructor(st)) {
            line(std::format("~{}() override;", name));
        }
        if (st.is_class()) {
            std::vector<std::string> used;
            for (const Forwarder& f : forwarders(st)) {
                line(signature(*f.method, false) + (f.method->is_const() ? " const" : "") +
                     " override;");
                // 基底 class の同じ C++ の名前のメソッドを隠さないようにする
                const std::string method_name = function_name(*f.method);
                if (st.base() != nullptr && has_method_named(*st.base(), method_name) &&
                    std::ranges::find(used, method_name) == used.end()) {
                    line(std::format("using {}::{};", record_name(st.base()->type()), method_name));
                    used.push_back(method_name);
                }
            }
        }
        --indent_;
        line("};");
    }

    // 値を持たないケースだけの enum は enum class にする（`==` と辞書のキーにそのまま使える）。
    // 値を持つケースのある enum は、ケースごとの struct の std::variant を持つ struct にする。
    void enum_definition(const kir::Enum& en) {
        line_directive(en.span());
        if (en.is_simple()) {
            line(std::format("enum class {} : std::uint32_t {{", record_name(en.type())));
            ++indent_;
            for (const kir::EnumCase& c : en.cases()) {
                line(std::format("{},", case_name(c.name)));
            }
            --indent_;
            line("};");
            return;
        }
        line(std::format("struct {} {{", record_name(en.type())));
        ++indent_;
        std::vector<std::string> alternatives;
        for (const kir::EnumCase& c : en.cases()) {
            if (c.fields.empty()) {
                line(std::format("struct {} {{}};", case_name(c.name)));
            } else {
                line(std::format("struct {} {{", case_name(c.name)));
                ++indent_;
                std::size_t i = 0;
                for (const kir::EnumField& field : c.fields) {
                    line(std::format("{} {};", enum_field_type(field), enum_field_name(i)));
                    ++i;
                }
                --indent_;
                line("};");
            }
            alternatives.push_back(case_name(c.name));
        }
        line(std::format("std::variant<{}> value;", join(alternatives)));
        --indent_;
        line("};");
    }

    // ケースが持つ値の C++ の型。箱に入れる値は Box<T>。
    static std::string enum_field_type(const kir::EnumField& field) {
        if (field.boxed) {
            return std::format("{}Box<{}>", kRuntime, cpp_type(field.type));
        }
        return cpp_type(field.type);
    }

    // ケースが持つ i 番目の値の C++ の名前。
    static std::string enum_field_name(std::size_t i) { return std::format("f{}", i); }

    // 型 type の enum。
    const kir::Enum& enum_of(Type type) const {
        const kir::Enum* en = module_.find_enum(type);
        if (en == nullptr) {
            bug(i18n::tr("型に対応する enum がない"));
        }
        return *en;
    }

    // enum の値が、あるケースかどうか。parenthesize が false なら外側の括弧を付けない
    // （binary() と同じ）。
    std::string case_test(const kir::CaseTestExpr& e, bool parenthesize = true) {
        if (e.value()->type().is_result()) {
            return std::format("{}{}.has_value()", e.case_index() == 0 ? "" : "!",
                               object(*e.value()));
        }
        const kir::Enum& en = enum_of(e.value()->type());
        std::string text;
        if (en.is_simple()) {
            const kir::EnumCase& c = en.cases().subspan(e.case_index(), 1).front();
            text = std::format("{} == {}::{}", expr(*e.value()), record_name(en.type()),
                               case_name(c.name));
        } else {
            text = std::format("{}value.index() == {}", member_prefix(*e.value()), e.case_index());
        }
        return parenthesize ? std::format("({})", text) : text;
    }

    // enum の値（そのケースであること）が持つ値。
    std::string case_field(const kir::CaseFieldExpr& e) {
        if (e.value()->type().is_result()) {
            if (e.case_index() == 0) {
                return std::format("(*{})", object(*e.value()));
            }
            return std::format("{}.error()", object(*e.value()));
        }
        const kir::Enum& en = enum_of(e.value()->type());
        const kir::EnumCase& c = en.cases().subspan(e.case_index(), 1).front();
        const kir::EnumField& field = c.fields.subspan(e.field_index(), 1).front();
        std::string text = std::format("std::get<{}>({}value).{}", e.case_index(),
                                       member_prefix(*e.value()), enum_field_name(e.field_index()));
        if (field.boxed) {
            text += ".get()";
        }
        return text;
    }

    // enum の値を作る。
    std::string enum_case(const kir::EnumCaseExpr& e) {
        if (e.type().is_result()) {
            const std::string type = cpp_type(e.type());
            if (e.args().empty()) {
                return std::format("{}{{}}", type);
            }
            return std::format("{}{{{}, {}}}", type,
                               e.case_index() == 0 ? "std::in_place" : "std::unexpect",
                               expr(*e.args().front()));
        }
        const kir::Enum& en = enum_of(e.type());
        const kir::EnumCase& c = en.cases().subspan(e.case_index(), 1).front();
        const std::string type = record_name(e.type());
        if (en.is_simple()) {
            return std::format("{}::{}", type, case_name(c.name));
        }
        // 波括弧の初期化子は左から順に評価される
        std::vector<std::string> values;
        std::size_t i = 0;
        for (const kir::Expr* arg : e.args()) {
            const kir::EnumField& field = c.fields.subspan(i, 1).front();
            std::string value = expr(*arg);
            if (field.boxed) {
                value = std::format("{}{{{}}}", enum_field_type(field), value);
            }
            values.push_back(std::move(value));
            ++i;
        }
        return std::format("{0}{{{0}::{1}{{{2}}}}}", type, case_name(c.name), join(values));
    }

    // interface は、純粋仮想関数だけを持つ抽象 class にする。
    void interface_definition(const kir::Struct& st) {
        line(std::format("struct {} : virtual {}Object {{", record_name(st.type()), kRuntime));
        ++indent_;
        for (const kir::Function* method : st.methods()) {
            line(std::format("virtual {}{} = 0;", signature(*method, false),
                             method->is_const() ? " const" : ""));
        }
        --indent_;
        line("};");
    }

    // struct の値を interface の値として使うときの箱。値をコピーして持ち、interface のメソッドを
    // 値のメソッドに転送する。
    void box_definition(const kir::Struct& st) {
        std::vector<std::string> bases;
        for (const kir::Struct* iface : st.interfaces()) {
            bases.push_back(record_name(iface->type()));
        }
        line(std::format("{}struct {} final : {} {{", owner_template_prefix(st), base_box_name(st),
                         join(bases)));
        ++indent_;
        line(std::format("{} value;", record_name(st.type())));
        line(std::format("explicit {}({} v);", base_box_name(st), record_name(st.type())));
        for (const Forwarder& f : forwarders(st)) {
            line(signature(*f.method, false) + (f.method->is_const() ? " const" : "") +
                 " override;");
        }
        --indent_;
        line("};");
    }

    // 型 type（ジェネリックな struct なら型引数を当てはめた型）を宣言した struct。なければ
    // nullptr。
    const kir::Struct* declared_struct(Type type) const {
        if (type.as_struct() == nullptr) {
            return nullptr;
        }
        for (const kir::Struct* st : module_.structs()) {
            if (st->type().as_struct() == type.as_struct()) {
                return st;
            }
        }
        return nullptr;
    }

    static std::string base_box_name(const kir::Struct& st) {
        return std::format("b_{}{}", st.type().node()->cpp_prefix, st.name());
    }

    std::string box_name(Type type) const {
        const kir::Struct* st = declared_struct(type);
        if (st == nullptr) {
            bug(i18n::tr("型に対応する struct がない"));
        }
        return base_box_name(*st) + template_args(type.args());
    }

    // st（とその基底 class）が iface を実装していれば true。
    static bool implements(const kir::Struct& st, const kir::Struct& iface) {
        for (const kir::Struct* s = &st; s != nullptr; s = s->base()) {
            if (std::ranges::find(s->interfaces(), &iface) != s->interfaces().end()) {
                return true;
            }
        }
        return false;
    }

    // class st のメソッド method が、C++ で st の実装した interface のメソッドを override するなら
    // true（C++ の名前・引数・const が同じ）。
    static bool overrides_interface(const kir::Struct& st, const kir::Function& method) {
        if (method.is_static() || method.is_constructor() || method.is_destructor()) {
            return false;
        }
        for (const kir::Struct* s = &st; s != nullptr; s = s->base()) {
            for (const kir::Struct* iface : s->interfaces()) {
                for (const kir::Function* m : iface->methods()) {
                    if (function_name(*m) == function_name(method) && same_params(*m, method) &&
                        m->is_const() == method.is_const()) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // st（とその基底 class）に C++ の名前が name のメソッドがあれば true。
    static bool has_method_named(const kir::Struct& st, std::string_view name) {
        for (const kir::Struct* s = &st; s != nullptr; s = s->base()) {
            if (std::ranges::any_of(s->methods(), [&](const kir::Function* m) {
                    return !m->is_constructor() && !m->is_destructor() && function_name(*m) == name;
                })) {
                return true;
            }
        }
        return false;
    }

    // interface のメソッド method を、実装したメソッド impl に転送する関数。
    struct Forwarder {
        const kir::Function* method;
        const kir::Function* impl;
    };

    // st に要る転送関数。class なら、interface のメソッドと C++ の名前が違うか、基底 class で
    // 実装したメソッドについて作る（同じ名前で自分で実装したものは、C++ でもそのまま override に
    // なる）。struct なら、箱のメソッドとしてすべて作る。
    static std::vector<Forwarder> forwarders(const kir::Struct& st) {
        std::vector<Forwarder> result;
        for (const kir::Struct* iface : st.interfaces()) {
            if (st.is_class() && st.base() != nullptr && implements(*st.base(), *iface)) {
                continue;
            }
            for (const kir::Function* method : iface->methods()) {
                const kir::Function* impl = find_impl(st, *method);
                if (impl == nullptr) {
                    bug(i18n::tr("interface のメソッドを実装したメソッドがない"));
                }
                const bool same =
                    impl->owner() == &st && function_name(*impl) == function_name(*method);
                if (st.is_class() && same) {
                    continue;
                }
                const bool duplicate = std::ranges::any_of(result, [&](const Forwarder& f) {
                    return function_name(*f.method) == function_name(*method) &&
                           same_params(*f.method, *method);
                });
                if (!duplicate) {
                    result.push_back({.method = method, .impl = impl});
                }
            }
        }
        return result;
    }

    static bool same_params(const kir::Function& a, const kir::Function& b) {
        return std::ranges::equal(a.params(), b.params(),
                                  [](const kir::Local* x, const kir::Local* y) {
                                      return x->type() == y->type() && x->is_ref() == y->is_ref() &&
                                             x->is_const_ref() == y->is_const_ref();
                                  });
    }

    // interface のメソッド method を実装した、st（とその基底 class）のメソッド。
    static const kir::Function* find_impl(const kir::Struct& st, const kir::Function& method) {
        for (const kir::Struct* s = &st; s != nullptr; s = s->base()) {
            for (const kir::Function* m : s->methods()) {
                if (!m->is_static() && !m->is_constructor() && !m->is_destructor() &&
                    m->name() == method.name() && m->is_const() == method.is_const() &&
                    m->return_type() == method.return_type() && same_params(*m, method)) {
                    return m;
                }
            }
        }
        return nullptr;
    }

    void forwarder_definition(const kir::Struct& st, const Forwarder& f) {
        const std::string owner = st.is_class() ? record_name(st.type()) : box_name(st.type());
        std::string head = signature(*f.method, true);
        // signature は interface の名前で修飾するので、転送関数を持つ型の名前に置き換える
        head.replace(head.find(record_name(f.method->owner()->type()) + "::"),
                     record_name(f.method->owner()->type()).size(), owner);
        std::vector<std::string> args;
        for (const kir::Local* param : f.method->params()) {
            args.push_back(local_name(*param));
        }
        std::string callee;
        if (!st.is_class()) {
            callee = std::format("value.{}", function_name(*f.impl));
        } else if (function_name(*f.impl) == function_name(*f.method)) {
            // 同じ名前なら基底 class のメソッドを直接呼ぶ（派生 class で override したものは、
            // この転送関数も override する）
            callee =
                std::format("{}::{}", record_name(f.impl->owner()->type()), function_name(*f.impl));
        } else {
            callee = std::format("this->{}", function_name(*f.impl));
        }
        line(std::format("{}{}{} {{ return {}({}); }}", owner_template_prefix(st), head,
                         f.method->is_const() ? " const" : "", callee, join(args)));
    }

    std::string signature(const kir::Function& fn, bool definition) {
        std::string s;
        if (fn.is_constructor() || fn.is_destructor()) {
            const std::string cls = record_name(fn.owner()->type());
            const std::string name = std::format("{}{}", fn.is_destructor() ? "~" : "",
                                                 base_record_name(fn.owner()->type()));
            s = definition ? std::format("{}::{}(", cls, name) : std::format("{}(", name);
        } else {
            std::string name = function_name(fn);
            if (definition && fn.owner() != nullptr) {
                name = std::format("{}::{}", record_name(fn.owner()->type()), name);
            }
            s = std::format("{} {}(", cpp_type(fn.return_type()), name);
        }
        bool first = true;
        for (const kir::Local* param : fn.params()) {
            if (!first) {
                s += ", ";
            }
            first = false;
            if (param->is_ref()) {
                // ref 引数は呼び出し元の変数を指す参照
                s += std::format("{}{}& {}", definition ? "[[maybe_unused]] " : "",
                                 cpp_type(param->type()), local_name(*param));
            } else if (param->is_const_ref()) {
                // const ref 引数は呼び出し元の値を指す読み取り専用の参照
                s += std::format("{}{}& {}", definition ? "[[maybe_unused]] " : "",
                                 const_type(param->type()), local_name(*param));
            } else if (definition) {
                // 引数は読み取り専用（docs/spec.md §4.5）。ただし最後の使用で値を移せるように、
                // 移すとコピーが減る型は const にしない（書き換えないことは意味解析で確かめてある）
                s += std::format("[[maybe_unused]] {} {}",
                                 kir::is_movable_type(module_, param->type())
                                     ? cpp_type(param->type())
                                     : const_type(param->type()),
                                 local_name(*param));
            } else {
                s += std::format("{} {}", cpp_type(param->type()), local_name(*param));
            }
        }
        s += ')';
        if (fn.is_destructor() && !definition && fn.owner()->is_class()) {
            s += " override";
        }
        return s;
    }

    // 関数自身の型引数のテンプレートの頭（`template <typename P_T> `）。ジェネリックでなければ
    // 空文字列。
    static std::string template_prefix(const kir::Function& fn) {
        return fn.type_params().empty() ? std::string{} : template_header(fn.type_params()) + " ";
    }

    // ジェネリックな struct / class のメンバを外で定義するときのテンプレートの頭。
    static std::string owner_template_prefix(const kir::Struct& st) {
        return st.is_generic() ? template_header(st.type_params()) + " " : std::string{};
    }

    static bool has_constructor(const kir::Struct& st) {
        return std::ranges::any_of(st.methods(),
                                   [](const kir::Function* m) { return m->is_constructor(); });
    }

    static bool has_destructor(const kir::Struct& st) {
        return std::ranges::any_of(st.methods(),
                                   [](const kir::Function* m) { return m->is_destructor(); });
    }

    // デストラクタを持つ unique struct なら true。
    static bool has_drop(const kir::Struct& st) {
        return !st.is_class() && st.is_unique() && has_destructor(st);
    }

    // class のコンストラクタの初期化子（` : m_a(...), m_b(...)`）。デフォルト値のあるフィールドを
    // 宣言順に初期化する。なければ空文字列。
    // super_init は基底 class の初期化子（`t_B(...)`。なければ空文字列）で、先頭に置く。
    std::string field_initializers(const kir::Struct& st, std::string_view super_init = {}) {
        std::string s;
        if (!super_init.empty()) {
            s = std::format(" : {}", super_init);
        }
        for (const kir::Field* field : st.fields()) {
            if (field->default_value() == nullptr) {
                continue;
            }
            s += s.empty() ? " : " : ", ";
            s += std::format("{}({})", field_name(*field), expr(*field->default_value()));
        }
        return s;
    }

    void function(const kir::Function& fn) {
        if (fn.body() == nullptr) {
            bug(i18n::tr("関数の本体がない"));
        }
        line_directive(fn.span());
        if (fn.is_constructor()) {
            std::string super_init;
            if (fn.super_constructor() != nullptr) {
                super_init = std::format("{}({})", record_name(fn.owner()->base()->type()),
                                         plain_args(fn.super_args()));
            }
            line(owner_template_prefix(*fn.owner()) + signature(fn, true) +
                 field_initializers(*fn.owner(), super_init) + " {");
            // 基底 class の暗黙のコンストラクタ: 基底 class を作った後でフィールドに値を入れる
            for (const kir::FieldValue& v : fn.super_values()) {
                line(std::format("    this->{} = {};", field_name(*v.field), expr(*v.value)));
            }
        } else {
            const std::string prefix =
                (fn.owner() != nullptr ? owner_template_prefix(*fn.owner()) : std::string{}) +
                template_prefix(fn);
            line(prefix + signature(fn, true) + (fn.is_const() ? " const {" : " {"));
        }
        ++indent_;
        defer_count_ = 0;
        has_defer_ = contains_defer(*fn.body());
        current_function_ = &fn;
        if (fn.is_destructor() && has_drop(*fn.owner())) {
            // 所有権を移した後の値（中身は移した先にある）では本体を実行しない
            line("if (!k_live.alive) {");
            line("    return;");
            line("}");
        }
        const auto stmts = fn.body()->stmts();
        for (const kir::Stmt* s : stmts) {
            stmt(*s);
        }
        // void でない関数は、意味解析で必ず return すると確かめてある。C++ コンパイラが
        // そう判断できない場合（「戻り値を返さずに終わりうる」という警告）に備えて、最後の文が
        // return でなければ到達しない印を置く
        if (!fn.return_type().is_void() &&
            (stmts.empty() || !kir::isa<kir::ReturnStmt>(*stmts.back()))) {
            line(std::format("{}unreachable();", kRuntime));
        }
        --indent_;
        line("}");
    }

    void entry_point() {
        const kir::Function* main = module_.find_function("main");
        if (main == nullptr || !main->params().empty()) {
            bug(i18n::tr("入口の main がない（ドライバで検査していない）"));
        }
        line("");
        // デバッガで C++ の main が kirx の main の行に見えるように（`#line` がなければ、
        // 直前の関数の行の続きになり、.kirx にない行を指してしまう）
        line("int main() {");
        line_directive(main->span());
        ++indent_;
        if (main->return_type().is_void()) {
            line(std::format("{}::{}();", kNamespace, function_name(*main)));
            line("return 0;");
        } else if (main->return_type().kind() == TypeKind::I32) {
            line(std::format("return {}::{}();", kNamespace, function_name(*main)));
        } else {
            bug(i18n::tr("main の戻り値の型が void でも i32 でもない（ドライバで検査していない）"));
        }
        --indent_;
        line("}");
    }

    // `kirx test` の入口（CppOptions::test_entry_point）。
    void test_entry_point() {
        std::vector<std::pair<std::string, const kir::Function*>> tests;
        for (const kir::Function* fn : module_.functions()) {
            const auto& modules = options_.test_modules;
            // トップレベルの関数の名前にはモジュールを表す文字列が付いている（kir/lower.cpp）
            std::string_view written = fn->name();
            std::vector<std::string> path;
            if (fn->module() < module_.modules().size()) {
                path = module_.modules().at(fn->module()).path;
            }
            const std::string prefix = sema::Analysis::module_prefix(path);
            if (written.starts_with(prefix)) {
                written.remove_prefix(prefix.size());
            }
            if (fn->owner() != nullptr || !written.starts_with("test_") || !fn->params().empty() ||
                !fn->return_type().is_void() || !fn->type_params().empty() ||
                (!modules.empty() && std::ranges::find(modules, fn->module()) == modules.end())) {
                continue;
            }
            std::string name;
            for (const std::string& part : path) {
                name += part + ".";
            }
            name += written;
            tests.emplace_back(std::move(name), fn);
        }
        // ほかのモジュールのテストは、そのモジュールの .cpp で定義している
        if (!tests.empty()) {
            line("");
            line(std::format("namespace {} {{", kNamespace));
            for (const auto& [name, fn] : tests) {
                line(std::format("void {}();", function_name(*fn)));
            }
            line(std::format("}} // namespace {}", kNamespace));
        }
        line("");
        if (!tests.empty()) {
            line_directive(tests.front().second->span());
        }
        line("int main(int argc, char** argv) {");
        ++indent_;
        line("const std::string_view command = argc >= 2 ? argv[1] : \"\";");
        line("if (argc == 2 && command == \"--list\") {");
        ++indent_;
        for (const auto& [name, fn] : tests) {
            line(std::format("std::puts(\"{}\");", name));
        }
        line("return 0;");
        --indent_;
        line("}");
        line("if (argc == 3 && command == \"--run\") {");
        ++indent_;
        line("const std::string_view name = argv[2];");
        if (tests.empty()) {
            line("static_cast<void>(name);");
        }
        for (const auto& [name, fn] : tests) {
            line(std::format("if (name == \"{}\") {{", name));
            line(std::format("    {}::{}();", kNamespace, function_name(*fn)));
            line("    return 0;");
            line("}");
        }
        --indent_;
        line("}");
        line("return 2;");
        --indent_;
        line("}");
    }

    // -----------------------------------------------------------------------
    // 文
    // -----------------------------------------------------------------------

    void stmt(const kir::Stmt& s) {
        switch (s.kind()) {
            case StmtKind::Block:
                line_directive(s.span());
                line("{");
                block_contents(*kir::cast<kir::BlockStmt>(&s));
                line("}");
                return;
            case StmtKind::Expr: {
                line_directive(s.span());
                line(expr_stmt(*kir::cast<kir::ExprStmt>(&s)->expr()) + ";");
                return;
            }
            case StmtKind::Let: {
                const auto* let = kir::cast<kir::LetStmt>(&s);
                const kir::Local& local = let->local();
                line_directive(s.span());
                if (let->init() != nullptr) {
                    line(std::format("[[maybe_unused]] {} {} = {};",
                                     local.is_const() ? const_type(local.type())
                                                      : cpp_type(local.type()),
                                     local_name(local), expr(*let->init())));
                } else {
                    // 代入する前に読まないことは意味解析で確かめてある。C++ コンパイラの
                    // 「未初期化かもしれない」という警告を避けるため、0 で初期化しておく
                    line(std::format("[[maybe_unused]] {} {}{{}};", cpp_type(local.type()),
                                     local_name(local)));
                }
                return;
            }
            case StmtKind::If:
                line_directive(s.span());
                if_stmt(*kir::cast<kir::IfStmt>(&s), "");
                return;
            case StmtKind::Loop:
                line_directive(s.span());
                loop_stmt(*kir::cast<kir::LoopStmt>(&s));
                return;
            case StmtKind::Return: {
                const auto* ret = kir::cast<kir::ReturnStmt>(&s);
                line_directive(s.span());
                if (coroutine_) {
                    line(ret->value() ? std::format("co_return {};", expr(*ret->value())) : "co_return;");
                    return;
                }
                if (ret->value() != nullptr && has_defer_ &&
                    kir::isa<kir::LocalRefExpr>(*ret->value())) {
                    // defer の本体は戻り値を作った後に実行する。ローカル変数をそのまま返すと
                    // C++ コンパイラが戻り値とその変数を同じ場所に置き（NRVO）、defer での変更が
                    // 戻り値に見えることがあるので、コピーを返す
                    line(std::format("return static_cast<{}>({});", cpp_type(ret->value()->type()),
                                     expr(*ret->value())));
                } else if (const auto* ref = kir::dyn_cast<kir::LocalRefExpr>(ret->value());
                           ref != nullptr && ref->is_move()) {
                    // ローカル変数・値で受けた引数を返すときは、C++ でも暗黙に移す（std::move を
                    // 書くと NRVO を妨げる）
                    line(std::format("return {};", local_name(ref->local())));
                } else if (ret->value() != nullptr) {
                    line(std::format("return {};", expr(*ret->value())));
                } else {
                    line("return;");
                }
                return;
            }
            case StmtKind::Break:
                line_directive(s.span());
                line("break;");
                return;
            case StmtKind::Continue:
                line_directive(s.span());
                line("continue;");
                return;
            case StmtKind::Defer:
                // スコープを抜けるときにデストラクタが本体を実行する（後に作ったものから壊れる）
                line_directive(s.span());
                line(std::format("const {}Defer defer{}{{[&] {{", kRuntime, defer_count_++));
                {
                    const bool saved = std::exchange(coroutine_, false);
                    block_contents(*kir::cast<kir::DeferStmt>(&s)->body());
                    coroutine_ = saved;
                }
                line("}};");
                return;
        }
        bug(i18n::tr("知らない種類の文"));
    }

    void block_contents(const kir::BlockStmt& block) {
        ++indent_;
        for (const kir::Stmt* s : block.stmts()) {
            stmt(*s);
        }
        --indent_;
    }

    // prefix は `else ` のときに使う（`} else if (...) {` を 1 行に書くため）。
    void if_stmt(const kir::IfStmt& s, std::string_view prefix) {
        line(std::format("{}if ({}) {{", prefix, condition(*s.cond())));
        block_contents(*s.then_branch());
        const kir::BlockStmt* else_branch = s.else_branch();
        if (else_branch == nullptr) {
            line("}");
            return;
        }
        // `else if` は、IfStmt を 1 つだけ含むブロックになっている
        const auto stmts = else_branch->stmts();
        if (stmts.size() == 1 && kir::isa<kir::IfStmt>(*stmts.front())) {
            if_stmt(*kir::cast<kir::IfStmt>(stmts.front()), "} else ");
            return;
        }
        line("} else {");
        block_contents(*else_branch);
        line("}");
    }

    void loop_stmt(const kir::LoopStmt& s) {
        // C++ の for と同じく、continue は step へ進む
        const std::string cond = s.cond() != nullptr ? condition(*s.cond()) : "";
        if (s.step() != nullptr) {
            line(std::format("for (; {}; {}) {{", cond, expr_stmt(*s.step())));
        } else if (s.cond() != nullptr) {
            line(std::format("while ({}) {{", cond));
        } else {
            line("for (;;) {");
        }
        block_contents(*s.body());
        line("}");
    }

    // 値を捨てる式（式文と、ループの step）。
    std::string expr_stmt(const kir::Expr& e) {
        std::string text = expr(e);
        if (needs_void_cast(e)) {
            return std::format("static_cast<void>({})", text);
        }
        return text;
    }

    // if / ループの条件。外側の括弧は付けない（`if (...)` の括弧と重なるので）。
    std::string condition(const kir::Expr& e) {
        if (const auto* b = kir::dyn_cast<kir::BinaryExpr>(&e)) {
            return binary(*b, false);
        }
        if (const auto* t = kir::dyn_cast<kir::CaseTestExpr>(&e)) {
            return case_test(*t, false);
        }
        return expr(e);
    }

    // -----------------------------------------------------------------------
    // 式
    // -----------------------------------------------------------------------

    std::string expr(const kir::Expr& e) {
        switch (e.kind()) {
            case ExprKind::Lambda:
                return lambda(*kir::cast<kir::LambdaExpr>(&e));
            case ExprKind::Invoke:
                return invoke(*kir::cast<kir::InvokeExpr>(&e));
            case ExprKind::FunctionRef: {
                const kir::Function& fn = kir::cast<kir::FunctionRefExpr>(&e)->function();
                if (e.type().is_c_function()) {
                    // C の関数ポインタ（キャプチャのないトップレベルの関数のアドレス）
                    return std::format("static_cast<{}>(&{}::{})", cpp_type(e.type()), kNamespace,
                                       function_name(fn));
                }
                if (fn.is_extern()) {
                    // C++ の関数のラッパーは呼んだ所の位置を受け取るので、ラムダで包む
                    return std::format("{}([](auto&&... k_a) -> decltype(auto) {{ return "
                                       "{}::{}(std::forward<decltype(k_a)>(k_a)...); }})",
                                       cpp_type(e.type()), kNamespace, function_name(fn));
                }
                return std::format("{}({}::{})", cpp_type(e.type()), kNamespace, function_name(fn));
            }
            case ExprKind::IntConst:
                return int_literal(*kir::cast<kir::IntConstExpr>(&e));
            case ExprKind::FloatConst:
                return float_literal(*kir::cast<kir::FloatConstExpr>(&e));
            case ExprKind::CharConst:
                return std::format(
                    "char32_t{{0x{:X}}}",
                    static_cast<std::uint32_t>(kir::cast<kir::CharConstExpr>(&e)->value()));
            case ExprKind::BoolConst:
                return kir::cast<kir::BoolConstExpr>(&e)->value() ? "true" : "false";
            case ExprKind::StringConst: {
                const std::string_view value = kir::cast<kir::StringConstExpr>(&e)->value();
                return std::format("{}String::literal(std::string_view{{{}, {}}})", kRuntime,
                                   string_literal(value), value.size());
            }
            case ExprKind::LocalRef: {
                const auto* ref = kir::cast<kir::LocalRefExpr>(&e);
                if (ref->is_move()) {
                    // 最後の使用なので、コピーせずに移す（kir/last_use.hpp）
                    return std::format("std::move({})", local_name(ref->local()));
                }
                return local_name(ref->local());
            }
            case ExprKind::Unary:
                return unary(*kir::cast<kir::UnaryExpr>(&e));
            case ExprKind::Binary:
                return binary(*kir::cast<kir::BinaryExpr>(&e));
            case ExprKind::IncDec: {
                const auto* inc = kir::cast<kir::IncDecExpr>(&e);
                return std::format("{}{}_{}({})", kRuntime, inc->is_prefix() ? "pre" : "post",
                                   inc->is_increment() ? "inc" : "dec", expr(*inc->target()));
            }
            case ExprKind::Assign: {
                const auto* assign = kir::cast<kir::AssignExpr>(&e);
                // C++17 から、代入の右辺は左辺より先に評価すると決まっている
                return std::format("({} = {})", expr(*assign->target()), expr(*assign->value()));
            }
            case ExprKind::CompoundAssign:
                return compound_assign(*kir::cast<kir::CompoundAssignExpr>(&e));
            case ExprKind::Call:
                return call(*kir::cast<kir::CallExpr>(&e));
            case ExprKind::BuiltinCall:
                return builtin_call(*kir::cast<kir::BuiltinCallExpr>(&e));
            case ExprKind::Field: {
                const auto* f = kir::cast<kir::FieldExpr>(&e);
                std::string place =
                    std::format("{}{}", member_prefix(*f->object()), field_name(f->field()));
                if (f->field().owner().is_extern()) {
                    // C の構造体のフィールドは、kirx の型として読み書きする（kirx/cpp.hpp）
                    return std::format("{}c_field<{}>({})", kRuntime, cpp_type(e.type()), place);
                }
                return place;
            }
            case ExprKind::StaticField: {
                const auto* f = kir::cast<kir::StaticFieldExpr>(&e);
                return std::format("{}::{}", record_name(f->receiver_type()),
                                   field_name(f->field()));
            }
            case ExprKind::This:
                if (e.type().is_class()) {
                    // this を値として使う（参照カウントを増やした Rc にする）
                    const std::string cls = record_name(e.type());
                    return std::format("::kirx::rt::Rc<{0}>{{const_cast<{0}*>(this)}}", cls);
                }
                return "(*this)";
            case ExprKind::New:
                return new_expr(*kir::cast<kir::NewExpr>(&e));
            case ExprKind::Chain:
                return chain(*kir::cast<kir::ChainExpr>(&e));
            case ExprKind::ChainValue:
                return std::format("(*c{})", kir::cast<kir::ChainValueExpr>(&e)->id());
            case ExprKind::MethodCall:
                return method_call(*kir::cast<kir::MethodCallExpr>(&e));
            case ExprKind::StructLiteral:
                return struct_literal(*kir::cast<kir::StructLiteralExpr>(&e));
            case ExprKind::Interpolate:
                return interpolate(*kir::cast<kir::InterpolateExpr>(&e));
            case ExprKind::ListLiteral:
                return list_literal(*kir::cast<kir::ListLiteralExpr>(&e));
            case ExprKind::Index: {
                const auto& index = *kir::cast<kir::IndexExpr>(&e);
                const std::string object_text = object(*index.object());
                const std::string index_text = expr(*index.index());
                const char* method = index.is_write() ? "at_mut" : "get";
                if (!order_matters(effects_of(*index.object()), effects_of(*index.index()))) {
                    return std::format("{}.{}({})", object_text, method, index_text);
                }
                // リスト、添字の順に評価する
                return std::format("[&]() -> decltype(auto) {{ auto&& self = {}; const auto i = "
                                   "{}; return self.{}(i); }}()",
                                   object_text, index_text, method);
            }
            case ExprKind::Convert: {
                const auto* convert = kir::cast<kir::ConvertExpr>(&e);
                // ポインタの変換は `cast<T>(x)`（kirx/pointer.hpp）
                const bool pointer =
                    convert->type().is_pointer() || convert->operand()->type().is_pointer();
                return std::format("{}{}<{}>({})", kRuntime, pointer ? "ptr_cast" : "convert",
                                   cpp_type(convert->type()), expr(*convert->operand()));
            }
            case ExprKind::EnumCase:
                return enum_case(*kir::cast<kir::EnumCaseExpr>(&e));
            case ExprKind::CaseTest:
                return case_test(*kir::cast<kir::CaseTestExpr>(&e));
            case ExprKind::CaseField:
                return case_field(*kir::cast<kir::CaseFieldExpr>(&e));
            case ExprKind::TupleField: {
                const auto* f = kir::cast<kir::TupleFieldExpr>(&e);
                return std::format("std::get<{}>({})", f->index(), expr(*f->object()));
            }
            case ExprKind::AddrOf:
                return std::format("(&{})", expr(*kir::cast<kir::AddrOfExpr>(&e)->place()));
            case ExprKind::Deref:
                return std::format("(*{})", expr(*kir::cast<kir::DerefExpr>(&e)->pointer()));
            case ExprKind::Seq:
                bug(i18n::tr("SeqExpr が展開されていない"));
        }
        bug(i18n::tr("知らない種類の式"));
    }

    std::string unary(const kir::UnaryExpr& e) {
        const std::string operand = expr(*e.operand());
        switch (e.op()) {
            case UnaryOp::Not:
                return std::format("(!{})", operand);
            case UnaryOp::Neg:
                if (e.type().is_float()) {
                    return std::format("(-{})", operand);
                }
                return std::format("{}neg({})", kRuntime, operand);
            case UnaryOp::BitNot:
                return std::format("{}bit_not({})", kRuntime, operand);
        }
        bug(i18n::tr("知らない単項演算子"));
    }

    // 左辺・右辺の文字列から、演算 op の式を作る。比較と論理演算は、parenthesize なら括弧で囲む。
    // operand_type は左辺の型（浮動小数なら、算術も C++ の演算子のまま書く）。
    static std::string apply(BinaryOp op, Type operand_type, std::string_view lhs,
                             std::string_view rhs, bool parenthesize = true) {
        if (operand_type.is_param() && kir::is_comparison(op)) {
            // 型引数の値の比較（runtime/include/kirx/generic.hpp）
            return std::format("{}{}({}, {})", kRuntime, generic_comparison(op), lhs, rhs);
        }
        if (kir::is_comparison(op) || kir::is_logical(op) || operand_type.is_float() ||
            operand_type.kind() == TypeKind::String || operand_type.is_pointer()) {
            if (!parenthesize) {
                return std::format("{} {} {}", lhs, kir::op_spelling(op), rhs);
            }
            return std::format("({} {} {})", lhs, kir::op_spelling(op), rhs);
        }
        return std::format("{}{}({}, {})", kRuntime, runtime_function(op), lhs, rhs);
    }

    // parenthesize が false なら、比較と論理演算の外側の括弧を付けない（if などの条件に使う。
    // `if ((a == b))` と書くと Clang が警告するため）。
    std::string binary(const kir::BinaryExpr& e, bool parenthesize = true) {
        const std::string lhs = expr(*e.lhs());
        const std::string rhs = expr(*e.rhs());
        // && / || は C++ でも左辺を先に評価する
        const Type type = e.lhs()->type();
        if (kir::is_logical(e.op()) || !order_matters(effects_of(*e.lhs()), effects_of(*e.rhs()))) {
            return apply(e.op(), type, lhs, rhs, parenthesize);
        }
        // 左辺を先に一時変数に入れる
        return std::format("[&] {{ const auto lhs = {}; return {}; }}()", lhs,
                           apply(e.op(), type, "lhs", rhs));
    }

    std::string compound_assign(const kir::CompoundAssignExpr& e) {
        const std::string target = expr(*e.target());
        const std::string value = expr(*e.value());
        // Keep a single reference to the array element so xs[i++] updates i only once.
        if (e.target()->kind() == kir::ExprKind::Index &&
            kir::cast<kir::IndexExpr>(e.target())->object()->type().is_array()) {
            return std::format(
                "[&] {{ auto& slot = {}; const auto lhs = slot; return slot = {}; }}()", target,
                apply(e.op(), e.type(), "lhs", value));
        }
        if (!order_matters(effects_of(*e.target()), effects_of(*e.value()))) {
            return std::format("({} = {})", target, apply(e.op(), e.type(), target, value));
        }
        // `x = x op v` の右辺の x を、v より先に読む
        return std::format("[&] {{ const auto lhs = {}; return {} = {}; }}()", target, target,
                           apply(e.op(), e.type(), "lhs", value));
    }

    // 引数を左から右に評価するために、一時変数に入れる必要があれば true。
    static bool args_need_sequencing(std::span<const kir::Expr* const> args) {
        std::vector<Effects> effects;
        effects.reserve(args.size());
        for (const kir::Expr* arg : args) {
            effects.push_back(effects_of(*arg));
        }
        const std::span<const Effects> all{effects};
        for (std::size_t i = 0; i < all.size(); ++i) {
            for (const Effects& later : all.subspan(i + 1)) {
                if (order_matters(all.subspan(i).front(), later)) {
                    return true;
                }
            }
        }
        return false;
    }

    static std::string join(const std::vector<std::string>& items) {
        std::string joined;
        for (const std::string& item : items) {
            if (!joined.empty()) {
                joined += ", ";
            }
            joined += item;
        }
        return joined;
    }

    // 引数を評価する順（order が空なら左から）に一時変数 `a<引数の位置>` に入れる文と、
    // 呼び出しに渡す引数の並び。
    std::pair<std::string, std::string> sequenced_args(const kir::Function& callee,
                                                       std::span<const kir::Expr* const> args,
                                                       std::span<const std::uint32_t> order) {
        std::vector<std::uint32_t> indices(order.begin(), order.end());
        if (indices.empty()) {
            for (std::uint32_t i = 0; i < args.size(); ++i) {
                indices.push_back(i);
            }
        }
        std::string prelude;
        for (const std::uint32_t i : indices) {
            // ref 引数は値をコピーせず、変数を参照で受ける。const ref 引数は読み取り専用の参照で
            // 受ける（一時的な値なら寿命が延びる）
            const kir::Local& param = *callee.params().subspan(i, 1).front();
            const char* decl = "auto";
            if (param.is_ref()) {
                decl = "auto&";
            } else if (param.is_const_ref()) {
                decl = "const auto&";
            }
            prelude += std::format("{} a{} = {}; ", decl, i, expr(*args.subspan(i, 1).front()));
        }
        std::vector<std::string> names;
        names.reserve(args.size());
        for (std::size_t i = 0; i < args.size(); ++i) {
            // 一時変数の値は、引数に渡した後で使わないので移す（コピーできない値も渡せる）
            const kir::Local& param = *callee.params().subspan(i, 1).front();
            names.push_back(param.is_ref() || param.is_const_ref()
                                ? std::format("a{}", i)
                                : std::format("std::move(a{})", i));
        }
        return {prelude, join(names)};
    }

    std::string plain_args(std::span<const kir::Expr* const> args) {
        std::vector<std::string> texts;
        texts.reserve(args.size());
        for (const kir::Expr* arg : args) {
            texts.push_back(expr(*arg));
        }
        return join(texts);
    }

    std::string call(const kir::CallExpr& e) {
        if (e.callee().is_constant()) {
            // `extern cpp` の定数（C のマクロ・enum の値）を kirx の型にして読む
            return std::format("{}from_cpp<{}>({})", kRuntime, cpp_type(e.type()),
                               e.callee().cpp_name());
        }
        const std::string callee = std::format("{}::{}{}", kNamespace, function_name(e.callee()),
                                               template_args(e.type_args()));
        const auto args = e.args();
        if (!args_need_sequencing(args)) {
            return std::format("{}({})", callee, plain_args(args));
        }
        // 引数を順に一時変数に入れてから呼ぶ
        const auto [prelude, names] = sequenced_args(e.callee(), args, e.order());
        return std::format("[&] {{ {}return {}({}); }}()", prelude, callee, names);
    }

    // ラムダ。キャプチャは明示的に書く（値型はコピーなので、ラムダの中では読み取り専用）。
    // 本体は複数行になる（式の中に文を書く）。
    std::string lambda(const kir::LambdaExpr& e, bool async = false) {
        std::vector<std::string> captures;
        if (e.captures_this()) {
            // struct は値をコピーする（読み取り専用）。class は自身を指し、ラムダが生きている間
            // オブジェクトが壊れないように参照カウントを 1 つ持つ
            const kir::Struct* owner =
                current_function_ != nullptr ? current_function_->owner() : nullptr;
            if (owner != nullptr && owner->type().is_class()) {
                const std::string cls = record_name(owner->type());
                captures.emplace_back("this");
                captures.push_back(
                    std::format("self_ = {}Rc<{}>{{const_cast<{}*>(this)}}", kRuntime, cls, cls));
            } else {
                captures.emplace_back("*this");
            }
        }
        std::vector<std::string> prologue;
        for (const kir::Capture& c : e.captures()) {
            const std::string name = local_name(*c.local);
            if (c.owns) {
                // コピーできない値は、ラムダ（std::function に入れるのでコピーできなければ
                // ならない）のコピーどうしで共有する入れ物に移す。本体では読み取り専用の参照で使う
                captures.push_back(std::format("k_{0} = std::make_shared<{1}>(std::move({0}))",
                                               name, cpp_type(c.local->type())));
                prologue.push_back(std::format("[[maybe_unused]] {}& {} = *k_{};",
                                               const_type(c.local->type()), name, name));
            } else {
                captures.push_back(std::format("{}{}", c.by_ref ? "&" : "", name));
            }
        }
        std::vector<std::string> params;
        params.reserve(e.params().size());
        for (const kir::Local* p : e.params()) {
            params.push_back(
                std::format("[[maybe_unused]] {} {}", cpp_type(p->type()), local_name(*p)));
        }
        const Type ret = e.type().return_type();
        const std::string head = std::format(
            "[{}]({}) -> {} {{\n", join(captures), join(params),
            async ? std::format("{}AsyncTask<{}>", kRuntime, cpp_type(ret)) : cpp_type(ret));
        const bool saved_coroutine = std::exchange(coroutine_, async);

        // 本体を別の文字列に書き出す
        std::string saved_out = std::exchange(out_, {});
        const bool saved_has_defer = std::exchange(has_defer_, contains_defer(*e.body()));
        ++indent_;
        for (const std::string& p : prologue) {
            line(p);
        }
        const auto stmts = e.body()->stmts();
        for (const kir::Stmt* s : stmts) {
            stmt(*s);
        }
        if (!ret.is_void() && (stmts.empty() || !kir::isa<kir::ReturnStmt>(*stmts.back()))) {
            line(std::format("{}unreachable();", kRuntime));
        }
        if (async && ret.is_void()) {
            line("co_return;");
        }
        --indent_;
        coroutine_ = saved_coroutine;
        has_defer_ = saved_has_defer;
        const std::string body = std::exchange(out_, std::move(saved_out));
        return head + body + std::string(static_cast<std::size_t>(indent_) * 4, ' ') + "}";
    }

    // 関数型の値を呼ぶ `f(x)`。
    std::string invoke(const kir::InvokeExpr& e) {
        const auto args = e.args();
        const std::string callee =
            kir::isa<kir::LocalRefExpr>(*e.callee()) || kir::isa<kir::FieldExpr>(*e.callee())
                ? expr(*e.callee())
                : std::format("({})", expr(*e.callee()));
        bool sequence = args_need_sequencing(args);
        const Effects callee_effects = effects_of(*e.callee());
        for (const kir::Expr* arg : args) {
            sequence = sequence || order_matters(callee_effects, effects_of(*arg));
        }
        if (!sequence) {
            return std::format("{}({})", callee, plain_args(args));
        }
        // 呼ぶ値、引数の順に一時変数に入れてから呼ぶ
        std::string prelude = std::format("const auto c = {}; ", callee);
        std::vector<std::string> names;
        for (std::size_t i = 0; i < args.size(); ++i) {
            prelude += std::format("auto a{} = {}; ", i, expr(*args.subspan(i, 1).front()));
            names.push_back(std::format("std::move(a{})", i));
        }
        return std::format("[&] {{ {}return c({}); }}()", prelude, join(names));
    }

    // メンバを参照するときの、メンバの名前の前に置く部分（`obj.` / `obj->` / `this->`）。
    std::string member_prefix(const kir::Expr& e) {
        if (e.type().is_param()) {
            // 型引数の値は class（Rc）か値型かわからない
            return std::format("{}deref({}).", kRuntime, expr(e));
        }
        if (!e.type().is_class()) {
            return object(e) + ".";
        }
        if (kir::isa<kir::ThisExpr>(e)) {
            return "this->";
        }
        return object(e) + "->";
    }

    // `.` の左に置く式。後置の式として読めないものは括弧で囲む。
    std::string object(const kir::Expr& e) {
        switch (e.kind()) {
            case ExprKind::LocalRef:
            case ExprKind::Field:
            case ExprKind::StaticField:
            case ExprKind::This:
            case ExprKind::MethodCall:
            case ExprKind::Call:
            case ExprKind::StructLiteral:
            case ExprKind::New:
            case ExprKind::Chain:
            case ExprKind::ChainValue:
            case ExprKind::ListLiteral:
            case ExprKind::Index:
            case ExprKind::BuiltinCall:
            case ExprKind::EnumCase:
            case ExprKind::CaseField:
            case ExprKind::TupleField:
                return expr(e);
            default:
                return std::format("({})", expr(e));
        }
    }

    // C++ の型のメソッドの呼び出し。ラッパー `x_<型>_<メソッド>(self, 引数...)` を呼ぶ。
    std::string extern_method_call(const kir::MethodCallExpr& e) {
        const kir::Function& method = e.method();
        const auto args = e.args();
        const std::string callee = std::format("{}::{}", kNamespace, extern_wrapper_name(method));
        if (e.object() == nullptr) {
            if (!args_need_sequencing(args)) {
                return std::format("{}({})", callee, plain_args(args));
            }
            const auto [prelude, names] = sequenced_args(method, args, e.order());
            return std::format("[&] {{ {}return {}({}); }}()", prelude, callee, names);
        }
        bool sequence = args_need_sequencing(args);
        const Effects object_effects = effects_of(*e.object());
        for (const kir::Expr* arg : args) {
            sequence = sequence || order_matters(object_effects, effects_of(*arg));
        }
        // 自身を書き換えるメソッドは参照で受けるので、一時的な値は変数に入れてから渡す
        const bool lvalue =
            kir::isa<kir::LocalRefExpr>(*e.object()) || kir::isa<kir::FieldExpr>(*e.object()) ||
            kir::isa<kir::StaticFieldExpr>(*e.object()) || kir::isa<kir::DerefExpr>(*e.object()) ||
            kir::isa<kir::IndexExpr>(*e.object());
        if (!sequence && (lvalue || method.is_const())) {
            const std::string rest = args.empty() ? "" : ", " + plain_args(args);
            return std::format("{}({}{})", callee, expr(*e.object()), rest);
        }
        const auto [prelude, names] = sequenced_args(method, args, e.order());
        return std::format("[&] {{ auto&& self = {}; {}return {}(self{}{}); }}()",
                           expr(*e.object()), prelude, callee, names.empty() ? "" : ", ", names);
    }

    std::string method_call(const kir::MethodCallExpr& e) {
        const kir::Function& method = e.method();
        const auto args = e.args();
        if (method.owner() != nullptr && method.owner()->is_extern()) {
            return extern_method_call(e);
        }

        if (e.object() == nullptr) {
            const std::string callee =
                std::format("{}::{}", record_name(method.owner()->type()), function_name(method));
            if (!args_need_sequencing(args)) {
                return std::format("{}({})", callee, plain_args(args));
            }
            const auto [prelude, names] = sequenced_args(method, args, e.order());
            return std::format("[&] {{ {}return {}({}); }}()", prelude, callee, names);
        }

        bool sequence = args_need_sequencing(args);
        const Effects object_effects = effects_of(*e.object());
        for (const kir::Expr* arg : args) {
            sequence = sequence || order_matters(object_effects, effects_of(*arg));
        }
        // メソッド自身がジェネリックなら `obj.template f<int>(...)`
        const std::string name =
            e.type_args().empty()
                ? function_name(method)
                : std::format("template {}{}", function_name(method), template_args(e.type_args()));
        if (!sequence) {
            return std::format("{}{}({})", member_prefix(*e.object()), name, plain_args(args));
        }
        // 呼ぶ値、引数の順に評価する。呼ぶ値が変数なら、参照で受けて書き換えられるようにする
        const auto [prelude, names] = sequenced_args(method, args, e.order());
        std::string self = "self.";
        if (e.object()->type().is_param()) {
            self = std::format("{}deref(self).", kRuntime);
        } else if (e.object()->type().is_class()) {
            self = "self->";
        }
        return std::format("[&] {{ auto&& self = {}; {}return {}{}({}); }}()", expr(*e.object()),
                           prelude, self, name, names);
    }

    // 文字列補間。書式指定のある値は std::format で文字列にしてから渡す。値どうしの評価の順番が
    // 結果に関わるなら、先に左から順に一時変数に入れる。
    std::string interpolate(const kir::InterpolateExpr& e) {
        std::vector<const kir::Expr*> values;
        for (const kir::InterpolatedValue& v : e.values()) {
            values.push_back(v.value);
        }
        const bool sequence = args_need_sequencing(values);
        std::string prelude;
        std::vector<std::string> parts;
        const auto add_text = [&](std::string_view text) {
            if (!text.empty()) {
                parts.push_back(
                    std::format("std::string_view{{{}, {}}}", string_literal(text), text.size()));
            }
        };
        add_text(e.texts().front());
        std::size_t i = 0;
        for (const kir::InterpolatedValue& v : e.values()) {
            std::string value = expr(*v.value);
            if (sequence) {
                prelude += std::format("const auto a{} = {}; ", i, value);
                value = std::format("a{}", i);
            }
            if (v.spec.empty()) {
                parts.push_back(value);
            } else {
                if (v.value->type().is_char()) {
                    // std::format は char32_t を書式化できないので、先に文字列にする
                    value = std::format("{}to_string({})", kRuntime, value);
                }
                std::string spec{v.spec};
                if (v.value->type().is_float() && spec.contains('.') &&
                    !std::string_view{"feEgG"}.contains(spec.back())) {
                    // `{pi:.2}` は小数点以下 2 桁（std::format の既定は有効数字の桁数）
                    spec += 'f';
                }
                parts.push_back(std::format("std::format({}, {})",
                                            string_literal(std::format("{{:{}}}", spec)), value));
            }
            ++i;
            add_text(e.texts().subspan(i, 1).front());
        }
        std::string call = std::format("{}interpolate({})", kRuntime, join(parts));
        if (!sequence) {
            return call;
        }
        return std::format("[&] {{ {}return {}; }}()", prelude, call);
    }

    // struct のリテラル。C++ の指示付き初期化子はフィールドの宣言順に書く必要がある。値を書かれた
    // 順に評価する必要があり、それが宣言順と違えば、先に一時変数に入れる。
    std::string struct_literal(const kir::StructLiteralExpr& e) {
        const auto values = e.values();
        if (const kir::Struct* st = declared_struct(e.type()); st != nullptr && st->is_extern()) {
            // C の構造体: 0 で初期化し、書かなかったフィールドにデフォルト値（Vulkan の sType
            // など）を入れてから、書かれた順にフィールドに値を入れる
            std::string s = std::format("[&] {{ {} k{{}}; ", cpp_type(e.type()));
            for (const kir::Field* field : st->fields()) {
                if (field->default_value() == nullptr ||
                    std::ranges::any_of(
                        values, [&](const kir::FieldValue& v) { return v.field == field; })) {
                    continue;
                }
                s += std::format("{}c_field<{}>(k.{}) = {}; ", kRuntime, cpp_type(field->type()),
                                 field_name(*field), expr(*field->default_value()));
            }
            for (const kir::FieldValue& v : values) {
                s += std::format("{}c_field<{}>(k.{}) = {}; ", kRuntime, cpp_type(v.field->type()),
                                 field_name(*v.field), expr(*v.value));
            }
            return s + "return k; }()";
        }
        if (const kir::Struct* st = declared_struct(e.type()); st != nullptr && has_drop(*st)) {
            // デストラクタを持つ unique struct は集成体でないので、作ってからフィールドに
            // 書かれた順に値を入れる
            std::string s = std::format("[&] {{ {} k; ", cpp_type(e.type()));
            for (const kir::FieldValue& v : values) {
                s += std::format("k.{} = {}; ", field_name(*v.field), expr(*v.value));
            }
            return s + "k.k_live.alive = true; return k; }()";
        }
        std::vector<std::size_t> order(values.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order.at(i) = i;
        }
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
            return values.subspan(a, 1).front().field->index() <
                   values.subspan(b, 1).front().field->index();
        });
        const bool in_order = std::ranges::is_sorted(order);
        std::vector<const kir::Expr*> exprs;
        exprs.reserve(values.size());
        for (const kir::FieldValue& v : values) {
            exprs.push_back(v.value);
        }
        const bool sequence = !in_order && args_need_sequencing(exprs);

        std::string s;
        if (sequence) {
            s = "[&] { ";
            for (std::size_t i = 0; i < values.size(); ++i) {
                s += std::format("auto a{} = {}; ", i, expr(*values.subspan(i, 1).front().value));
            }
            s += "return ";
        }
        s += cpp_type(e.type()) + "{";
        bool first = true;
        for (const std::size_t i : order) {
            if (!first) {
                s += ", ";
            }
            first = false;
            const kir::FieldValue& v = values.subspan(i, 1).front();
            const std::string value = sequence ? std::format("std::move(a{})", i) : expr(*v.value);
            s += std::format(".{} = {}", field_name(*v.field), value);
        }
        s += '}';
        if (sequence) {
            s += "; }()";
        }
        return s;
    }

    // `a?.b`。a に値がなければ null（void なら何もしない）。
    std::string chain(const kir::ChainExpr& e) {
        const std::string object_text = expr(*e.object());
        const std::string inner = expr(*e.inner());
        if (e.type().is_void()) {
            return std::format("[&] {{ auto&& c{0} = {1}; if (c{0}.has_value()) {{ {2}; }} }}()",
                               e.id(), object_text, inner);
        }
        const std::string type = cpp_type(e.type());
        const std::string value =
            e.inner()->type() == e.type() ? inner : std::format("{}{{{}}}", type, inner);
        return std::format("[&]() -> {0} {{ auto&& c{1} = {2}; if (!c{1}.has_value()) {{ return "
                           "{0}{{}}; }} return {3}; }}()",
                           type, e.id(), object_text, value);
    }

    // class のオブジェクトを作る。
    std::string new_expr(const kir::NewExpr& e) {
        if (const kir::Function* ctor = e.constructor();
            ctor != nullptr && ctor->owner() != nullptr && ctor->owner()->is_extern()) {
            // C++ の型の値を作る（コンストラクタのラッパー）
            const std::string callee =
                std::format("{}::{}", kNamespace, extern_wrapper_name(*ctor));
            const auto args = e.args();
            if (!args_need_sequencing(args)) {
                return std::format("{}({})", callee, plain_args(args));
            }
            const auto [prelude, names] = sequenced_args(*ctor, args, e.order());
            return std::format("[&] {{ {}return {}({}); }}()", prelude, callee, names);
        }
        const std::string make = std::format("{}make<{}>", kRuntime, record_name(e.type()));
        if (const kir::Function* ctor = e.constructor()) {
            const auto args = e.args();
            if (!args_need_sequencing(args)) {
                return std::format("{}({})", make, plain_args(args));
            }
            const auto [prelude, names] = sequenced_args(*ctor, args, e.order());
            return std::format("[&] {{ {}return {}({}); }}()", prelude, make, names);
        }
        // 暗黙のコンストラクタ: 作ってから、値を書かれた順にフィールドに入れる
        if (e.values().empty()) {
            return std::format("{}()", make);
        }
        std::string s = std::format("[&] {{ auto self = {}(); ", make);
        for (const kir::FieldValue& v : e.values()) {
            s += std::format("self->{} = {}; ", field_name(*v.field), expr(*v.value));
        }
        s += "return self; }()";
        return s;
    }

    std::string builtin_call(const kir::BuiltinCallExpr& e) {
        const auto args = e.args();
        const std::size_t expected = [&] -> std::size_t {
            switch (e.builtin()) {
                case kir::Builtin::OptionalNone:
                case kir::Builtin::ChannelNew:
                    return 0;
                case kir::Builtin::ListAsPtr:
                case kir::Builtin::ListAsMutPtr:
                case kir::Builtin::PointerReadCString:
                case kir::Builtin::MutexNew:
                case kir::Builtin::AtomicNew:
                case kir::Builtin::ThreadScope:
                case kir::Builtin::MutexGet:
                case kir::Builtin::AtomicLoad:
                case kir::Builtin::ChannelReceive:
                case kir::Builtin::ChannelClose:
                case kir::Builtin::HandleReady:
                case kir::Builtin::HandleAwait:
                case kir::Builtin::HandleJoin:
                    return 1;
                case kir::Builtin::MutexSet:
                case kir::Builtin::MutexUpdate:
                case kir::Builtin::AtomicStore:
                case kir::Builtin::AtomicFetchAdd:
                case kir::Builtin::AtomicFetchSub:
                case kir::Builtin::AtomicExchange:
                case kir::Builtin::ChannelSend:
                case kir::Builtin::HandleThen:
                case kir::Builtin::ScopeAsync:
                case kir::Builtin::ScopeSpawn:
                case kir::Builtin::ListParMap:
                case kir::Builtin::ListParFilter:
                case kir::Builtin::ListParForEach:
                    return 2;
                case kir::Builtin::AtomicCompareExchange:
                case kir::Builtin::ListParReduce:
                    return 3;

                case kir::Builtin::Native:
                    return args.size();
                case kir::Builtin::Print:
                case kir::Builtin::Println:
                case kir::Builtin::StringLen:
                case kir::Builtin::StringChars:
                case kir::Builtin::ListLen:
                case kir::Builtin::ListCapacity:
                case kir::Builtin::ListPop:
                case kir::Builtin::ListClear:
                case kir::Builtin::ListClearKeepCapacity:
                case kir::Builtin::OptionalWrap:
                case kir::Builtin::OptionalHasValue:
                case kir::Builtin::OptionalValue:
                case kir::Builtin::WeakLock:
                case kir::Builtin::Box:
                case kir::Builtin::MapLen:
                case kir::Builtin::MapClear:
                case kir::Builtin::MapKeys:
                case kir::Builtin::MapValues:
                case kir::Builtin::SetLen:
                case kir::Builtin::SetClear:
                case kir::Builtin::SetItems:
                case kir::Builtin::ResultIsOk:
                case kir::Builtin::ResultIsErr:
                case kir::Builtin::ResultUnwrap:
                case kir::Builtin::ResultUnwrapErr:
                case kir::Builtin::OptionalUnwrap:
                case kir::Builtin::ListSort:
                case kir::Builtin::ListEnumerate:
                    return 1;
                case kir::Builtin::ListMap:
                case kir::Builtin::ListFilter:
                case kir::Builtin::ListSortBy:
                case kir::Builtin::ListFind:
                case kir::Builtin::ListAny:
                case kir::Builtin::ListAll:
                case kir::Builtin::ListZip:
                case kir::Builtin::ListForEach:
                    return 2;
                case kir::Builtin::WithSlice:
                case kir::Builtin::WithSpan:
                    return 4;
                case kir::Builtin::ListReduce:
                    return 3;
                case kir::Builtin::ResultExpect:
                case kir::Builtin::ResultUnwrapOr:
                case kir::Builtin::OptionalExpect:
                case kir::Builtin::MapGet:
                case kir::Builtin::MapContains:
                case kir::Builtin::MapRemove:
                case kir::Builtin::SetContains:
                case kir::Builtin::SetInsert:
                case kir::Builtin::SetRemove:
                    return 2;
                case kir::Builtin::ListSetAllocator:
                case kir::Builtin::MapSet:
                    return 3;
                case kir::Builtin::StringSplit:
                case kir::Builtin::StringContains:
                case kir::Builtin::ListReserve:
                case kir::Builtin::ListPush:
                case kir::Builtin::ListContains:
                case kir::Builtin::OptionalCoalesce:
                    return 2;
            }
            return 0;
        }();
        if (args.size() != expected) {
            bug(i18n::format("{} の引数の数が違う", kir::builtin_name(e.builtin())));
        }
        // 書き換えるメソッドは C++ のメンバ関数の呼び出しにする（呼ぶ値が引数より先に評価される）
        const auto member_call = [&](std::string_view method) {
            std::vector<std::string> rest;
            for (const kir::Expr* arg : args.subspan(1)) {
                rest.push_back(expr(*arg));
            }
            return std::format("{}.{}({})", object(*args.front()), method, join(rest));
        };
        // それ以外はランタイムの関数を呼ぶ。引数の評価の順番が結果に関わるなら一時変数に入れる
        const auto free_call = [&](std::string_view function) {
            const std::string callee = std::format("{}{}", kRuntime, function);
            if (!args_need_sequencing(args)) {
                return std::format("{}({})", callee, plain_args(args));
            }
            std::string prelude;
            std::vector<std::string> names;
            for (std::size_t i = 0; i < args.size(); ++i) {
                prelude += std::format("auto a{} = {}; ", i, expr(*args.subspan(i, 1).front()));
                names.push_back(std::format("std::move(a{})", i));
            }
            return std::format("[&] {{ {}return {}({}); }}()", prelude, callee, join(names));
        };
        switch (e.builtin()) {
            case kir::Builtin::Println:
                return free_call("println");
            case kir::Builtin::Print:
                return free_call("print");
            case kir::Builtin::Native:
                needs_fs_ = needs_fs_ || e.native().starts_with("fs_");
                needs_json_ = needs_json_ || e.native().starts_with("json_");
                needs_process_ = needs_process_ || e.native().starts_with("process_");
                return free_call(e.native());
            case kir::Builtin::StringLen:
            case kir::Builtin::ListLen:
            case kir::Builtin::MapLen:
            case kir::Builtin::SetLen:
                return free_call("len");
            case kir::Builtin::MapGet:
                return member_call("find");
            case kir::Builtin::MapContains:
            case kir::Builtin::SetContains:
                return member_call("contains");
            case kir::Builtin::MapRemove:
            case kir::Builtin::SetRemove:
                return member_call("remove");
            case kir::Builtin::MapClear:
            case kir::Builtin::SetClear:
                return member_call("clear");
            case kir::Builtin::MapKeys:
                return member_call("keys");
            case kir::Builtin::MapValues:
                return member_call("values");
            case kir::Builtin::SetInsert:
                return member_call("insert");
            case kir::Builtin::SetItems:
                return member_call("items");
            case kir::Builtin::MapSet: {
                const kir::Expr& map = *args.front();
                const kir::Expr& key = *args.subspan(1, 1).front();
                const kir::Expr& value = *args.back();
                if (!args_need_sequencing(args)) {
                    return std::format("{}.set({}, {})", object(map), expr(key), expr(value));
                }
                // 代入と同じく右辺（値）を先に、次に辞書、キーの順に評価する
                return std::format("[&]() -> decltype(auto) {{ auto v = {}; auto&& self = {}; "
                                   "auto k = {}; return self.set(std::move(k), std::move(v)); }}()",
                                   expr(value), object(map), expr(key));
            }
            case kir::Builtin::StringSplit:
                return free_call("split");
            case kir::Builtin::StringChars:
                return free_call("chars");
            case kir::Builtin::StringContains:
                return free_call("contains");
            case kir::Builtin::ListPush:
                return member_call("push");
            case kir::Builtin::ListPop:
                return member_call("pop");
            case kir::Builtin::WithSlice:
            case kir::Builtin::WithSpan:
                return std::format("[&] {{ const auto start = {}; const auto count = {}; return "
                                   "{}{}({}, start, count, {}); }}()",
                                   expr(*args[1]), expr(*args[2]), kRuntime,
                                   e.builtin() == kir::Builtin::WithSpan ? "with_span"
                                                                         : "with_slice",
                                   object(*args.front()), expr(*args[3]));
            case kir::Builtin::ListClearKeepCapacity:
                return member_call("clear_keep_capacity");
            case kir::Builtin::ListCapacity:
                return member_call("capacity");
            case kir::Builtin::ListReserve:
                return member_call("reserve");
            case kir::Builtin::ListSetAllocator:
                return member_call("set_allocator");
            case kir::Builtin::ListClear:
                return member_call("clear");
            case kir::Builtin::ListContains:
                return member_call("contains");
            case kir::Builtin::ListMap:
                return free_call(std::format("list_map<{}>", cpp_type(e.type().element())));
            case kir::Builtin::ListFilter:
                return free_call("list_filter");
            case kir::Builtin::ListReduce:
                return free_call(std::format("list_reduce<{}>", cpp_type(e.type())));
            case kir::Builtin::ListSort:
                return free_call("list_sort");
            case kir::Builtin::ListSortBy:
                return free_call("list_sort_by");
            case kir::Builtin::ListFind:
                return free_call("list_find");
            case kir::Builtin::ListAny:
                return free_call("list_any");
            case kir::Builtin::ListAll:
                return free_call("list_all");
            case kir::Builtin::ListZip:
                return free_call("list_zip");
            case kir::Builtin::ListEnumerate:
                return free_call("list_enumerate");
            case kir::Builtin::ListForEach:
                return free_call("list_for_each");
            case kir::Builtin::OptionalNone:
                if (e.type().is_pointer() || e.type().is_c_function()) {
                    return std::format("static_cast<{}>(nullptr)", cpp_type(e.type()));
                }
                return std::format("{}{{}}", cpp_type(e.type()));
            case kir::Builtin::OptionalWrap:
                return std::format("{}{{{}}}", cpp_type(e.type()), expr(*args.front()));
            case kir::Builtin::OptionalHasValue:
                return member_call("has_value");
            case kir::Builtin::OptionalValue:
                return std::format("(*{})", object(*args.front()));
            case kir::Builtin::WeakLock:
                return member_call("lock");
            case kir::Builtin::Box: {
                return std::format("{}{{{}make<{}>({})}}", cpp_type(e.type()), kRuntime,
                                   box_name(args.front()->type()), expr(*args.front()));
            }
            case kir::Builtin::OptionalCoalesce:
                // 右辺は左辺に値がないときだけ評価する
                return std::format(
                    "[&]() -> {} {{ auto&& lhs = {}; if (lhs.has_value()) {{ return *lhs; }} "
                    "return {}; }}()",
                    cpp_type(e.type()), expr(*args.front()), expr(*args.back()));
            case kir::Builtin::ResultIsOk:
                return free_call("is_ok");
            case kir::Builtin::ResultIsErr:
                return free_call("is_err");
            case kir::Builtin::ResultUnwrap:
            case kir::Builtin::OptionalUnwrap:
                return free_call("unwrap");
            case kir::Builtin::ResultUnwrapErr:
                return free_call("unwrap_err");
            case kir::Builtin::ResultExpect:
            case kir::Builtin::OptionalExpect:
                return free_call("expect");
            case kir::Builtin::ResultUnwrapOr:
                return free_call("unwrap_or");
            case kir::Builtin::MutexNew:
            case kir::Builtin::AtomicNew:
                return std::format("{}{{{}}}", cpp_type(e.type()), expr(*args.front()));
            case kir::Builtin::ChannelNew:
                return std::format("{0}{{{0}::Make{{}}}}", cpp_type(e.type()));
            case kir::Builtin::ListAsPtr:
                return member_call("as_ptr");
            case kir::Builtin::ListAsMutPtr:
                return member_call("as_mut_ptr");
            case kir::Builtin::PointerReadCString:
                return free_call("read_c_string");
            case kir::Builtin::MutexGet:
                return member_call("get");
            case kir::Builtin::MutexSet:
                return member_call("set");
            case kir::Builtin::MutexUpdate:
                return member_call("update");
            case kir::Builtin::AtomicLoad:
                return member_call("load");
            case kir::Builtin::AtomicStore:
                return member_call("store");
            case kir::Builtin::AtomicFetchAdd:
                return member_call("fetch_add");
            case kir::Builtin::AtomicFetchSub:
                return member_call("fetch_sub");
            case kir::Builtin::AtomicExchange:
                return member_call("exchange");
            case kir::Builtin::AtomicCompareExchange:
                return member_call("compare_exchange");
            case kir::Builtin::ChannelSend:
                return member_call("send");
            case kir::Builtin::ChannelReceive:
                return member_call("receive");
            case kir::Builtin::ChannelClose:
                return member_call("close");
            case kir::Builtin::ThreadScope:
                return std::format("{}thread_scope<{}>({})", kRuntime, cpp_type(e.type()),
                                   expr(*args.front()));
            case kir::Builtin::HandleThen:
                return member_call("then");
            case kir::Builtin::ScopeAsync:
                if (const auto* fn = kir::dyn_cast<kir::LambdaExpr>(args.back())) {
                    return std::format("{}.async({})", object(*args.front()), lambda(*fn, true));
                }
                return member_call("spawn");
            case kir::Builtin::HandleAwait:
                if (coroutine_) {
                    return std::format("(co_await {}.suspend())", object(*args.front()));
                }
                return member_call("join");
            case kir::Builtin::ScopeSpawn:
                return member_call("spawn");
            case kir::Builtin::HandleJoin:
                return member_call("join");
            case kir::Builtin::HandleReady:
                return member_call("ready");
            case kir::Builtin::ListParMap:
                return free_call(std::format("list_par_map<{}>", cpp_type(e.type().element())));
            case kir::Builtin::ListParFilter:
                return free_call("list_par_filter");
            case kir::Builtin::ListParForEach:
                return free_call("list_par_for_each");
            case kir::Builtin::ListParReduce:
                return free_call("list_par_reduce");
        }
        bug(i18n::tr("知らない組み込み関数"));
    }

    // リストリテラル。波括弧の初期化子は左から順に評価される。
    std::string list_literal(const kir::ListLiteralExpr& e) {
        std::vector<std::string> elements;
        for (const kir::Expr* element : e.elements()) {
            elements.push_back(expr(*element));
        }
        if (e.type().is_map()) {
            // キーと値を交互に並べてある
            std::vector<std::string> entries;
            for (std::size_t i = 0; i + 1 < elements.size(); i += 2) {
                entries.push_back(std::format("{{{}, {}}}", elements.at(i), elements.at(i + 1)));
            }
            return std::format("{}{{{}}}", cpp_type(e.type()), join(entries));
        }
        if (!kir::is_copyable(e.type().element()) && !elements.empty()) {
            // コピーできない要素は initializer_list に入れられないので、順に移して作る
            return std::format("{}{{{}from_values, {}}}", cpp_type(e.type()), kRuntime,
                               join(elements));
        }
        return std::format("{}{{{}}}", cpp_type(e.type()), join(elements));
    }
};

} // namespace

std::string generate_cpp(const kir::Module& module, const source::SourceManager& sources,
                         const CppOptions& options) {
    return Generator{module, sources, options}.run();
}

std::vector<CppFile> generate_cpp_files(const kir::Module& module,
                                        const source::SourceManager& sources,
                                        const CppOptions& options) {
    if (module.modules().empty()) {
        bug(i18n::tr("モジュールの情報がない"));
    }
    std::vector<CppFile> files;
    for (std::uint32_t m = 0; m < module.modules().size(); ++m) {
        Generator header{module, sources, options, m, Part::Header};
        const std::string stem = header.module_file_stem(m);
        files.push_back({.path = stem + ".hpp", .content = header.run(), .exceptions = false});
        files.push_back({
            .path = stem + ".cpp",
            .content = Generator{module, sources, options, m, Part::Source}.run(),
            .exceptions = includes_cpp_headers(module, m),
        });
        if (Generator bridge{module, sources, options, m, Part::Bridge}; bridge.has_bridge()) {
            files.push_back({
                .path = stem + std::string{kBridgeSuffix},
                .content = bridge.run(),
                .exceptions = true,
            });
        }
    }
    return files;
}

bool includes_cpp_headers(const kir::Module& module, std::uint32_t m) {
    std::vector<bool> seen(module.modules().size(), false);
    std::vector<std::uint32_t> stack{m};
    while (!stack.empty()) {
        const std::uint32_t i = stack.back();
        stack.pop_back();
        if (i >= seen.size() || seen.at(i)) {
            continue;
        }
        seen.at(i) = true;
        const kir::ModuleInfo& info = module.modules().at(i);
        if (!info.cpp_includes.empty()) {
            return true;
        }
        stack.insert(stack.end(), info.imports.begin(), info.imports.end());
    }
    return false;
}

std::string generate_cpp_bridge(const kir::Module& module, const source::SourceManager& sources,
                                const CppOptions& options) {
    Generator bridge{module, sources, options, std::nullopt, Part::Bridge};
    return bridge.has_bridge() ? bridge.run() : std::string{};
}

} // namespace kirx::codegen
