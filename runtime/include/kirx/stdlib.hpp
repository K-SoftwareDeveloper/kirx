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
#include "kirx/text_math.hpp"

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

[[nodiscard]] inline std::optional<List<std::uint8_t>>
memory_aligned_buffer(std::int32_t bytes, std::int32_t alignment, std::int32_t allocator_id) {
    return List<std::uint8_t>::aligned_buffer(bytes, alignment, allocator_id);
}

namespace stdlib_detail {

inline String error_text(std::string_view what, const String& path, int error) {
    std::string text;
    text.append(what);
    text.append(" `");
    text.append(path.view());
    text.append("`: ");
    text.append(std::generic_category().message(error));
    return String{text};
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
    ListVector<std::uint8_t> bytes;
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
std::string comparison_message(std::string_view what, const T& left, const T& right) {
    std::string message{what};
    message += KIRX_MSG("\n  左: ", "\n  left: ");
    append_value(message, left);
    message += KIRX_MSG("\n  右: ", "\n  right: ");
    append_value(message, right);
    return message;
}

template <typename T>
[[noreturn]] void compare_failed(std::string_view what, const T& left, const T& right,
                                 const std::source_location& loc) {
    panic(comparison_message(what, left, right), loc);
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
