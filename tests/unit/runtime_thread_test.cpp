// 並行・並列処理のランタイム（runtime/include/kirx/thread.hpp）と、shared class の参照カウント
// （kirx/rc.hpp）のテスト。tsan のプリセットでは ThreadSanitizer 付きで走らせる。
#include <kirx/rc.hpp>
#include <kirx/thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

using kirx::rt::Atomic;
using kirx::rt::Channel;
using kirx::rt::List;
using kirx::rt::Mutex;
using kirx::rt::ThreadScope;

namespace {

struct Shared : virtual kirx::rt::Object {
    static constexpr bool kirx_shared = true;
    int value = 0;
};

struct Plain : virtual kirx::rt::Object {
    int value = 0;
};

} // namespace

TEST_CASE("thread: shared class objects count references atomically", "[runtime][thread]") {
    const kirx::rt::Rc<Shared> shared = kirx::rt::make<Shared>();
    CHECK(shared->rc_is_shared());
    CHECK_FALSE(kirx::rt::make<Plain>()->rc_is_shared());
    kirx::rt::thread_scope<void>([&](const ThreadScope& scope) {
        for (int t = 0; t < 4; ++t) {
            scope.spawn([shared] {
                for (int i = 0; i < 1000; ++i) {
                    const kirx::rt::Rc<Shared> copy = shared;
                    static_cast<void>(copy);
                }
            });
        }
    });
    CHECK(shared->rc_count() == 1);
}

TEST_CASE("thread: Mutex / Atomic / Channel", "[runtime][thread]") {
    const Mutex<std::int64_t> total{0};
    const Atomic<std::int64_t> count{0};
    kirx::rt::thread_scope<void>([&](const ThreadScope& scope) {
        for (int t = 0; t < 4; ++t) {
            scope.spawn([&] {
                for (int i = 0; i < 250; ++i) {
                    total.update([](std::int64_t v) { return v + 2; });
                    static_cast<void>(count.fetch_add(1));
                }
            });
        }
    });
    CHECK(total.get() == 2000);
    CHECK(count.load() == 1000);
    CHECK(count.exchange(5) == 1000);
    CHECK(count.compare_exchange(5, 6));
    CHECK_FALSE(count.compare_exchange(5, 7));

    const Channel<int> channel{Channel<int>::Make{}};
    const int sum = kirx::rt::thread_scope<int>([&](const ThreadScope& scope) {
        scope.spawn([&] {
            for (int i = 1; i <= 100; ++i) {
                channel.send(i);
            }
            channel.close();
        });
        int s = 0;
        while (const std::optional<int> v = channel.receive()) {
            s += *v;
        }
        return s;
    });
    CHECK(sum == 5050);
}

TEST_CASE("thread: spawn and join return results", "[runtime][thread]") {
    const int result = kirx::rt::thread_scope<int>([](const ThreadScope& scope) {
        auto a = scope.spawn([] { return 20; });
        auto b = scope.spawn([] { return 22; });
        auto c = scope.spawn([] {});
        c.join();
        return a.join() + b.join();
    });
    CHECK(result == 42);
}

TEST_CASE("thread: parallel list methods", "[runtime][thread]") {
    std::vector<std::int64_t> items;
    for (std::int64_t i = 1; i <= 10000; ++i) {
        items.push_back(i);
    }
    const List<std::int64_t> xs{items};
    const auto doubled =
        kirx::rt::list_par_map<std::int64_t>(xs, [](std::int64_t x) { return x * 2; });
    REQUIRE(doubled.size() == xs.size());
    CHECK(*(doubled.begin() + 9999) ==
          20000); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    CHECK(kirx::rt::list_par_filter(xs, [](std::int64_t x) { return x % 3 == 0; }).size() == 3333);
    CHECK(kirx::rt::list_par_reduce(xs, std::int64_t{0}, [](std::int64_t a, std::int64_t b) {
              return a + b;
          }) == 50005000);
    const Atomic<std::int64_t> seen{0};
    kirx::rt::list_par_for_each(xs, [&](std::int64_t x) { static_cast<void>(seen.fetch_add(x)); });
    CHECK(seen.load() == 50005000);
    // 入れ子でも止まらない
    const List<std::int64_t> small{std::vector<std::int64_t>(items.begin(), items.begin() + 50)};
    const auto nested = kirx::rt::list_par_map<std::size_t>(small, [&](std::int64_t) {
        return kirx::rt::list_par_filter(small, [](std::int64_t y) { return y < 3; }).size();
    });
    CHECK(*nested.begin() == 2);
}

TEST_CASE("thread: continuations before and after completion", "[runtime][thread]") {
    kirx::rt::thread_scope<void>([](const ThreadScope& scope) {
        for (int i = 0; i < 32; ++i) {
            const auto initial = scope.spawn([i] { return i; });
            if (i % 2 == 0) {
                while (!initial.ready()) {
                    std::this_thread::yield();
                }
            }
            const auto next = initial.then([](int n) { return n + 1; });
            CHECK(next.join() == i + 1);
        }
    });
}

TEST_CASE("thread: pending await suspends until the producer publishes", "[runtime][thread]") {
    using State = kirx::rt::detail::ThreadState<int>;
    const auto producer = std::make_shared<State>();
    const auto result = std::make_shared<State>();
    const kirx::rt::ThreadHandle<int> input{producer};
    const auto task = [input]() -> kirx::rt::AsyncTask<int> {
        const int value = co_await input.suspend();
        co_return value + 2;
    };
    auto frame = task().frame;
    frame.promise().state = result;
    // Run on this thread: resume must yield before we can publish the input.
    frame.resume();
    CHECK_FALSE(result->ready());
    producer->complete([] { return 40; });
    REQUIRE(result->ready());
    CHECK(kirx::rt::ThreadHandle<int>{result}.join() == 42);
}
