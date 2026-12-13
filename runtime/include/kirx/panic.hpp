// panic: 回復できないエラーでプログラムを止める（docs/spec.md §13、docs/tech-stack.md §3）。
//
//   panic: 整数の加算でオーバーフローした
//     --> main.kirx:3
//
// 標準出力に溜まっている分を先に書き出してから、標準エラー出力にメッセージと位置を出し、
// 終了コード 101 で終了する。位置は呼び出し元の std::source_location から取る。生成コードは
// `#line` で .kirx の行を指しているので、.kirx のファイル名と行番号になる（列は C++ 側の列に
// なってしまうので出さない）。
//
// 環境変数 KIRX_PANIC=abort のときは、終了の代わりに std::abort() する（デバッガで止めたい
// ときやコアダンプが欲しいとき用）。普段は abort しない。abort すると、テストで panic を
// 確かめるたびにコアダンプやクラッシュの通知が出てしまうため。
#pragma once

#include "kirx/lang.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <source_location>
#include <string_view>

namespace kirx::rt {

// panic で終了するときの終了コード。
inline constexpr int kPanicExitCode = 101;

namespace detail {

inline void write_stderr(std::string_view text) noexcept {
    std::fwrite(text.data(), 1, text.size(), stderr);
}

} // namespace detail

// message を表示してプログラムを止める。戻ってこない。
[[noreturn]] inline void
panic_at(std::string_view message, std::string_view path, std::uint_least32_t number) noexcept {
    std::fflush(stdout);

    detail::write_stderr("panic: ");
    detail::write_stderr(message);
    detail::write_stderr("\n  --> ");
    detail::write_stderr(path);
    detail::write_stderr(":");
    std::array<char, 16> line{};
    const char* const end =
        std::to_chars(line.data(), line.data() + line.size(), number).ptr;
    detail::write_stderr(
        std::string_view{line.data(), static_cast<std::size_t>(end - line.data())});
    detail::write_stderr("\n");
    std::fflush(stderr);

    const char* mode = std::getenv("KIRX_PANIC"); // NOLINT(concurrency-mt-unsafe)
    if (mode != nullptr && std::string_view{mode} == "abort") {
        std::abort();
    }
    std::_Exit(kPanicExitCode);
}

[[noreturn]] inline void
panic(std::string_view message,
      const std::source_location location = std::source_location::current()) noexcept {
    panic_at(message, location.file_name(), location.line());
}

// 到達しないはずの場所（意味解析で到達しないと確かめた、関数の終わりなど）に置く。
// 到達したら kirx のバグ。
[[noreturn]] inline void
unreachable(const std::source_location location = std::source_location::current()) noexcept {
    panic(KIRX_MSG("到達しないはずのコードに到達した（kirx のバグ）",
                   "reached code that should be unreachable (a kirx bug)"),
          location);
}

} // namespace kirx::rt
