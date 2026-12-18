cmake_minimum_required(VERSION 3.25)
find_program(CLANG_DRIVER clang)
if(NOT CLANG_DRIVER)
    return()
endif()
file(MAKE_DIRECTORY "${WORK}")
set(ENV{KIRX_LANG} "en")
set(ENV{KIRX_CXXFLAGS} "-Wall -Wextra -Werror")

function(run_kirx dir status stdout)
    execute_process(COMMAND "${KIRX}" ${ARGN} WORKING_DIRECTORY "${dir}"
        RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 90)
    if(NOT code STREQUAL status OR NOT out STREQUAL stdout)
        message(FATAL_ERROR "kirx ${ARGN}: expected status ${status} and output '${stdout}', "
                            "got ${code}, '${out}'\n${err}")
    endif()
    set(stderr "${err}" PARENT_SCOPE)
endfunction()

file(WRITE "${WORK}/foreign.hpp" [=[
#pragma once
#include <string>
#include <string_view>

#define LIMIT 100
#define VERSION "v1"
inline int add(int a, int b) { return a + b; }
inline std::string decorate(std::string_view x) { return "[" + std::string(x) + "]"; }
inline std::string borrowed(const std::string& x) { return x; }
inline short subtract(short a, short b) { return static_cast<short>(a - b); }
inline bool allowed(bool x) { return !x; }
inline void bump(int& x) { x += 2; }
inline int width(const int* x) { return *x; }
struct Token { int id; };
inline Token* token() { static Token value{17}; return &value; }
inline int token_id(const Token* p) { return p->id; }
inline int (*selected)(int) = nullptr;
inline void register_handler(int (*callback)(int)) { selected = callback; }
inline int fire(int n) { return selected(n); }
]=])
file(WRITE "${WORK}/main.kirx" [=[
import cpp "foreign.hpp";
import cpp "<cmath>";

extern cpp {
    const i32 LIMIT;
    const string VERSION;
    i32 add(i32 a, i32 b);
    string decorate(string text);
    string borrowed(const ref string text);
    i16 subtract(i16 a, i16 b);
    bool allowed(bool x);
    void bump(ref i32 value);
    i32 width(*const i32 value);
    struct Token {}
    *Token token();
    i32 token_id(*const Token handle);
    void register_handler(extern fn(i32) -> i32 callback);
    i32 fire(i32 value);
}

extern cpp "std" {
    f64 sqrt(f64 x);
}

i32 handler(i32 value) => value + 10;

void main() {
    println(LIMIT);
    println(VERSION);
    println(add(7, 8));
    println(decorate("Kirx"));
    println(borrowed("const ref"));
    println(subtract(b: 5, a: -8));
    println(allowed(false));
    i32 value = 40;
    bump(ref value);
    unsafe {
        println(width(&value));
        println(token_id(token()));
    }
    fn(f64) -> f64 root = sqrt;
    println(root(9.0));
    register_handler(handler);
    println(fire(42));
    extern fn(i32) none = null;
    println(none == null);
}
]=])
set(expected "100\nv1\n15\n[Kirx]\nconst ref\n-13\ntrue\n42\n17\n3.0\n52\ntrue\n")
run_kirx("${WORK}" 0 "${expected}" run main.kirx --release)
run_kirx("${WORK}" 0 "${expected}" run main.kirx --release --llvm)

# A native worker is not counted by Kirx thread.scope. A callback allocating
# text must not let the caller's loop collect the same arena concurrently.
file(WRITE "${WORK}/callbacks.hpp" [=[
#pragma once
#include <thread>

inline std::thread native_worker;
inline int native_result = 0;
inline void start_native(int (*callback)(int)) {
    native_worker = std::thread([callback] { native_result = callback(1500); });
}
inline int finish_native() {
    native_worker.join();
    return native_result;
}
]=])
file(WRITE "${WORK}/callbacks.kirx" [=[
import cpp "callbacks.hpp";
extern cpp { void start_native(extern fn(i32) -> i32 callback); i32 finish_native(); }
i32 loop(i32 count) {
    string label = "";
    for (int i = 0; i < count; i++) {
        label = "prefix{i}";
    }
    return label.len;
}
void main() {
    start_native(loop);
    println(loop(1000));
    println(finish_native());
}
]=])
run_kirx("${WORK}" 0 "9\n10\n" run callbacks.kirx --release --llvm)

# Passing a list to C must expose actual, contiguous element storage. Writes to
# an exclusive mutable view must not leak into a copy sharing the old buffer.
file(WRITE "${WORK}/list_data.hpp" [=[
#pragma once
#include <cstdint>
inline int sum_three(const std::uint8_t* xs) { return xs[0] + xs[1] + xs[2]; }
inline void set_middle(std::uint8_t* xs) { xs[1] = 42; }
inline void set_word(std::uint32_t* xs) { xs[1] = 100000u; }
]=])
file(WRITE "${WORK}/list_data.kirx" [=[
import cpp "list_data.hpp";

extern cpp {
    i32 sum_three(*const u8 xs);
    void set_middle(*u8 xs);
    void set_word(*u32 xs);
}

void main() {
    List<u8> xs = [1u8, 2u8, 3u8];
    List<u8> old = xs;
    List<u8> empty = [];
    unsafe {
        println(empty.as_ptr() == null);
        println(empty.as_mut_ptr() == null);
        println(sum_three(xs.as_ptr()));
        set_middle(xs.as_mut_ptr());
        println(sum_three(xs.as_ptr()));
        println(sum_three(old.as_ptr()));
    }
    println(xs[1]);
    println(old[1]);
    println(xs.pop());
    xs.push(7u8);
    println(xs[2]);
    List<u32> words = [11u32, 7u32, 31u32];
    List<u32> saved = words;
    unsafe { set_word(words.as_mut_ptr()); }
    List<u32> ordered = words.filter((u32 x) => x > 10u32).sort();
    println(ordered[2]);
    println(saved[1]);
}
]=])
set(list_expected "true\ntrue\n6\n46\n6\n42\n2\n3\n7\n100000\n7\n")
run_kirx("${WORK}" 0 "${list_expected}" run list_data.kirx --release)
run_kirx("${WORK}" 0 "${list_expected}" run list_data.kirx --release --llvm)

