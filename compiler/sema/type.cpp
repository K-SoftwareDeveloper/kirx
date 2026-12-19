#include "sema/type.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace kirx::sema {

namespace {

struct NamedType {
    std::string_view name;
    TypeKind kind;
};

constexpr std::array kBuiltinTypes{
    NamedType{.name = "void", .kind = TypeKind::Void},
    NamedType{.name = "bool", .kind = TypeKind::Bool},
    NamedType{.name = "i8", .kind = TypeKind::I8},
    NamedType{.name = "i16", .kind = TypeKind::I16},
    NamedType{.name = "i32", .kind = TypeKind::I32},
    NamedType{.name = "i64", .kind = TypeKind::I64},
    NamedType{.name = "isize", .kind = TypeKind::ISize},
    NamedType{.name = "u8", .kind = TypeKind::U8},
    NamedType{.name = "u16", .kind = TypeKind::U16},
    NamedType{.name = "u32", .kind = TypeKind::U32},
    NamedType{.name = "u64", .kind = TypeKind::U64},
    NamedType{.name = "usize", .kind = TypeKind::USize},
    NamedType{.name = "f32", .kind = TypeKind::F32},
    NamedType{.name = "f64", .kind = TypeKind::F64},
    NamedType{.name = "char", .kind = TypeKind::Char},
    NamedType{.name = "string", .kind = TypeKind::String},
    // 別名
    NamedType{.name = "int", .kind = TypeKind::I32},
    NamedType{.name = "uint", .kind = TypeKind::U32},
    NamedType{.name = "float", .kind = TypeKind::F32},
    NamedType{.name = "double", .kind = TypeKind::F64},
};

constexpr std::array<std::string_view, 0> kUnsupportedTypeNames{};

} // namespace

bool Type::is_integer() const {
    return is_signed_integer() || is_unsigned_integer();
}

bool Type::is_signed_integer() const {
    switch (kind_) {
        case TypeKind::I8:
        case TypeKind::I16:
        case TypeKind::I32:
        case TypeKind::I64:
        case TypeKind::ISize:
            return true;
        default:
            return false;
    }
}

bool Type::is_unsigned_integer() const {
    switch (kind_) {
        case TypeKind::U8:
        case TypeKind::U16:
        case TypeKind::U32:
        case TypeKind::U64:
        case TypeKind::USize:
            return true;
        default:
            return false;
    }
}

unsigned Type::bit_width() const {
    switch (kind_) {
        case TypeKind::I8:
        case TypeKind::U8:
            return 8;
        case TypeKind::I16:
        case TypeKind::U16:
            return 16;
        case TypeKind::I32:
        case TypeKind::U32:
            return 32;
        case TypeKind::I64:
        case TypeKind::U64:
        case TypeKind::ISize:
        case TypeKind::USize:
            return 64;
        default:
            return 0;
    }
}

std::uint64_t Type::max_value() const {
    const unsigned bits = bit_width();
    if (bits == 0) {
        return 0;
    }
    const unsigned value_bits = is_signed_integer() ? bits - 1 : bits;
    if (value_bits == 64) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return (std::uint64_t{1} << value_bits) - 1;
}

