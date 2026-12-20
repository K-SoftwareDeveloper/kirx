// ランタイムのリスト kirx::rt::List のテスト。範囲外の panic は runtime_panic_test.cpp
// で確かめる。
#include "kirx/list.hpp"
#include "kirx/stdlib.hpp"
#include "kirx/view.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using kirx::rt::List;
using kirx::rt::String;

namespace {

std::vector<int> items(const List<int>& list) {
    return {list.begin(), list.end()};
}

} // namespace

TEST_CASE("リストの要素を読み書きする", "[runtime][list]") {
    List<int> xs{1, 2, 3};
    CHECK(xs.size() == 3);
    CHECK(xs.get(0) == 1);
    CHECK(xs.get(std::uint8_t{2}) == 3);
    xs.at_mut(1) = 20;
    xs.push(4);
    CHECK(items(xs) == std::vector{1, 20, 3, 4});
    CHECK(xs.pop() == 4);
    CHECK(xs.contains(20));
    CHECK_FALSE(xs.contains(2));
    xs.clear();
    CHECK(xs.empty());
    CHECK(kirx::rt::len(xs) == 0);
    xs.push(7);
    CHECK(items(xs) == std::vector{7});
}

TEST_CASE("リストのコピーは書き換えるまでバッファを共有する", "[runtime][list]") {
    const List<int> a{1, 2, 3};
    List<int> b = a;
    CHECK(b.shares_buffer_with(a));
    b.at_mut(0) = 100;
    CHECK_FALSE(b.shares_buffer_with(a));
    CHECK(items(a) == std::vector{1, 2, 3});
    CHECK(items(b) == std::vector{100, 2, 3});

    List<int> c = a;
    c.push(4);
    CHECK(items(a) == std::vector{1, 2, 3});
    CHECK(items(c) == std::vector{1, 2, 3, 4});

    // 共有していなければ複製しない
    const int* before = c.begin();
    c.at_mut(0) = 0;
    CHECK(c.begin() == before);
}

TEST_CASE("リストのリスト", "[runtime][list]") {
    List<List<int>> xss{{1}, {2, 3}};
    const List<List<int>> copy = xss;
    xss.at_mut(1).push(4);
    CHECK(items(xss.get(1)) == std::vector{2, 3, 4});
    CHECK(items(copy.get(1)) == std::vector{2, 3});
}

TEST_CASE("文字列を区切る", "[runtime][list][string]") {
    const List<String> parts =
        kirx::rt::split(String{std::string_view{"a,,b,"}}, String{std::string_view{","}});
    REQUIRE(parts.size() == 4);
    CHECK(parts.get(0).view() == "a");
    CHECK(parts.get(1).view().empty());
    CHECK(parts.get(2).view() == "b");
    CHECK(parts.get(3).view().empty());
    CHECK(kirx::rt::contains(String{std::string_view{"hello"}}, String{std::string_view{"ell"}}));
}

TEST_CASE("文字列の文字のリスト", "[runtime][list][string]") {
    const List<char32_t> cs = kirx::rt::chars(String{std::string_view{"aé字😀"}});
    REQUIRE(cs.size() == 4);
    CHECK(cs.get(0) == U'a');
    CHECK(cs.get(1) == U'é');
    CHECK(cs.get(2) == U'字');
    CHECK(cs.get(3) == U'😀');
    CHECK(kirx::rt::chars(String{}).size() == 0);
}

TEST_CASE("コピーできない要素のリスト", "[runtime][list]") {
    struct Owned {
        int value = 0;
        Owned() = default;

        explicit Owned(int v) : value(v) {}

        Owned(const Owned&) = delete;
        Owned& operator=(const Owned&) = delete;
        Owned(Owned&&) noexcept = default;
        Owned& operator=(Owned&&) noexcept = default;
        ~Owned() = default;
    };

    Owned first{1};
    List<Owned> list{kirx::rt::from_values, std::move(first), Owned{2}};
    list.push(Owned{3});
    CHECK(list.size() == 3);
    CHECK(list.get(1).value == 2);
    list.at_mut(0) = Owned{4};
    CHECK(list.pop().value == 3);
    CHECK(list.get(0).value == 4);
    const List<Owned> empty{kirx::rt::from_values};
    CHECK(empty.empty());
}

