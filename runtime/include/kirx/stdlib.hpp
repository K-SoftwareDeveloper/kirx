// 標準ライブラリの関数（docs/spec.md §12 の std.string / std.math / std.io）。
//
// コンパイラは compiler/sema/stdlib.cpp の表に書いた名前で、ここの関数を呼ぶ。メソッドは
// 受け手が最初の引数（`s.trim()` は `str_trim(s)`）。表と名前・引数を揃えること。
//
// 型の対応: int = std::int32_t、i64 = std::int64_t、f64 = double、char = char32_t、
// string = String、T? = std::optional<T>、Result<T, string> = std::expected<T, String>。
#pragma once

#include "kirx/format.hpp"
#include "kirx/int.hpp"
#include "kirx/lang.hpp"
#include "kirx/list.hpp"
#include "kirx/panic.hpp"
#include "kirx/parse_float.hpp"
#include "kirx/string.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <expected>
#include <limits>
#include <numbers>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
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

inline String error_text(std::string_view what, const String& path, int error) {
    std::string text;
    text.append(what);
    text.append(" `");
    text.append(path.view());
    text.append("`: ");
    text.append(std::generic_category().message(error));
    return String{text};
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

// ファイルを開く（mode は fopen と同じ。ASCII だけ）。パスは UTF-8。開けなければ nullptr で、
// errno に理由がある。Windows の fopen はパスを ANSI のコードページで読むので、UTF-16 に変えて
// _wfopen で開く（ASCII でない文字を含むパスも開けるように）。
inline std::FILE* open_file(std::string_view path, const char* mode) noexcept {
#if defined(_WIN32)
    std::wstring wide;
    wide.reserve(path.size());
    for (std::size_t i = 0; i < path.size();) {
        const auto lead = static_cast<unsigned char>(path[i]);
        std::size_t n = 0;
        char32_t cp = 0;
        if (lead < 0x80U) {
            cp = lead;
        } else if ((lead & 0xE0U) == 0xC0U) {
            n = 1;
            cp = lead & 0x1FU;
        } else if ((lead & 0xF0U) == 0xE0U) {
            n = 2;
            cp = lead & 0x0FU;
        } else if ((lead & 0xF8U) == 0xF0U) {
            n = 3;
            cp = lead & 0x07U;
        } else {
            errno = EILSEQ;
            return nullptr;
        }
        if (i + n >= path.size()) { // 途中で切れている
            errno = EILSEQ;
            return nullptr;
        }
        for (std::size_t k = 1; k <= n; ++k) {
            const auto d = static_cast<unsigned char>(path[i + k]);
            if ((d & 0xC0U) != 0x80U) {
                errno = EILSEQ;
                return nullptr;
            }
            cp = (cp << 6U) | (d & 0x3FU);
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            wide.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10U)));
            wide.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FFU)));
        } else {
            wide.push_back(static_cast<wchar_t>(cp));
        }
        i += n + 1;
    }
    std::wstring wide_mode;
    for (const char* m = mode; *m != '\0'; ++m) {
        wide_mode.push_back(static_cast<wchar_t>(*m));
    }
    return _wfopen(wide.c_str(), wide_mode.c_str());
#else
    const std::string name{path};
    return std::fopen(name.c_str(), mode);
#endif
}

inline std::expected<void, String> write(const String& path, const String& text, const char* mode) {
    std::FILE* file = open_file(path.view(), mode);
    if (file == nullptr) {
        return std::unexpected(
            error_text(KIRX_MSG("ファイルを開けない", "cannot open file"), path, errno));
    }
    const std::size_t written = std::fwrite(text.view().data(), 1, text.size(), file);
    const int write_error = written == text.size() ? 0 : errno;
    if (std::fclose(file) != 0 && write_error == 0) {
        return std::unexpected(
            error_text(KIRX_MSG("ファイルに書けない", "cannot write file"), path, errno));
    }
    if (write_error != 0) {
        return std::unexpected(
            error_text(KIRX_MSG("ファイルに書けない", "cannot write file"), path, write_error));
    }
    return {};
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

// ---- std.io ------------------------------------------------------------------------------

// ファイルの中身。開けないか読めなければ Err（説明）。
[[nodiscard]] inline std::expected<String, String> io_read_file(const String& path) {
    std::FILE* file = stdlib_detail::open_file(path.view(), "rb");
    if (file == nullptr) {
        return std::unexpected(stdlib_detail::error_text(
            KIRX_MSG("ファイルを開けない", "cannot open file"), path, errno));
    }
    std::string text;
    std::array<char, 4096> buffer{};
    while (true) {
        const std::size_t n = std::fread(buffer.data(), 1, buffer.size(), file);
        text.append(buffer.data(), n);
        if (n < buffer.size()) {
            break;
        }
    }
    const bool failed = std::ferror(file) != 0;
    const int error = errno;
    std::fclose(file);
    if (failed) {
        return std::unexpected(stdlib_detail::error_text(
            KIRX_MSG("ファイルを読めない", "cannot read file"), path, error));
    }
    return String{text};
}

// text でファイルを置き換える（なければ作る）。
[[nodiscard]] inline std::expected<void, String> io_write_file(const String& path,
                                                               const String& text) {
    return stdlib_detail::write(path, text, "wb");
}

// ファイルの最後に text を足す（なければ作る）。
[[nodiscard]] inline std::expected<void, String> io_append_file(const String& path,
                                                                const String& text) {
    return stdlib_detail::write(path, text, "ab");
}

// ファイルの中身をバイトの並びとして読む。
[[nodiscard]] inline std::expected<List<std::uint8_t>, String> io_read_bytes(const String& path) {
    std::FILE* file = stdlib_detail::open_file(path.view(), "rb");
    if (file == nullptr) {
        return std::unexpected(stdlib_detail::error_text(
            KIRX_MSG("ファイルを開けない", "cannot open file"), path, errno));
    }
    std::vector<std::uint8_t> bytes;
    std::array<std::uint8_t, 4096> buffer{};
    while (true) {
        const std::size_t n = std::fread(buffer.data(), 1, buffer.size(), file);
        bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(n));
        if (n < buffer.size()) {
            break;
        }
    }
    const bool failed = std::ferror(file) != 0;
    const int error = errno;
    std::fclose(file);
    if (failed) {
        return std::unexpected(stdlib_detail::error_text(
            KIRX_MSG("ファイルを読めない", "cannot read file"), path, error));
    }
    return List<std::uint8_t>{std::move(bytes)};
}

