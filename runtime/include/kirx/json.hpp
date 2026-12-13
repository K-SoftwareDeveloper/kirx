// std.json の実装。JSON の公開操作を使う生成コードからだけ読み込まれる。
#pragma once

#include "kirx/json_value.hpp"
#include "kirx/stdlib.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::rt {

using JsonArray = List<Json>;
using JsonObject = std::map<String, Json>;

struct JsonNode {
    std::variant<bool, std::int64_t, std::uint64_t, double, String, JsonArray, JsonObject> value;
    // この値に含まれる配列・オブジェクトの最大の深さ。スカラーは 0。
    std::size_t depth;
};

namespace json_detail {

constexpr std::size_t kMaxDepth = 128;
constexpr std::string_view kDepthError =
    KIRX_MSG("JSON のネスト上限（128）を超えた", "JSON nesting exceeds 128 containers");

template <class T>
Json make_value(T value, std::size_t depth = 0) {
    return {std::make_shared<const JsonNode>(JsonNode{std::move(value), depth})};
}

inline std::size_t depth(const Json& value) noexcept {
    return value.node ? value.node->depth : 0;
}

inline Json make_array(JsonArray values) {
    std::size_t height = 1;
    for (const Json& value : values) {
        height = std::max(height, 1 + depth(value));
    }
    return make_value(std::move(values), height);
}

inline Json make_object(JsonObject values) {
    std::size_t height = 1;
    for (const auto& member : values) {
        height = std::max(height, 1 + depth(member.second));
    }
    return make_value(std::move(values), height);
}

template <class T>
const T* get(const Json& value) noexcept {
    return value.node ? std::get_if<T>(&value.node->value) : nullptr;
}

template <class T>
std::optional<T> extract(const Json& value) {
    if (const auto* item = get<T>(value)) {
        return *item;
    }
    return std::nullopt;
}

struct ParseError {
    std::size_t offset;
    std::string_view message;
};

template <class T>
using Parsed = std::expected<T, ParseError>;

class Parser {
public:
    explicit Parser(std::string_view input) : input_(input) {}

    Parsed<Json> parse() {
        if (const auto invalid = stdlib_detail::invalid_utf8_offset(input_)) {
            return std::unexpected{ParseError{*invalid, KIRX_MSG("不正な UTF-8", "invalid UTF-8")}};
        }
        auto value = parse_value(0);
        if (!value) {
            return value;
        }
        whitespace();
        if (pos_ != input_.size()) {
            return fail(KIRX_MSG("値の後に余分な入力がある", "unexpected input after the value"));
        }
        return value;
    }

private:
    std::string_view input_;
    std::size_t pos_ = 0;

    std::unexpected<ParseError> fail(std::string_view message) const {
        return std::unexpected{ParseError{pos_, message}};
    }

    char peek() const noexcept { return pos_ < input_.size() ? input_[pos_] : '\0'; }

    bool take(char expected) noexcept {
        if (pos_ == input_.size() || peek() != expected) {
            return false;
        }
        ++pos_;
        return true;
    }

    void whitespace() noexcept {
        while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') {
            ++pos_;
        }
    }

    Parsed<Json> literal(std::string_view keyword, Json value) {
        for (char byte : keyword) {
            if (!take(byte)) {
                return fail(KIRX_MSG("不正なリテラル", "invalid literal"));
            }
        }
        return value;
    }

    Parsed<Json> parse_value(std::size_t nesting) {
        whitespace();
        switch (peek()) {
            case 'n':
                return literal("null", Json{});
            case 't':
                return literal("true", make_value(true));
            case 'f':
                return literal("false", make_value(false));
            case '"':
                return parse_string().transform(
                    [](String value) { return make_value(std::move(value)); });
            case '[':
                if (nesting == kMaxDepth) {
                    return fail(kDepthError);
                }
                return parse_array(nesting + 1);
            case '{':
                if (nesting == kMaxDepth) {
                    return fail(kDepthError);
                }
                return parse_object(nesting + 1);
            default:
                if (peek() == '-' || is_digit(peek())) {
                    return parse_number();
                }
                return fail(KIRX_MSG("JSON の値が必要", "expected a JSON value"));
        }
    }

