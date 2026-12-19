// ランタイムの panic と println を、別のプロセスとして実行して確かめるためのプログラム。
// tests/unit/runtime_panic_test.cpp から起動する。
//
//   kirx_rt_probe <場面の名前>
//
// 場面の名前ごとに決まった処理をする。panic する場面では戻ってこない。

#include <kirx/runtime.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string_view>

namespace rt = kirx::rt;

namespace {

// 循環参照のリークの報告（kirx/rc.hpp）を確かめるための class。
struct LeakNode : virtual rt::Object {
    static constexpr std::string_view kirx_type_name = "LeakNode";
    rt::Rc<LeakNode> next;
};

// 最適化で演算が消えないように、値をコンパイラから隠す。
template <typename T>
T opaque(T value) {
    volatile T v = value;
    return v;
}

int run(std::string_view scenario) {
    if (scenario == "allocator-failure") {
        struct Exhausted final : rt::MemoryResource {
            void* allocate(std::size_t, std::size_t) noexcept override { return nullptr; }
            void deallocate(void*, std::size_t, std::size_t) noexcept override {}
        };
        rt::Allocators::register_resource(1, std::make_shared<Exhausted>());
        rt::List<int> values;
        values.set_allocator(1, 64);
        rt::Allocators::unregister_resource(1);
        values.push(1);
        return 1;
    }
    if (scenario == "println") {
        rt::println(std::string_view{"hello"});
        rt::println(std::string_view{"a\0b", 3});
        rt::println(std::int8_t{-128});
        rt::println(std::uint8_t{255});
        rt::println(std::numeric_limits<std::int64_t>::min());
        rt::println(std::numeric_limits<std::uint64_t>::max());
        rt::println(std::string_view{"日本語"});
        return 0;
    }
    if (scenario == "leak") {
        // 2 つのオブジェクトが互いを指す（循環参照）。1 つは解放される
        const rt::Rc<LeakNode> a = rt::make<LeakNode>();
        const rt::Rc<LeakNode> b = rt::make<LeakNode>();
        a->next = b;
        b->next = a;
        const rt::Rc<LeakNode> c = rt::make<LeakNode>();
        return 0;
    }
    if (scenario == "no-leak") {
        const rt::Rc<LeakNode> a = rt::make<LeakNode>();
        a->next = rt::make<LeakNode>();
        return 0;
    }
    if (scenario == "leak-panic") {
        const rt::Rc<LeakNode> a = rt::make<LeakNode>();
        a->next = a;
        rt::panic("test message");
    }
    if (scenario == "panic") {
        rt::println(std::string_view{"before"});
        rt::panic("test message");
    }
    if (scenario == "unreachable") {
        rt::unreachable();
    }
    if (scenario == "add-overflow") {
        rt::println(std::string_view{"before"});
        static_cast<void>(rt::add(opaque(std::numeric_limits<std::int32_t>::max()), 1));
    }
    if (scenario == "sub-overflow-u8") {
        static_cast<void>(rt::sub(opaque(std::uint8_t{0}), std::uint8_t{1}));
    }
    if (scenario == "mul-overflow-i8") {
        static_cast<void>(rt::mul(opaque(std::int8_t{64}), std::int8_t{2}));
    }
    if (scenario == "str-slice-range") {
        static_cast<void>(rt::str_slice(rt::String{"abc"}, 1, opaque(4)));
    }
    if (scenario == "str-slice-boundary") {
        static_cast<void>(rt::str_slice(rt::String{"あ"}, 0, opaque(1)));
    }
    if (scenario == "str-repeat-negative") {
        static_cast<void>(rt::str_repeat(rt::String{"a"}, opaque(-1)));
    }
    if (scenario == "math-abs-overflow") {
        static_cast<void>(rt::math_abs(opaque(std::numeric_limits<std::int32_t>::min())));
    }
    if (scenario == "neg-overflow") {
        static_cast<void>(rt::neg(opaque(std::numeric_limits<std::int64_t>::min())));
    }
    if (scenario == "result-unwrap-err") {
        const std::expected<int, int> r{std::unexpect, 1};
        static_cast<void>(rt::unwrap(r));
    }
    if (scenario == "result-unwrap-err-void") {
        const std::expected<void, int> r{std::unexpect, 1};
        rt::unwrap(r);
    }
    if (scenario == "result-unwrap-err-on-ok") {
        const std::expected<int, int> r{1};
        static_cast<void>(rt::unwrap_err(r));
    }
    if (scenario == "result-expect") {
        const std::expected<int, int> r{std::unexpect, 1};
        static_cast<void>(rt::expect(r, rt::String::literal("設定が読めない")));
    }
    if (scenario == "optional-unwrap") {
        const std::optional<int> o;
        static_cast<void>(rt::unwrap(o));
    }
    if (scenario == "optional-expect") {
        const std::optional<int> o;
        static_cast<void>(rt::expect(o, rt::String::literal("値がない")));
    }
    if (scenario == "div-zero") {
        static_cast<void>(rt::div(opaque(1), 0));
    }
    if (scenario == "rem-zero") {
        static_cast<void>(rt::rem(opaque(1U), 0U));
    }
    if (scenario == "div-overflow") {
        static_cast<void>(rt::div(opaque(std::numeric_limits<std::int32_t>::min()), -1));
    }
    if (scenario == "shl-too-far") {
        static_cast<void>(rt::shl(opaque(1), 32));
    }
    if (scenario == "shr-negative") {
        static_cast<void>(rt::shr(opaque(1), -1));
    }
    if (scenario == "inc-overflow") {
        std::uint8_t x = opaque(std::uint8_t{255});
        static_cast<void>(rt::post_inc(x));
    }
    if (scenario == "convert-narrowing") {
        static_cast<void>(rt::convert<std::uint8_t>(opaque(300)));
    }
    if (scenario == "convert-nan") {
        static_cast<void>(
            rt::convert<std::int32_t>(opaque(std::numeric_limits<double>::quiet_NaN())));
    }
    if (scenario == "convert-char") {
        static_cast<void>(rt::convert<char32_t>(opaque(0xD800)));
    }
    if (scenario == "list-index") {
        const rt::List<int> xs{1, 2, 3};
        static_cast<void>(xs.get(opaque(3)));
    }
    if (scenario == "list-negative-index") {
        rt::List<int> xs{1, 2, 3};
        xs.at_mut(opaque(-1)) = 0;
    }
    if (scenario == "list-pop-empty") {
        rt::List<int> xs;
        static_cast<void>(xs.pop());
    }
    if (scenario == "map-missing-key") {
        const rt::Map<int, int> m{{1, 10}};
        static_cast<void>(m.get(opaque(2)));
    }
    if (scenario == "map-missing-key-mut") {
        rt::Map<int, int> m;
        m.at_mut(opaque(2)) = 1;
    }
    std::fputs("unknown scenario\n", stderr);
    return 2;
}

} // namespace

// leak の場面はわざと循環参照を残す。ASan のビルドで LeakSanitizer にリークとして止められない
// ようにする（ASAN_OPTIONS の detect_leaks より優先される）。サニタイザなしのビルドでは使われない。
extern "C" int
__lsan_is_turned_off() { // NOLINT(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
    return 1;
}

int main(int argc, char** argv) { // NOLINT(misc-const-correctness)
    const std::span args{argv, static_cast<std::size_t>(argc)};
    if (args.size() != 2) {
        std::fputs("usage: kirx_rt_probe <scenario>\n", stderr);
        return 2;
    }
    return run(args.back());
}