file(WRITE "${WORK}/panic.hpp" [=[
#pragma once
#include <stdexcept>
inline void throws_std() { throw std::runtime_error("from C++"); }
inline void throws_other() { throw 42; }
]=])
foreach(mode std other)
    file(WRITE "${WORK}/panic.kirx"
        "import cpp \"panic.hpp\";\nextern cpp { void throws_${mode}(); }\nvoid main() {\n    throws_${mode}();\n}\n")
    run_kirx("${WORK}" 101 "" run panic.kirx --release --llvm)
    if(NOT stderr MATCHES "panic: C[+][+] function .throws_${mode}. threw an exception"
       OR NOT stderr MATCHES "panic[.]kirx:4")
        message(FATAL_ERROR "Missing C++ exception and Kirx location: ${stderr}")
    endif()
    if(mode STREQUAL "std" AND NOT stderr MATCHES ": from C[+][+]")
        message(FATAL_ERROR "Missing std::exception.what(): ${stderr}")
    endif()
endforeach()

# Rely on the actual C++ ABI rather than the Kirx declaration alone.
file(WRITE "${WORK}/point.hpp" [=[
#pragma once
#include <cstdint>
struct Point { std::int32_t x; std::int32_t y; };
inline Point get_point() { return Point{17, 25}; }
inline std::int32_t weighted(Point p) { return p.x + 2 * p.y; }
]=])
file(WRITE "${WORK}/point.kirx" [=[
import cpp "point.hpp";

extern cpp {
    struct Point { i32 x; i32 y; }
    Point get_point();
    i32 weighted(Point p);
}

void main() {
    Point p = get_point();
    p.x++;
    println(p.x);
    println(weighted(p));
}
]=])
run_kirx("${WORK}" 0 "18\n68\n" run point.kirx --release)
run_kirx("${WORK}" 0 "18\n68\n" run point.kirx --release --llvm)
file(READ "${WORK}/point.hpp" point_cpp)
string(REPLACE "std::int32_t x; std::int32_t y;" "std::int32_t y; std::int32_t x;" point_mismatch "${point_cpp}")
file(WRITE "${WORK}/point.hpp" "${point_mismatch}")
run_kirx("${WORK}" 101 "" run point.kirx --release --llvm)
if(NOT stderr MATCHES "incompatible LLVM layout for ::Point")
    message(FATAL_ERROR "Expected ABI mismatch diagnostic: ${stderr}")
endif()

# C++ objects cannot be laid out or copied as if they were Kirx structs.
file(WRITE "${WORK}/unsupported.kirx" [=[
import cpp "<vector>";
extern cpp "std" { "vector<int>" struct IntVector { IntVector(); } }
void main() {
    IntVector value = IntVector();
}
]=])
run_kirx("${WORK}" 1 "" run unsupported.kirx --release --llvm)
if(NOT stderr MATCHES "extern cpp record values are not supported")
    message(FATAL_ERROR "Expected unsupported compiler diagnostic: ${stderr}")
endif()

find_program(NINJA ninja)
if(NOT NINJA)
    return()
endif()
set(app "${WORK}/project")
file(MAKE_DIRECTORY "${app}/src")
file(WRITE "${app}/kirx.toml" "[package]\nname = \"ffiapp\"\nversion = \"0.1.0\"\n")
file(WRITE "${app}/src/main.kirx" [=[
import cpp "calculate.hpp";
extern cpp { i32 calculate(i32 value); const i32 FACTOR; }
void main() { println(calculate(10) * FACTOR); }
]=])
file(WRITE "${app}/src/calculate.hpp" "#pragma once\n#define FACTOR 2\nint calculate(int);\n")
file(WRITE "${app}/src/calculate.cpp" "#include \"calculate.hpp\"\nint calculate(int value) { return value + 10; }\n")
run_kirx("${app}" 0 "40\n" run --release --llvm)
file(WRITE "${app}/src/calculate.cpp" "#include \"calculate.hpp\"\nint calculate(int value) { return value + 11; }\n")
run_kirx("${app}" 0 "42\n" run --release --llvm)
file(WRITE "${app}/src/calculate.hpp" "#pragma once\n#define FACTOR 3\nint calculate(int);\n")
run_kirx("${app}" 0 "63\n" run --release --llvm)

# A stale staging copy may be newer than Ninja's unchanged output on Windows.
if(CMAKE_HOST_WIN32)
    file(WRITE "${app}/target/llvm/release/ffiapp.exe" "stale")
    run_kirx("${app}" 0 "63\n" run --release --llvm)
endif()