    Parsed<Json> parse_array(std::size_t nesting) {
        ++pos_; // [
        std::vector<Json> items;
        whitespace();
        if (take(']')) {
            return make_array(JsonArray{});
        }
        for (;;) {
            auto item = parse_value(nesting);
            if (!item) {
                return item;
            }
            items.push_back(std::move(*item));
            whitespace();
            if (take(']')) {
                return make_array(JsonArray{std::move(items)});
            }
            if (!take(',')) {
                return fail(KIRX_MSG("配列に ',' か ']' が必要", "expected ',' or ']' in array"));
            }
        }
    }

    Parsed<Json> parse_object(std::size_t nesting) {
        ++pos_; // {
        JsonObject items;
        whitespace();
        if (take('}')) {
            return make_object(std::move(items));
        }
        for (;;) {
            whitespace();
            const std::size_t key_offset = pos_;
            auto key = parse_string();
            if (!key) {
                return std::unexpected{key.error()};
            }
            auto [member, inserted] = items.try_emplace(std::move(*key));
            if (!inserted) {
                return std::unexpected{
                    ParseError{key_offset, KIRX_MSG("オブジェクトのキーが重複している",
                                                    "duplicate object key")}};
            }
            whitespace();
            if (!take(':')) {
                return fail(KIRX_MSG("キーの後に ':' が必要", "expected ':' after object key"));
            }
            auto value = parse_value(nesting);
            if (!value) {
                return value;
            }
            member->second = std::move(*value);
            whitespace();
            if (take('}')) {
                return make_object(std::move(items));
            }
            if (!take(',')) {
                return fail(
                    KIRX_MSG("オブジェクトに ',' か '}' が必要", "expected ',' or '}' in object"));
            }
        }
    }

    static bool is_digit(char byte) noexcept { return byte >= '0' && byte <= '9'; }

    bool digits() noexcept {
        const std::size_t start = pos_;
        while (is_digit(peek())) {
            ++pos_;
        }
        return pos_ != start;
    }

    Parsed<Json> parse_number() {
        const std::size_t start = pos_;
        const bool negative = take('-');
        if (take('0')) {
            if (is_digit(peek())) {
                return fail(KIRX_MSG("数値の先頭に余分な 0 がある", "leading zero in number"));
            }
        } else if (!digits()) {
            return fail(KIRX_MSG("数字が必要", "expected a digit"));
        }

        const bool fraction = take('.');
        if (fraction && !digits()) {
            return fail(KIRX_MSG("小数点の後に数字が必要", "expected digits after decimal point"));
        }
        const bool exponent = take('e') || take('E');
        if (exponent) {
            if (!take('+')) {
                take('-');
            }
            if (!digits()) {
                return fail(KIRX_MSG("指数に数字が必要", "expected exponent digits"));
            }
        }

        const std::string_view text = input_.substr(start, pos_ - start);
        const std::string_view out_of_range =
            KIRX_MSG("JSON の数値が範囲外", "JSON number out of range");
        if (fraction || exponent) {
            // The classic locale also covers libc++ versions without floating-point from_chars.
            std::istringstream stream{std::string{text}};
            stream.imbue(std::locale::classic());
            double value = 0.0;
            if (!(stream >> value) || !std::isfinite(value)) {
                return std::unexpected{ParseError{start, out_of_range}};
            }
            return make_value(value);
        }
        const auto integer = [&](auto value) -> Parsed<Json> {
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec != std::errc{}) {
                return std::unexpected{ParseError{start, out_of_range}};
            }
            return make_value(value);
        };
        return negative ? integer(std::int64_t{}) : integer(std::uint64_t{});
    }

    std::optional<char32_t> hex_quad() noexcept {
        char32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char byte = peek();
            if (is_digit(byte)) {
                value = (value << 4U) | static_cast<char32_t>(byte - '0');
            } else if (byte >= 'a' && byte <= 'f') {
                value = (value << 4U) | static_cast<char32_t>(byte - 'a' + 10);
            } else if (byte >= 'A' && byte <= 'F') {
                value = (value << 4U) | static_cast<char32_t>(byte - 'A' + 10);
            } else {
                return std::nullopt;
            }
            ++pos_;
        }
        return value;
    }

    Parsed<char32_t> unicode_escape() {
        const std::size_t start = pos_;
        const auto unit = hex_quad();
        if (!unit) {
            return fail(KIRX_MSG("Unicode エスケープには16進数4桁が必要",
                                 "expected four hex digits in Unicode escape"));
        }
        constexpr std::string_view invalid_surrogate =
            KIRX_MSG("不正なサロゲートペア", "invalid surrogate pair");
        if (*unit >= 0xDC00U && *unit <= 0xDFFFU) {
            return std::unexpected{ParseError{start, invalid_surrogate}};
        }
        if (*unit < 0xD800U || *unit > 0xDBFFU) {
            return *unit;
        }
        if (!take('\\') || !take('u')) {
            return fail(invalid_surrogate);
        }
        const auto low = hex_quad();
        if (!low || *low < 0xDC00U || *low > 0xDFFFU) {
            return fail(invalid_surrogate);
        }
        return 0x10000U + ((*unit - 0xD800U) << 10U) + (*low - 0xDC00U);
    }

    Parsed<String> parse_string() {
        if (!take('"')) {
            return fail(KIRX_MSG("文字列が必要", "expected a string"));
        }
        std::string output;
        while (pos_ < input_.size()) {
            const char byte = peek();
            if (take('"')) {
                return String{output};
            }
            if (static_cast<unsigned char>(byte) < 0x20U) {
                return fail(
                    KIRX_MSG("エスケープしていない制御文字", "unescaped control character"));
            }
            ++pos_;
            if (byte != '\\') {
                output.push_back(byte);
                continue;
            }
            const char escape = peek();
            if (escape == 'u') {
                ++pos_;
                auto scalar = unicode_escape();
                if (!scalar) {
                    return std::unexpected{scalar.error()};
                }
                char encoded[4]{};
                output.append(encoded, detail::encode_utf8(*scalar, encoded));
                continue;
            }
            constexpr std::string_view escapes = "\\\"/bfnrt";
            constexpr std::string_view decoded = "\\\"/\b\f\n\r\t";
            const auto index = escapes.find(escape);
            if (index == std::string_view::npos) {
                return fail(KIRX_MSG("不正な文字列エスケープ", "invalid string escape"));
            }
            ++pos_;
            output.push_back(decoded[index]);
        }
        return fail(KIRX_MSG("文字列が閉じていない", "unterminated string"));
    }
};

