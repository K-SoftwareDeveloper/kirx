// std.string and std.math are also used by the standalone LLVM runtime.
#pragma once

#include "kirx/format.hpp"
#include "kirx/int.hpp"
#include "kirx/lang.hpp"
#include "kirx/list.hpp"
#include "kirx/panic.hpp"
#include "kirx/parse_float.hpp"
#include "kirx/string.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numbers>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>

namespace kirx::rt {

namespace stdlib_detail {

// バイト数（位置）を int にする。収まらなければ panic。
inline std::int32_t to_int(std::size_t value, const std::source_location& loc) noexcept {
    if (value > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        panic(KIRX_MSG("文字列が長すぎて int で表せない",
                       "string is too long for its length to fit in int"),
              loc);
    }
    return static_cast<std::int32_t>(value);
}

constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

// UTF-8 の文字の途中（継続バイト）なら true。
constexpr bool is_continuation(char c) noexcept {
    return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U;
}

// UTF-8 が不正なら、最初の不正なバイト列の開始位置を返す。
inline std::optional<std::size_t> invalid_utf8_offset(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        std::size_t n = 0;
        char32_t cp = 0;
        if (c < 0x80) {
            ++i;
            continue;
        }
        if ((c & 0xE0U) == 0xC0U) {
            n = 1;
            cp = c & 0x1FU;
        } else if ((c & 0xF0U) == 0xE0U) {
            n = 2;
            cp = c & 0x0FU;
        } else if ((c & 0xF8U) == 0xF0U) {
            n = 3;
            cp = c & 0x07U;
        } else {
            return i;
        }
        if (i + n >= text.size()) {
            return i; // 続きのバイトが足りない
        }
        for (std::size_t k = 1; k <= n; ++k) {
            const auto d = static_cast<unsigned char>(text[i + k]);
            if ((d & 0xC0U) != 0x80U) {
                return i;
            }
            cp = (cp << 6U) | (d & 0x3FU);
        }
        const char32_t min = n == 1 ? 0x80 : (n == 2 ? 0x800 : 0x10000);
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return i;
        }
        i += n + 1;
    }
    return std::nullopt;
}

inline bool is_valid_utf8(std::string_view text) noexcept {
    return !invalid_utf8_offset(text).has_value();
}
} // namespace stdlib_detail

// ---- std.string: 文字列 ------------------------------------------------------------------