namespace {

struct TrackingResource final : kirx::rt::MemoryResource {
    std::unordered_map<void*, std::pair<std::size_t, std::size_t>> live;
    bool fail = false;
    bool matched = true;
    int allocations = 0;

    void* allocate(std::size_t bytes, std::size_t alignment) noexcept override {
        if (fail) {
            return nullptr;
        }
        void* p = kirx::rt::Allocator{}.allocate(bytes, alignment);
        if (p) {
            ++allocations;
            live.emplace(p, std::pair{bytes, alignment});
        }
        return p;
    }

    void deallocate(void* ptr, std::size_t bytes, std::size_t alignment) noexcept override {
        auto it = live.find(ptr);
        if (it == live.end() || it->second != std::pair{bytes, alignment}) {
            matched = false;
            return;
        }
        live.erase(it);
        kirx::rt::Allocator{}.deallocate(ptr, bytes, alignment);
    }
};

} // namespace

TEST_CASE("Allocator: failed growth preserves the original allocation", "[runtime][allocator]") {
    auto resource = std::make_shared<TrackingResource>();
    kirx::rt::Allocator owner{resource};
    CHECK(owner.allocate(0, 32) == nullptr);
    CHECK(owner.allocate(8, 3) == nullptr);
    auto* ptr = static_cast<unsigned char*>(owner.allocate(8, 32));
    REQUIRE(ptr != nullptr);
    *ptr = 73;
    resource->fail = true;
    CHECK(owner.reallocate(ptr, 8, 16, 32) == nullptr);
    REQUIRE(resource->live.contains(ptr));
    resource->fail = false;
    auto* next = static_cast<unsigned char*>(owner.reallocate(ptr, 8, 16, 32));
    REQUIRE(next != nullptr);
    CHECK(*next == 73);
    CHECK(owner.reallocate(next, 16, 0, 32) == nullptr);
    CHECK(resource->live.empty());
    CHECK(resource->matched);
}

TEST_CASE("List and aligned buffers retain their allocator across COW", "[runtime][allocator]") {
    using kirx::rt::Allocators;
    auto first = std::make_shared<TrackingResource>();
    auto second = std::make_shared<TrackingResource>();
    CHECK_FALSE(Allocators::register_resource(0, first));
    REQUIRE(Allocators::register_resource(17, first));
    CHECK_FALSE(Allocators::register_resource(17, second));
    {
        List<int> values;
        REQUIRE(values.set_allocator(17, 64));
        for (int i = 0; i < 100; ++i) {
            values.push(i);
        }
        CHECK(reinterpret_cast<std::uintptr_t>(values.as_ptr()) % 64 == 0);
        auto aligned = kirx::rt::memory_aligned_buffer(1024, 256, 17);
        REQUIRE(aligned.has_value());
        CHECK(reinterpret_cast<std::uintptr_t>(aligned->as_ptr()) % 256 == 0);
        CHECK(aligned->get(1023) == 0);
        Allocators::unregister_resource(17);
        REQUIRE(Allocators::register_resource(17, second));
        auto copy = values;
        copy.at_mut(2) = 99;
        CHECK(values.get(2) == 2);
        CHECK(reinterpret_cast<std::uintptr_t>(copy.as_ptr()) % 64 == 0);
        auto other = *aligned;
        other.at_mut(0) = 1;
        CHECK(reinterpret_cast<std::uintptr_t>(other.as_ptr()) % 256 == 0);
        CHECK(first->live.size() == 4);
        CHECK(second->live.empty());
        values.clear();
        values.push(1);
        CHECK(first->live.size() == 4);
        values.clear();
        REQUIRE(values.set_allocator(17, 32));
        values.push(1);
        CHECK(second->live.size() == 1);
        Allocators::unregister_resource(17);
    }
    CHECK(first->matched);
    CHECK(second->matched);
    CHECK(first->live.empty());
    CHECK(second->live.empty());
}