inline void write_string(std::string& out, std::string_view text) {
    out += '"';
    for (char byte : text) {
        switch (byte) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            default:
                if (const auto code = static_cast<unsigned char>(byte); code < 0x20U) {
                    std::format_to(std::back_inserter(out), "\\u{:04x}", code);
                } else {
                    out += byte;
                }
                break;
        }
    }
    out += '"';
}

inline void write_value(std::string& out, const Json& value) {
    if (!value.node) {
        out += "null";
        return;
    }
    std::visit(
        [&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, String>) {
                write_string(out, item.view());
            } else if constexpr (std::is_same_v<T, JsonArray>) {
                out += '[';
                bool first = true;
                for (const Json& child : item) {
                    if (!std::exchange(first, false)) {
                        out += ',';
                    }
                    write_value(out, child);
                }
                out += ']';
            } else if constexpr (std::is_same_v<T, JsonObject>) {
                out += '{';
                bool first = true;
                for (const auto& [key, child] : item) {
                    if (!std::exchange(first, false)) {
                        out += ',';
                    }
                    write_string(out, key.view());
                    out += ':';
                    write_value(out, child);
                }
                out += '}';
            } else if constexpr (std::is_same_v<T, double>) {
                const std::string number = std::format("{}", item);
                out += number;
                // Keep floating-point numbers distinct on the next parse, even for 1.0 or -0.0.
                if (number.find_first_of(".eE") == std::string::npos) {
                    out += ".0";
                }
            } else {
                std::format_to(std::back_inserter(out), "{}", item);
            }
        },
        value.node->value);
}

inline std::expected<Json, String> check_depth(Json value) {
    if (depth(value) > kMaxDepth) {
        return std::unexpected{String::literal(kDepthError)};
    }
    return value;
}

} // namespace json_detail

[[nodiscard]] inline std::expected<Json, String> json_parse(const String& input) {
    auto parsed = json_detail::Parser{input.view()}.parse();
    if (!parsed) {
        const auto& [offset, message] = parsed.error();
        return std::unexpected{
            String{std::format(KIRX_MSG("{} バイト目: {}", "byte {}: {}"), offset + 1, message)}};
    }
    return std::move(*parsed);
}

[[nodiscard]] inline String json_stringify(const Json& value) {
    std::string text;
    json_detail::write_value(text, value);
    return String{text};
}

