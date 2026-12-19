// ランタイムの panic と println。tests/runtime/probe.cpp を別のプロセスとして起動し、
// 終了コードと出力を確かめる。

#include <catch2/catch_test_macros.hpp>
#include <reproc++/drain.hpp>
#include <reproc++/reproc.hpp>

#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifndef KIRX_RT_PROBE_PATH
#error "KIRX_RT_PROBE_PATH must be defined"
#endif

using namespace std::string_literals;

namespace {

struct ProbeResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

ProbeResult run_probe(const std::string& scenario) {
    reproc::process process;
    reproc::options options;
    options.redirect.in.type = reproc::redirect::discard;
    options.redirect.out.type = reproc::redirect::pipe;
    options.redirect.err.type = reproc::redirect::pipe;
    // KIRX_PANIC=abort が環境に残っていても、終了コードで確かめられるようにする
    options.env.behavior = reproc::env::extend;
    options.env.extra = reproc::env{std::vector<std::pair<std::string, std::string>>{
        {"KIRX_PANIC", ""},
        {"KIRX_LEAK_CHECK", ""},
    }};

    const std::vector<std::string> args{KIRX_RT_PROBE_PATH, scenario};
    REQUIRE_FALSE(process.start(args, options));

    ProbeResult result;
    REQUIRE_FALSE(
        reproc::drain(process, reproc::sink::string{result.out}, reproc::sink::string{result.err}));
    const auto [status, ec] = process.wait(reproc::infinite);
    REQUIRE_FALSE(ec);
    result.exit_code = status;
    return result;
}

bool contains(const std::string& text, const std::string& part) {
    return text.contains(part);
}

// scenario が panic して、message を出すことを確かめる。
void check_panics(const std::string& scenario, const std::string& message) {
    INFO(scenario);
    const ProbeResult r = run_probe(scenario);
    INFO(r.err);
    CHECK(r.exit_code == 101);
    CHECK(contains(r.err, "panic: " + message + "\n"));
    // 位置（ファイル名と行番号）が出る
    CHECK(contains(r.err, "  --> "));
    CHECK(contains(r.err, "probe.cpp:"));
}

} // namespace

TEST_CASE("runtime println writes integers and strings", "[runtime]") {
    const ProbeResult r = run_probe("println");
    CHECK(r.exit_code == 0);
    CHECK(r.err.empty());
    CHECK(r.out == "hello\na\0b\n-128\n255\n-9223372036854775808\n"
                   "18446744073709551615\n日本語\n"s);
}

TEST_CASE("runtime panic flushes stdout and exits with 101", "[runtime]") {
    const ProbeResult r = run_probe("panic");
    CHECK(r.exit_code == 101);
    CHECK(r.out == "before\n");
    CHECK(contains(r.err, "panic: test message\n"));
    CHECK(contains(r.err, "probe.cpp:"));
}

TEST_CASE("runtime unreachable panics", "[runtime]") {
    check_panics("unreachable", "到達しないはずのコードに到達した（kirx のバグ）");
}

TEST_CASE("runtime integer overflow panics when checks are on", "[runtime]") {
    // probe.cpp は NDEBUG なしでビルドするので検出する設定
    check_panics("add-overflow", "整数の加算でオーバーフローした");
    check_panics("sub-overflow-u8", "整数の減算でオーバーフローした");
    check_panics("mul-overflow-i8", "整数の乗算でオーバーフローした");
    check_panics("neg-overflow", "整数の符号反転でオーバーフローした");
    check_panics("div-overflow", "整数の除算でオーバーフローした");
    check_panics("inc-overflow", "整数の加算でオーバーフローした");
    check_panics("shl-too-far", "シフト量が範囲外（0 以上、型のビット数未満）");
    check_panics("shr-negative", "シフト量が範囲外（0 以上、型のビット数未満）");
}

TEST_CASE("runtime conversions panic when the value does not fit", "[runtime]") {
    check_panics("convert-narrowing", "整数の型変換で値が変換先の型に収まらない");
    check_panics("convert-nan", "浮動小数を整数に変換できない（NaN か、変換先の型の範囲外）");
    check_panics("convert-char", "char に変換できない値（Unicode のスカラ値ではない）");
}

TEST_CASE("runtime list access panics when out of range", "[runtime]") {
    check_panics("list-index", "リストの添字が範囲外");
    check_panics("list-negative-index", "リストの添字が負の数");
    check_panics("list-pop-empty", "空のリストから pop しようとした");
}

TEST_CASE("runtime map access panics when the key is missing", "[runtime]") {
    check_panics("map-missing-key", "辞書にキーがない");
    check_panics("map-missing-key-mut", "辞書にキーがない");
}

TEST_CASE("runtime standard library panics on invalid arguments", "[runtime]") {
    check_panics("str-slice-range", "slice の範囲が文字列の外");
    check_panics("str-slice-boundary", "slice の位置が文字の途中");
    check_panics("str-repeat-negative", "repeat の回数が負");
    check_panics("math-abs-overflow", "整数の符号反転でオーバーフローした");
}

#ifndef NDEBUG
TEST_CASE("runtime reports cyclic reference leaks at exit in debug builds", "[runtime]") {
    const ProbeResult leak = run_probe("leak");
    INFO(leak.err);
    CHECK(leak.exit_code == 0);
    CHECK(contains(leak.err, "解放されていないオブジェクトが 2 個ある"));
    CHECK(contains(leak.err, "  LeakNode: 2 個\n"));

    const ProbeResult none = run_probe("no-leak");
    CHECK(none.exit_code == 0);
    CHECK(none.err.empty());

    // panic で終わるときは報告しない
    const ProbeResult panicked = run_probe("leak-panic");
    CHECK(panicked.exit_code == 101);
    CHECK_FALSE(contains(panicked.err, "解放されていない"));
}
#endif

TEST_CASE("runtime division by zero panics", "[runtime]") {
    check_panics("div-zero", "0 で割った");
    check_panics("rem-zero", "0 で割った余りを求めた");
}

TEST_CASE("runtime overflow panic keeps earlier output", "[runtime]") {
    const ProbeResult r = run_probe("add-overflow");
    CHECK(r.out == "before\n");
}

TEST_CASE("runtime unwrap panics on Err and null", "[runtime]") {
    check_panics("result-unwrap-err", "Err の値に unwrap() を呼んだ");
    check_panics("result-unwrap-err-void", "Err の値に unwrap() を呼んだ");
    check_panics("result-unwrap-err-on-ok", "Ok の値に unwrap_err() を呼んだ");
    check_panics("result-expect", "設定が読めない");
    check_panics("optional-unwrap", "null の値に unwrap() を呼んだ");
    check_panics("optional-expect", "値がない");
}

TEST_CASE("List reports an exhausted custom allocator", "[runtime][allocator]") {
    const ProbeResult r = run_probe("allocator-failure");
    CHECK(r.exit_code == 101);
    CHECK(contains(r.err, "panic: リストのメモリ確保に失敗した"));
}