TEST_CASE("Arena blocks reset while COW storage survives and reuses aligned addresses",
          "[runtime][arena]") {
    namespace rt = kirx::rt;
    std::int32_t expired = 0;
    const bool ok = rt::memory_with_arena(512, [&](std::int32_t id) {
        expired = id;
        auto a = rt::memory_aligned_buffer(1, 1, id).value();
        auto b = rt::memory_aligned_buffer(256, 256, id).value();
        const auto address = reinterpret_cast<std::uintptr_t>(b.as_ptr());
        CHECK(address % 256 == 0);
        CHECK(rt::memory_arena_used(id) == 512);
        auto alias = b;
        a.clear();
        b.clear();
        CHECK_FALSE(rt::memory_reset_arena(id));
        CHECK(alias.get(0) == 0);
        alias.clear();
        CHECK(rt::memory_reset_arena(id));
        CHECK(rt::memory_arena_used(id) == 0);
        auto next = rt::memory_aligned_buffer(512, 256, id).value();
        CHECK(reinterpret_cast<std::uintptr_t>(next.as_ptr()) + 256 == address);
    });
    REQUIRE(ok);
    CHECK_FALSE(rt::memory_reset_arena(expired));
    CHECK_FALSE(rt::memory_arena_used(expired).has_value());
    CHECK_FALSE(rt::memory_aligned_buffer(1, 1, expired).has_value());
    const bool renewed = rt::memory_with_arena(16, [&](std::int32_t id) {
        CHECK(id != expired);
        CHECK_FALSE(rt::memory_reset_arena(expired));
        bool visible = false;
        std::thread worker([&] {
            visible = rt::memory_reset_arena(id) || rt::memory_arena_used(id).has_value() ||
                      rt::memory_aligned_buffer(1, 1, id).has_value();
        });
        worker.join();
        CHECK_FALSE(visible);
    });
    CHECK(renewed);
}

TEST_CASE("Arena validates capacity and nests without affecting the outer frame",
          "[runtime][arena]") {
    namespace rt = kirx::rt;
    CHECK_FALSE(rt::memory_with_arena(0, [](int) { FAIL("invalid capacity"); }));
    CHECK_FALSE(rt::memory_with_arena(-1, [](int) { FAIL("invalid capacity"); }));
    CHECK_FALSE(rt::memory_reset_arena(0));
    const bool ok = rt::memory_with_arena(16, [](std::int32_t outer) {
        auto arena = rt::detail::ArenaScope::find(outer);
        auto* p = arena->allocate(8, 8);
        REQUIRE(p != nullptr);
        CHECK(arena->allocate(9, 1) == nullptr);
        CHECK(arena->allocate(1, 3) == nullptr);
        CHECK(arena->allocate(1, 16) == nullptr);
        CHECK(arena->used() == 8);
        const bool inner_ok = rt::memory_with_arena(16, [&](std::int32_t inner) {
            CHECK(inner != outer);
            CHECK(rt::memory_reset_arena(inner));
            CHECK_FALSE(rt::memory_reset_arena(outer));
        });
        REQUIRE(inner_ok);
        arena->deallocate(p, 8, 8);
        CHECK(rt::memory_reset_arena(outer));
    });
    CHECK(ok);
}

TEST_CASE("List.reserve preallocates pool slots without mutating COW aliases", "[runtime][list]") {
    List<int> values{1, 2};
    auto alias = values;
    CHECK_FALSE(values.reserve(-1));
    CHECK(values.shares_buffer_with(alias));
    REQUIRE(values.reserve(64));
    CHECK_FALSE(values.shares_buffer_with(alias));
    const auto* before = values.as_ptr();
    for (int i = 2; i < 64; ++i) {
        values.push(i);
    }
    CHECK(values.as_ptr() == before);
    CHECK(values.size() == 64);
    CHECK(items(alias) == std::vector{1, 2});
}