[[nodiscard]] inline String json_kind(const Json& value) noexcept {
    if (!value.node) {
        return String::literal("null");
    }
    return std::visit(
        [](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, bool>) {
                return String::literal("boolean");
            } else if constexpr (std::is_integral_v<T>) {
                return String::literal("integer");
            } else if constexpr (std::is_same_v<T, double>) {
                return String::literal("number");
            } else if constexpr (std::is_same_v<T, String>) {
                return String::literal("string");
            } else if constexpr (std::is_same_v<T, JsonArray>) {
                return String::literal("array");
            } else {
                return String::literal("object");
            }
        },
        value.node->value);
}

[[nodiscard]] inline Json json_null() noexcept {
    return {};
}

[[nodiscard]] inline Json json_boolean(bool value) {
    return json_detail::make_value(value);
}

[[nodiscard]] inline Json json_integer(std::int64_t value) {
    return json_detail::make_value(value);
}

[[nodiscard]] inline Json json_unsigned(std::uint64_t value) {
    return json_detail::make_value(value);
}

[[nodiscard]] inline std::expected<Json, String> json_number(double value) {
    if (!std::isfinite(value)) {
        return std::unexpected{
            String::literal(KIRX_MSG("有限の数値が必要", "expected a finite JSON number"))};
    }
    return json_detail::make_value(value);
}

[[nodiscard]] inline std::expected<Json, String> json_text(const String& value) {
    if (!stdlib_detail::is_valid_utf8(value.view())) {
        return std::unexpected{String::literal(KIRX_MSG("不正な UTF-8", "invalid UTF-8"))};
    }
    return json_detail::make_value(value);
}

[[nodiscard]] inline std::expected<Json, String> json_array(const JsonArray& values) {
    return json_detail::check_depth(json_detail::make_array(values));
}

[[nodiscard]] inline Json json_object() {
    return json_detail::make_object({});
}

[[nodiscard]] inline std::optional<bool> json_as_bool(const Json& value) {
    return json_detail::extract<bool>(value);
}

[[nodiscard]] inline std::optional<std::int64_t> json_as_i64(const Json& value) {
    if (const auto* item = json_detail::get<std::uint64_t>(value)) {
        if (std::in_range<std::int64_t>(*item)) {
            return static_cast<std::int64_t>(*item);
        }
        return std::nullopt;
    }
    return json_detail::extract<std::int64_t>(value);
}

[[nodiscard]] inline std::optional<std::uint64_t> json_as_u64(const Json& value) {
    if (const auto* item = json_detail::get<std::int64_t>(value)) {
        if (*item >= 0) {
            return static_cast<std::uint64_t>(*item);
        }
        return std::nullopt;
    }
    return json_detail::extract<std::uint64_t>(value);
}

[[nodiscard]] inline std::optional<double> json_as_f64(const Json& value) {
    if (const auto* item = json_detail::get<std::int64_t>(value)) {
        return static_cast<double>(*item);
    }
    if (const auto* item = json_detail::get<std::uint64_t>(value)) {
        return static_cast<double>(*item);
    }
    return json_detail::extract<double>(value);
}

[[nodiscard]] inline std::optional<String> json_as_string(const Json& value) {
    return json_detail::extract<String>(value);
}

[[nodiscard]] inline std::optional<JsonArray> json_as_array(const Json& value) {
    return json_detail::extract<JsonArray>(value);
}

[[nodiscard]] inline std::optional<List<String>> json_keys(const Json& value) {
    const auto* object = json_detail::get<JsonObject>(value);
    if (!object) {
        return std::nullopt;
    }
    std::vector<String> keys;
    keys.reserve(object->size());
    for (const auto& member : *object) {
        keys.push_back(member.first);
    }
    return List<String>{std::move(keys)};
}

[[nodiscard]] inline std::optional<Json> json_get(const Json& value, const String& key) {
    const auto* object = json_detail::get<JsonObject>(value);
    if (object) {
        if (const auto member = object->find(key); member != object->end()) {
            return member->second;
        }
    }
    return std::nullopt;
}

[[nodiscard]] inline std::expected<Json, String> json_set(const Json& object, const String& key,
                                                          const Json& value) {
    const auto* current = json_detail::get<JsonObject>(object);
    if (!current) {
        return std::unexpected{
            String::literal(KIRX_MSG("JSON オブジェクトが必要", "expected a JSON object"))};
    }
    if (!stdlib_detail::is_valid_utf8(key.view())) {
        return std::unexpected{
            String::literal(KIRX_MSG("不正な UTF-8 のキー", "invalid UTF-8 key"))};
    }
    auto updated = *current;
    updated.insert_or_assign(key, value);
    return json_detail::check_depth(json_detail::make_object(std::move(updated)));
}

} // namespace kirx::rt