namespace stdlib_detail {

[[nodiscard]] inline std::string_view trim_start_view(std::string_view text) noexcept {
    while (!text.empty() && stdlib_detail::is_space(text.front())) {
        text.remove_prefix(1);
    }
    return text;
}

[[nodiscard]] inline std::string_view trim_end_view(std::string_view text) noexcept {
    while (!text.empty() && stdlib_detail::is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

} // namespace stdlib_detail

[[nodiscard]] inline String str_trim_start(const String& s) {
    return String{stdlib_detail::trim_start_view(s.view())};
}

[[nodiscard]] inline String str_trim_end(const String& s) {
    return String{stdlib_detail::trim_end_view(s.view())};
}

[[nodiscard]] inline String str_trim(const String& s) {
    return String{stdlib_detail::trim_end_view(stdlib_detail::trim_start_view(s.view()))};
}

[[nodiscard]] inline bool str_starts_with(const String& s, const String& prefix) noexcept {
    return s.view().starts_with(prefix.view());
}

[[nodiscard]] inline bool str_ends_with(const String& s, const String& suffix) noexcept {
    return s.view().ends_with(suffix.view());
}

// part が最初に現れるバイトの位置。なければ null。
[[nodiscard]] inline std::optional<std::int32_t>
str_find(const String& s, const String& part,
         const std::source_location loc = std::source_location::current()) noexcept {
    const std::size_t found = s.view().find(part.view());
    if (found == std::string_view::npos) {
        return std::nullopt;
    }
    return stdlib_detail::to_int(found, loc);
}

// from をすべて to に置き換える。from が空なら panic。
[[nodiscard]] inline String
str_replace(const String& s, const String& from, const String& to,
            const std::source_location loc = std::source_location::current()) {
    if (from.empty()) {
        panic(KIRX_MSG("replace の置き換える文字列が空", "replace: the string to replace is empty"),
              loc);
    }
    const std::string_view text = s.view();
    std::string out;
    std::size_t start = 0;
    while (true) {
        const std::size_t found = text.find(from.view(), start);
        if (found == std::string_view::npos) {
            out.append(text.substr(start));
            return String{out};
        }
        out.append(text.substr(start, found - start));
        out.append(to.view());
        start = found + from.size();
    }
}

// ASCII の英字だけを大文字・小文字にする。
[[nodiscard]] inline String str_to_upper(const String& s) {
    std::string out{s.view()};
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return String{out};
}

[[nodiscard]] inline String str_to_lower(const String& s) {
    std::string out{s.view()};
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return String{out};
}

// s を count 回つなげる。count が負なら panic。
[[nodiscard]] inline String
str_repeat(const String& s, std::int32_t count,
           const std::source_location loc = std::source_location::current()) {
    if (count < 0) {
        panic(KIRX_MSG("repeat の回数が負", "repeat count is negative"), loc);
    }
    std::string out;
    out.reserve(s.size() * static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count; ++i) {
        out.append(s.view());
    }
    return String{out};
}

// [start, end) のバイトの部分。範囲外か、文字（UTF-8）の途中で切るなら panic。
[[nodiscard]] inline String
str_slice(const String& s, std::int32_t start, std::int32_t end,
          const std::source_location loc = std::source_location::current()) {
    const std::string_view text = s.view();
    if (start < 0 || end < start || static_cast<std::size_t>(end) > text.size()) {
        panic(KIRX_MSG("slice の範囲が文字列の外", "slice range is outside the string"), loc);
    }
    const auto from = static_cast<std::size_t>(start);
    const auto to = static_cast<std::size_t>(end);
    if ((from < text.size() && stdlib_detail::is_continuation(text.at(from))) ||
        (to < text.size() && stdlib_detail::is_continuation(text.at(to)))) {
        panic(
            KIRX_MSG("slice の位置が文字の途中", "slice position is in the middle of a character"),
            loc);
    }
    return String{text.substr(from, to - from)};
}

// 改行（\n、\r\n）で区切った行。最後の改行の後ろは行にしない（"a\nb\n" は ["a", "b"]）。
[[nodiscard]] inline List<String> str_lines(const String& s) {
    List<String> lines;
    std::string_view text = s.view();
    while (!text.empty()) {
        const std::size_t newline = text.find('\n');
        std::string_view line = text.substr(0, newline);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        lines.push(String{line});
        if (newline == std::string_view::npos) {
            break;
        }
        text.remove_prefix(newline + 1);
    }
    return lines;
}

// UTF-8 のバイトの並び。
[[nodiscard]] inline List<std::uint8_t> str_bytes(const String& s) {
    const std::string_view text = s.view();
    std::vector<std::uint8_t> out(text.size());
    std::memcpy(out.data(), text.data(), text.size());
    return List<std::uint8_t>{std::move(out)};
}

// 終わりに 0 を付けた UTF-8 のバイトの並び（C の文字列として渡す）。
[[nodiscard]] inline List<std::uint8_t> str_c_bytes(const String& s) {
    const std::string_view text = s.view();
    if (text.size() >= std::vector<std::uint8_t>{}.max_size()) {
        panic(KIRX_MSG("文字列が長すぎて終端の 0 を追加できない",
                       "string is too long to append a null terminator"));
    }
    std::vector<std::uint8_t> out(text.size() + 1, 0);
    std::memcpy(out.data(), text.data(), text.size());
    return List<std::uint8_t>{std::move(out)};
}

// バイトの並びを UTF-8 の文字列として読む。UTF-8 として正しくなければ null。
[[nodiscard]] inline std::optional<String> bytes_utf8(const List<std::uint8_t>& bytes) {
    const std::string_view text{reinterpret_cast<const char*>(bytes.begin()), bytes.size()};
    if (!stdlib_detail::is_valid_utf8(text)) {
        return std::nullopt;
    }
    return String{text};
}

[[nodiscard]] inline bool str_is_empty(const String& s) noexcept {
    return s.empty();
}

// 10 進の整数（前に + か - を付けてもよい）。全体が整数として読めないか、int に収まらなければ
// null。前後の空白も許さない。
[[nodiscard]] inline std::optional<std::int32_t> str_parse_int(const String& s) noexcept {
    std::string_view text = s.view();
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) {
            return std::nullopt;
        }
    }
    std::int32_t value = 0;
    const char* end = text.data() + text.size();
    // from_chars は終わりの位置を受け取るので、NUL で終わっていなくてよい
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (text.empty() || ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

// 10 進の小数（`1.5`、`-2`、`1e3`）。全体が読めなければ null。
[[nodiscard]] inline std::optional<double> str_parse_float(const String& s) noexcept {
    std::string_view text = s.view();
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) {
            return std::nullopt;
        }
    }
    double value = 0;
    const char* end = text.data() + text.size();
    // from_chars は終わりの位置を受け取るので、NUL で終わっていなくてよい
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
    const auto [ptr, ec] = detail::from_chars_double(text.data(), end, value);
    if (text.empty() || ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

// 要素を sep でつなげる（`xs.join(", ")`）。
[[nodiscard]] inline String str_join(const List<String>& items, const String& sep) {
    std::string out;
    bool first = true;
    for (const String& item : items) {
        if (!first) {
            out.append(sep.view());
        }
        first = false;
        out.append(item.view());
    }
    return String{out};
}

// ---- std.string: 文字 --------------------------------------------------------------------
// 英字・数字は ASCII だけ。空白は Unicode の White_Space。

[[nodiscard]] constexpr bool char_is_digit(char32_t c) noexcept {
    return c >= U'0' && c <= U'9';
}

[[nodiscard]] constexpr bool char_is_alpha(char32_t c) noexcept {
    return (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z');
}

[[nodiscard]] constexpr bool char_is_whitespace(char32_t c) noexcept {
    return (c >= U'\t' && c <= U'\r') || c == U' ' || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
           c == 0x205F || c == 0x3000;
}

[[nodiscard]] constexpr char32_t char_to_upper(char32_t c) noexcept {
    return c >= U'a' && c <= U'z' ? c - U'a' + U'A' : c;
}

[[nodiscard]] constexpr char32_t char_to_lower(char32_t c) noexcept {
    return c >= U'A' && c <= U'Z' ? c - U'A' + U'a' : c;
}

[[nodiscard]] inline String char_to_string(char32_t c) {
    return to_string(c);
}

// ---- std.math ----------------------------------------------------------------------------

[[nodiscard]] inline double math_sqrt(double x) noexcept {
    return std::sqrt(x);
}

[[nodiscard]] inline double math_pow(double x, double y) noexcept {
    return std::pow(x, y);
}

[[nodiscard]] inline double math_exp(double x) noexcept {
    return std::exp(x);
}

[[nodiscard]] inline double math_log(double x) noexcept {
    return std::log(x);
}

[[nodiscard]] inline double math_log10(double x) noexcept {
    return std::log10(x);
}

[[nodiscard]] inline double math_sin(double x) noexcept {
    return std::sin(x);
}

[[nodiscard]] inline double math_cos(double x) noexcept {
    return std::cos(x);
}

[[nodiscard]] inline double math_tan(double x) noexcept {
    return std::tan(x);
}

[[nodiscard]] inline double math_atan2(double y, double x) noexcept {
    return std::atan2(y, x);
}

[[nodiscard]] inline double math_floor(double x) noexcept {
    return std::floor(x);
}

[[nodiscard]] inline double math_ceil(double x) noexcept {
    return std::ceil(x);
}

// 0.5 は 0 から遠い方に丸める（2.5 → 3.0、-2.5 → -3.0）。
[[nodiscard]] inline double math_round(double x) noexcept {
    return std::round(x);
}

[[nodiscard]] constexpr double math_pi() noexcept {
    return std::numbers::pi;
}

// 整数の絶対値。最小値（-2147483648 など）はオーバーフロー（int.hpp の neg と同じ扱い）。
template <Integer T>
    requires std::is_signed_v<T>
[[nodiscard]] T
math_abs(T x, const std::source_location loc = std::source_location::current()) noexcept {
    return x < 0 ? neg(x, loc) : x;
}

[[nodiscard]] inline double math_abs(double x) noexcept {
    return std::fabs(x);
}

// 小数の min / max は、どちらかが NaN ならもう一方（std::fmin / fmax）。
template <Integer T>
[[nodiscard]] constexpr T math_min(T a, T b) noexcept {
    return b < a ? b : a;
}

[[nodiscard]] inline double math_min(double a, double b) noexcept {
    return std::fmin(a, b);
}

template <Integer T>
[[nodiscard]] constexpr T math_max(T a, T b) noexcept {
    return a < b ? b : a;
}

[[nodiscard]] inline double math_max(double a, double b) noexcept {
    return std::fmax(a, b);
}

} // namespace kirx::rt