std::string_view Type::name() const {
    switch (kind_) {
        case TypeKind::Error:
            return "<error>";
        case TypeKind::Void:
            return "void";
        case TypeKind::Bool:
            return "bool";
        case TypeKind::I8:
            return "i8";
        case TypeKind::I16:
            return "i16";
        case TypeKind::I32:
            return "i32";
        case TypeKind::I64:
            return "i64";
        case TypeKind::ISize:
            return "isize";
        case TypeKind::U8:
            return "u8";
        case TypeKind::U16:
            return "u16";
        case TypeKind::U32:
            return "u32";
        case TypeKind::U64:
            return "u64";
        case TypeKind::USize:
            return "usize";
        case TypeKind::F32:
            return "f32";
        case TypeKind::F64:
            return "f64";
        case TypeKind::Char:
            return "char";
        case TypeKind::String:
            return "string";
        case TypeKind::Json:
            return "json.Value";
        case TypeKind::Struct:
            return node_ != nullptr ? std::string_view{node_->name} : "<struct>";
        case TypeKind::Class:
            return node_ != nullptr ? std::string_view{node_->name} : "<class>";
        case TypeKind::Slice:
        case TypeKind::SpanView:
        case TypeKind::List:
            return node_ != nullptr ? std::string_view{node_->name} : "<list>";
        case TypeKind::Optional:
            return node_ != nullptr ? std::string_view{node_->name} : "<optional>";
        case TypeKind::Map:
            return node_ != nullptr ? std::string_view{node_->name} : "<map>";
        case TypeKind::Set:
            return node_ != nullptr ? std::string_view{node_->name} : "<set>";
        case TypeKind::Enum:
            return node_ != nullptr ? std::string_view{node_->name} : "<enum>";
        case TypeKind::Result:
            return node_ != nullptr ? std::string_view{node_->name} : "<result>";
        case TypeKind::Param:
            return node_ != nullptr ? std::string_view{node_->name} : "<param>";
        case TypeKind::Function:
            return node_ != nullptr ? std::string_view{node_->name} : "<fn>";
        case TypeKind::Tuple:
            return node_ != nullptr ? std::string_view{node_->name} : "<tuple>";
        case TypeKind::Pointer:
            return node_ != nullptr ? std::string_view{node_->name} : "<pointer>";
        case TypeKind::Mutex:
        case TypeKind::Atomic:
        case TypeKind::Channel:
        case TypeKind::ThreadHandle:
            return node_ != nullptr ? std::string_view{node_->name} : "<sync>";
        case TypeKind::ThreadScope:
            return "thread.Scope";
        case TypeKind::Array:
            return node_ != nullptr ? std::string_view{node_->name} : "<array>";
        case TypeKind::CFunction:
            return node_ != nullptr ? std::string_view{node_->name} : "<extern fn>";
    }
    return "<unknown>";
}

std::optional<Type> builtin_type(std::string_view name) {
    for (const auto& entry : kBuiltinTypes) {
        if (entry.name == name) {
            return Type{entry.kind};
        }
    }
    return std::nullopt;
}

bool is_unsupported_builtin_type_name(std::string_view name) {
    return std::ranges::find(kUnsupportedTypeNames, name) != kUnsupportedTypeNames.end();
}

std::optional<Type> integer_type_of_suffix(lexer::NumericSuffix suffix) {
    using lexer::NumericSuffix;
    switch (suffix) {
        case NumericSuffix::I8:
            return TypeKind::I8;
        case NumericSuffix::I16:
            return TypeKind::I16;
        case NumericSuffix::I32:
            return TypeKind::I32;
        case NumericSuffix::I64:
            return TypeKind::I64;
        case NumericSuffix::ISize:
            return TypeKind::ISize;
        case NumericSuffix::U8:
            return TypeKind::U8;
        case NumericSuffix::U16:
            return TypeKind::U16;
        case NumericSuffix::U32:
            return TypeKind::U32;
        case NumericSuffix::U64:
            return TypeKind::U64;
        case NumericSuffix::USize:
            return TypeKind::USize;
        case NumericSuffix::None:
        case NumericSuffix::F32:
        case NumericSuffix::F64:
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<Type> type_of_suffix(lexer::NumericSuffix suffix) {
    switch (suffix) {
        case lexer::NumericSuffix::F32:
            return TypeKind::F32;
        case lexer::NumericSuffix::F64:
            return TypeKind::F64;
        default:
            return integer_type_of_suffix(suffix);
    }
}

bool float_fits(double value, Type type) {
    if (type.kind() == TypeKind::F32) {
        // 範囲外の double を float に変換するのは未定義動作なので、先に比べる
        return std::isfinite(value) &&
               std::fabs(value) <= static_cast<double>(std::numeric_limits<float>::max());
    }
    return type.kind() == TypeKind::F64 && std::isfinite(value);
}

bool integer_fits(std::uint64_t value, bool negated, Type type) {
    if (!type.is_integer()) {
        return false;
    }
    if (negated) {
        if (type.is_unsigned_integer()) {
            return value == 0;
        }
        // 符号付きの最小値の絶対値は最大値 + 1（i8 なら 128）
        return value == 0 || value - 1 <= type.max_value();
    }
    return value <= type.max_value();
}

} // namespace kirx::sema