// バイトの並びをファイルに書く（あれば上書きする）。
[[nodiscard]] inline std::expected<void, String> io_write_bytes(const String& path,
                                                                const List<std::uint8_t>& bytes) {
    return stdlib_detail::write(
        path, String{std::string_view{reinterpret_cast<const char*>(bytes.begin()), bytes.size()}},
        "wb");
}

// ファイルが開けるなら true。
[[nodiscard]] inline bool io_file_exists(const String& path) noexcept {
    std::FILE* file = stdlib_detail::open_file(path.view(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

// 標準入力から 1 行（末尾の \n、\r\n は除く）。入力が終わっていれば null。
[[nodiscard]] inline std::optional<String> io_read_line() {
    // 書いた行が読む前に見えるように
    std::fflush(stdout);
    std::string line;
    while (true) {
        const int c = std::fgetc(stdin);
        if (c == EOF) {
            if (line.empty()) {
                return std::nullopt;
            }
            break;
        }
        if (c == '\n') {
            break;
        }
        line.push_back(static_cast<char>(c));
    }
    if (line.ends_with('\r')) {
        line.pop_back();
    }
    return String{line};
}

// 標準エラー出力に改行付きで書く。
inline void io_eprintln(const String& text) noexcept {
    std::fflush(stdout);
    std::fwrite(text.view().data(), 1, text.size(), stderr);
    std::fputc('\n', stderr);
}

// ---- std.test ----------------------------------------------------------------------------
// 失敗したら panic する。`kirx test` はテストを 1 つずつ別のプロセスで走らせるので、
// 失敗したテストだけが止まる。

namespace stdlib_detail {

// assert_eq / assert_ne の失敗の説明に出す値。文字列は "" で囲み、文字は '' で囲む。
template <typename T>
void append_value(std::string& out, const T& value) {
    if constexpr (std::is_same_v<T, String>) {
        out += '"';
        detail::append(out, value);
        out += '"';
    } else if constexpr (std::is_same_v<T, char32_t>) {
        out += '\'';
        detail::append(out, value);
        out += '\'';
    } else {
        detail::append(out, value);
    }
}

template <typename T>
[[noreturn]] void compare_failed(std::string_view what, const T& left, const T& right,
                                 const std::source_location& loc) {
    std::string message{what};
    message += KIRX_MSG("\n  左: ", "\n  left: ");
    append_value(message, left);
    message += KIRX_MSG("\n  右: ", "\n  right: ");
    append_value(message, right);
    panic(message, loc);
}

} // namespace stdlib_detail

inline void test_assert(bool condition,
                        const std::source_location loc = std::source_location::current()) noexcept {
    if (!condition) {
        panic(KIRX_MSG("assert が失敗した", "assertion failed"), loc);
    }
}

template <typename T>
void test_assert_eq(const T& left, const T& right,
                    const std::source_location loc = std::source_location::current()) {
    if (!(left == right)) {
        stdlib_detail::compare_failed(
            KIRX_MSG("assert_eq が失敗した（等しくない）", "assert_eq failed (not equal)"), left,
            right, loc);
    }
}

template <typename T>
void test_assert_ne(const T& left, const T& right,
                    const std::source_location loc = std::source_location::current()) {
    if (left == right) {
        stdlib_detail::compare_failed(
            KIRX_MSG("assert_ne が失敗した（等しい）", "assert_ne failed (equal)"), left, right,
            loc);
    }
}

[[noreturn]] inline void
test_fail(const String& message,
          const std::source_location loc = std::source_location::current()) noexcept {
    panic(message.view(), loc);
}

// ---- std.time ---------------------------------------------------------------------------

// 単調な時計（戻らない）の、ある時点からの秒数。経過時間を測るのに使う。
[[nodiscard]] inline double time_monotonic() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<double>(now).count();
}

// 単調な時計の、ある時点からのミリ秒。
[[nodiscard]] inline std::int64_t time_millis() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

// seconds 秒（小数でもよい。0 以下なら待たない）待つ。
inline void time_sleep(double seconds) {
    if (seconds > 0.0) {
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    }
}

} // namespace kirx::rt
