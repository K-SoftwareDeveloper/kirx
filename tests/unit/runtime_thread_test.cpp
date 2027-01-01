// 並行・並列処理のランタイム（runtime/include/kirx/thread.hpp）と、shared class の参照カウント
// （kirx/rc.hpp）のテスト。tsan のプリセットでは ThreadSanitizer 付きで走らせる。
#include <kirx/rc.hpp>
#include <kirx/thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <semaphore>
#include <thread>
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

TEST_CASE("thread: finish and join can wait concurrently", "[runtime][thread]") {
    for (int iteration = 0; iteration < 100; ++iteration) {
        const ThreadScope scope{ThreadScope::Make{}};
        std::counting_semaphore<2> started{0};
        std::binary_semaphore proceed{0};
        std::atomic<bool> done{false};
        std::atomic<int> observed{0};

        // 子の起動直後から、別々のスレッドで同じスコープの終了を待つ。
        const auto finish = [&] {
            started.acquire();
            scope.finish();
            if (done.load()) {
                observed.fetch_add(1);
            }
        };
        std::thread first{finish};
        std::thread second{finish};
        const auto task = scope.spawn([&] {
            started.release(2);
            proceed.acquire();
            done.store(true);
            return 42;
        });
        proceed.release();
        const int result = task.join();
        first.join();
        second.join();

        CHECK(result == 42);
        CHECK(observed.load() == 2);
        scope.finish();
    }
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

TEST_CASE("thread: job dependencies and shutdown", "[runtime][thread]") {
    std::atomic<int> sum{0};
    std::atomic<int> observed{0};
    {
        kirx::rt::JobSystem pool{2};
        auto a = pool.submit([&] { sum.fetch_add(20); });
        auto b = pool.submit([&] { sum.fetch_add(22); });
        auto joined = pool.submit([&] { observed.store(sum.load()); }, {a, b});
        pool.wait(joined);
        CHECK(observed.load() == 42);
        for (int i = 0; i < 256; ++i) {
            pool.submit([&] { sum.fetch_add(1); }, {joined});
        }
    }
    CHECK(sum.load() == 298);
}

TEST_CASE("thread: nested jobs and arena reset", "[runtime][thread]") {
    kirx::rt::JobSystem pool{1};
    CHECK(pool.worker_arena() == nullptr);
    int total = 0;
    bool reset = false;
    pool.wait(pool.submit([&] {
        auto* arena = pool.worker_arena();
        if (!arena) { return; }
        auto* ptr = arena->allocate(32, 8);
        if (!ptr) { return; }
        pool.parallel_for(17, [&](std::size_t i) { total += static_cast<int>(i); });
        arena->deallocate(ptr, 32, 8);
    }));
    pool.wait(pool.submit([&] {
        auto* arena = pool.worker_arena();
        reset = arena && arena->used() == 0;
    }));
    CHECK(total == 136);
    CHECK(reset);
}

TEST_CASE("thread: work stealing and worker arenas", "[runtime][thread]") {
    kirx::rt::JobSystem pool{2};
    std::binary_semaphore finished{0};
    bool stolen = false;
    bool distinct = false;
    pool.wait(pool.submit([&] {
        auto* parent = pool.worker_arena();
        auto child = pool.submit([&, parent] {
            auto* local = pool.worker_arena();
            distinct = parent && local && parent != local;
            finished.release();
        });
        stolen = finished.try_acquire_for(std::chrono::seconds{5});
        pool.wait(child);
    }));
    CHECK(stolen);
    CHECK(distinct);
}

TEST_CASE("thread: concurrent submissions", "[runtime][thread]") {
    kirx::rt::JobSystem pool{4};
    std::atomic<int> total{0};
    const auto run = [&] {
        for (int i = 0; i < 32; ++i) {
            pool.parallel_for(64, [&](std::size_t) { total.fetch_add(1); });
        }
    };
    std::thread a{run};
    std::thread b{run};
    std::thread c{run};
    run();
    a.join();
    b.join();
    c.join();
    CHECK(total.load() == 8192);
}