TEST_CASE("Views do not copy elements and Span defers COW until a write", "[runtime][views]") {
    namespace rt = kirx::rt;

    struct Item {
        int* copies = nullptr;
        Item() = default;

        Item(const Item& src) : copies(src.copies) {
            if (copies) {
                ++*copies;
            }
        }

        Item(Item&&) = default;
        Item& operator=(const Item&) = default;
        Item& operator=(Item&&) = default;
    };

    int copies = 0;
    rt::Array<Item, 3> array;
    array.at_mut(1).copies = &copies;
    rt::with_slice(array, 1, 2, [&](auto s) { CHECK(&s.get(0) == &array.get(1)); });
    rt::with_span(array, 1, 2, [&](auto s) { CHECK(&s.at_mut(0) == &array.get(1)); });
    List<Item> xs;
    xs.push(Item{});
    xs.at_mut(0).copies = &copies;
    const auto alias = xs;
    rt::with_slice(xs, 0, 1, [&](auto s) { CHECK(&s.get(0) == &xs.get(0)); });
    rt::with_span(xs, 0, 1, [&](auto s) {
        CHECK(&s.get(0) == &alias.get(0));
        CHECK(copies == 0);
        s.at_mut(0).copies = nullptr;
        CHECK(copies == 1);
        CHECK(xs.get(0).copies == nullptr);
        CHECK(alias.get(0).copies == &copies);
    });
}

TEST_CASE("Views survive list reallocation without retaining stale element pointers",
          "[runtime][views]") {
    namespace rt = kirx::rt;
    List<int> xs{10, 20, 30};
    rt::with_slice(xs, 1, 2, [&](auto snapshot) {
        rt::with_span(xs, 1, 2, [&](auto span) {
            xs.reserve(1024);
            span.at_mut(1) = 40;
            CHECK(xs.get(2) == 40);
            CHECK(snapshot.get(1) == 30);
        });
        xs.clear();
        CHECK(snapshot.get(0) == 20);
    });
    const auto invalid = [](auto) { FAIL("invalid range invoked callback"); };
    CHECK_FALSE(rt::with_span(xs, 0, -1, invalid));
    CHECK_FALSE(rt::with_slice(xs, 1, 0, invalid));
}

TEST_CASE("List.clear_keep_capacity reuses storage and isolates shared lists", "[runtime][list]") {
    using kirx::rt::Allocators;
    auto resource = std::make_shared<TrackingResource>();
    REQUIRE(Allocators::register_resource(193, resource));
    List<int> xs;
    REQUIRE(xs.set_allocator(193, 64));
    Allocators::unregister_resource(193);
    REQUIRE(xs.reserve(64));
    const auto cap = xs.capacity();
    REQUIRE(cap >= 64);
    const auto fill = [&] {
        const auto before = resource->allocations;
        for (int i = 0; i < cap; ++i) {
            xs.push(i);
        }
        CHECK(resource->allocations == before);
    };
    fill();
    const auto* base = xs.as_ptr();
    xs.clear_keep_capacity();
    CHECK(xs.empty());
    CHECK(xs.capacity() == cap);
    CHECK(resource->allocations == 1);
    fill();
    CHECK(xs.as_ptr() == base);
    auto saved = xs;
    xs.clear_keep_capacity();
    CHECK(resource->allocations == 2);
    CHECK(xs.capacity() >= cap);
    CHECK(saved.as_ptr() == base);
    CHECK(saved.get(cap - 1) == cap - 1);
    fill();
    xs.at_mut(0) = -1;
    CHECK(saved.get(0) == 0);
    xs.clear();
    CHECK(xs.capacity() == 0);
    CHECK(resource->live.size() == 1);
    auto detached = saved;
    REQUIRE(detached.reserve(cap + 1));
    CHECK(resource->allocations == 3);
    CHECK(detached.get(0) == 0);
    detached.clear();
    saved.clear();
    CHECK(resource->live.empty());
    CHECK(resource->matched);
}

TEST_CASE("List.reserve preserves spare capacity when detaching", "[runtime][list]") {
    List<int> xs{1};
    REQUIRE(xs.reserve(64));
    const auto alias = xs;
    REQUIRE(xs.reserve(2));
    CHECK(xs.capacity() >= alias.capacity());
    CHECK_FALSE(xs.shares_buffer_with(alias));
}
