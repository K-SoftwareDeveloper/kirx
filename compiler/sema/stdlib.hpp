#pragma once

// 標準ライブラリのうち、ランタイムの C++ 関数で実装したもの（docs/spec.md §12）。
//
//   std.string  文字列・文字のメソッド（`s.trim()` など）。import しなくても使える
//   std.math    `import std.math;` して `math.sqrt(2.0)`
//   std.io      `import std.io;` して `io.read_file("a.txt")`
//   std.test    `import std.test;` して `test.assert_eq(a, b)`（`kirx test`）
//   std.time    `import std.time;` して `time.monotonic()`
//   std.thread  `import std.thread;` して `thread.scope(...)`（ジェネリックなので、この表ではなく
//               意味解析が直接扱う。sema.cpp の check_thread_scope）
//
// 1 行が 1 つの関数かメソッド。型は文字列で書き（`"f64(f64)"`、`"Result<string, string>"`）、
// 意味解析が読む。ランタイムの関数は kirx::rt の中にあり（runtime/include/kirx/stdlib.hpp）、
// メソッドなら受け手を最初の引数に受け取る。同じ名前の行が複数あれば、引数の型で選ぶ。

#include <span>
#include <string_view>

namespace kirx::sema {

// lib/std/ にソースを同梱するモジュール。その他の std.* は組み込みとして解決する。
[[nodiscard]] constexpr bool is_source_module(std::string_view name) {
    return name == "simd";
}

struct NativeFunction {
    // モジュールの名前（`std.math` なら "math"）。メソッドなら空。
    std::string_view module;
    // メソッドなら受け手の型（"string"、"char"、"List<string>"）。関数なら空。
    std::string_view receiver;
    std::string_view name;
    // `戻り値の型(引数の型, ...)`。
    std::string_view signature;
    // kirx::rt の C++ 関数の名前。
    std::string_view runtime;
};

// 表のすべての行。
[[nodiscard]] std::span<const NativeFunction> native_functions();

// `std.<name>` が標準ライブラリのモジュールなら true（string も含む。import しても何も増えない）。
[[nodiscard]] bool is_native_module(std::string_view name);

} // namespace kirx::sema
