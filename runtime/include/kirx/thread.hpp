// 並行・並列処理（docs/spec.md §14）。
//
//   Mutex<T>         排他制御した値。get / set / update(f)（f は値を受け取って新しい値を返す）
//   Atomic<T>        アトミックな整数・bool。load / store / fetch_add / fetch_sub / exchange /
//                    compare_exchange
//   Channel<T>       スレッドどうしの受け渡しの通り道（上限なし）。send / receive / close
//   ThreadScope      `thread.scope(f)` の中のスコープ。spawn(f) でスレッドを起動する。スコープを
//                    抜けるときに、中で起動したスレッドがすべて終わるのを待つ（構造化並行性）
//   ThreadHandle<T>  spawn で起動したスレッド。join() で終わるのを待って結果を受け取る
//   list_par_*       リストの並列版のメソッド（スレッドプールで動かす）
//
// Mutex・Atomic・Channel・ThreadScope・ThreadHandle は、中身を共有するハンドル（コピーすると
// 同じものを指す）。中身の参照カウントは std::shared_ptr（アトミック）。
//
// 別のスレッドで panic すると、プログラム全体が終わる（kirx/panic.hpp）。
//
// ランタイムは例外を使わない（-fno-exceptions でコンパイルできる。スレッドを作れないなど、
// 標準ライブラリが例外を投げる場面では std::abort する）。
#pragma once

#include "kirx/job_system.hpp"
#include "kirx/lang.hpp"
#include "kirx/list.hpp"
#include "kirx/panic.hpp"

#include <algorithm>
#include <atomic>
#include <concepts>
#include <condition_variable>
#include <coroutine>
#include <cstdlib>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace kirx::rt {

// ---------------------------------------------------------------------------
// Mutex<T>
// ---------------------------------------------------------------------------

template <typename T>
class Mutex {
public:
    // 生成コードが、初期値のない変数の場所を先に用意するためだけに使う。
    Mutex() = default;

    explicit Mutex(T value) : state_(std::make_shared<State>(std::move(value))) {}

    // 今の値のコピー。
    [[nodiscard]] T get() const {
        const std::scoped_lock lock{state_->mutex};
        return state_->value;
    }

    void set(T value) const {
        const std::scoped_lock lock{state_->mutex};
        state_->value = std::move(value);
    }

    // 値を f に渡し、f が返した値に置き換える（その間はほかのスレッドが触れない）。
    template <typename F>
    void update(F&& f) const {
        const std::scoped_lock lock{state_->mutex};
        state_->value = f(std::move(state_->value));
    }

private:
    struct State {
        explicit State(T v) : value(std::move(v)) {}

        std::mutex mutex;
        T value;
    };

    std::shared_ptr<State> state_;
};

// ---------------------------------------------------------------------------
// Atomic<T>
// ---------------------------------------------------------------------------

template <typename T>
class Atomic {
public:
    Atomic() = default;

    explicit Atomic(T value) : value_(std::make_shared<std::atomic<T>>(value)) {}

    [[nodiscard]] T load() const { return value_->load(); }

    void store(T value) const { value_->store(value); }

    // n を足して、足す前の値を返す（オーバーフローしたらラップアラウンドする）。
    [[nodiscard]] T fetch_add(T n) const
        requires std::integral<T> && (!std::same_as<T, bool>)
    {
        return value_->fetch_add(n);
    }

    [[nodiscard]] T fetch_sub(T n) const
        requires std::integral<T> && (!std::same_as<T, bool>)
    {
        return value_->fetch_sub(n);
    }

    // value にして、前の値を返す。
    [[nodiscard]] T exchange(T value) const { return value_->exchange(value); }

    // 今の値が expected なら desired にして true を返す。違えば何もせず false。
    [[nodiscard]] bool compare_exchange(T expected, T desired) const {
        return value_->compare_exchange_strong(expected, desired);
    }

private:
    std::shared_ptr<std::atomic<T>> value_;
};

// ---------------------------------------------------------------------------
// Channel<T>
// ---------------------------------------------------------------------------

template <typename T>
class Channel {
public:
    // 新しい空の通り道（生成コードは Channel<T>{make_tag} で作る）。
    struct Make {};

    Channel() = default;

    explicit Channel(Make /*tag*/) : state_(std::make_shared<State>()) {}

    // 値を送る（待たない）。閉じた後に送ると panic。
    void send(T value, std::source_location loc = std::source_location::current()) const {
        {
            const std::scoped_lock lock{state_->mutex};
            if (state_->closed) {
                panic(KIRX_MSG("閉じた Channel に send した", "send on a closed Channel"), loc);
            }
            state_->items.push_back(std::move(value));
        }
        state_->ready.notify_one();
    }

    // 値を 1 つ受け取る。値がなければ届くまで待つ。閉じていて値もなければ null。
    [[nodiscard]] std::optional<T> receive() const {
        std::unique_lock lock{state_->mutex};
        state_->ready.wait(lock, [&] { return !state_->items.empty() || state_->closed; });
        if (state_->items.empty()) {
            return std::nullopt;
        }
        T value = std::move(state_->items.front());
        state_->items.pop_front();
        return value;
    }

    // 閉じる（もう送れなくなる。待っている receive は、残りを受け取った後で null を返す）。
    void close() const {
        {
            const std::scoped_lock lock{state_->mutex};
            state_->closed = true;
        }
        state_->ready.notify_all();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable ready;
        std::deque<T> items;
        bool closed = false;
    };

    std::shared_ptr<State> state_;
};

// ---------------------------------------------------------------------------
// thread.scope / spawn / join
// ---------------------------------------------------------------------------

namespace detail {

// スコープを抜けるときに、まだ join していなければ待つもの。
class Joinable {
public:
    Joinable() = default;
    Joinable(const Joinable&) = delete;
    Joinable(Joinable&&) = delete;
    Joinable& operator=(const Joinable&) = delete;
    Joinable& operator=(Joinable&&) = delete;
    virtual ~Joinable() = default;

    // 終わるのを待つ（もう待っていれば何もしない）。
    virtual void wait() = 0;
};

template <typename T>
class ThreadState final : public Joinable {
public:
    using Stored = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

    void wait() override {
        {
            const std::scoped_lock lock{mutex_};
            if (thread_.joinable()) {
                thread_.join();
            }
        }
        // A coroutine's launch thread may have exited at the first suspension.
        std::unique_lock lock{completion_mutex_};
        completed_.wait(lock, [this] { return ready(); });
    }

    bool ready() const { return ready_.load(std::memory_order_acquire); }

    Stored take(std::source_location loc) {
        wait();
        std::unique_lock lock{completion_mutex_};
        claim(loc);
        return std::move(*result_);
    }

    template <typename Resume>
    void launch(Resume resume) {
        thread_ = std::thread{std::move(resume)};
    }

    bool suspend(std::coroutine_handle<> coroutine, std::optional<Stored>& destination,
                 std::source_location loc) {
        const std::scoped_lock lock{completion_mutex_};
        claim(loc);
        if (ready()) {
            destination.emplace(std::move(*result_));
            return false;
        }
        continuation_ = [coroutine, &destination](Stored value) {
            destination.emplace(std::move(value));
            coroutine.resume();
        };
        return true;
    }

    // Publish and subscribe under the same lock, but never run user code under it.
    void subscribe(std::function<void(Stored)> callback, std::source_location loc) {
        {
            const std::scoped_lock lock{completion_mutex_};
            claim(loc);
            if (!ready()) {
                continuation_ = std::move(callback);
                return;
            }
        }
        callback(std::move(*result_));
    }

    template <typename F>
    void complete(F&& f) {
        if constexpr (std::is_void_v<T>) {
            f();
            result_.emplace();
        } else {
            result_.emplace(f());
        }
        std::function<void(Stored)> callback;
        {
            const std::scoped_lock lock{completion_mutex_};
            ready_.store(true, std::memory_order_release);
            callback = std::move(continuation_);
        }
        completed_.notify_all();
        if (callback) {
            callback(std::move(*result_));
        }
    }

    template <typename F>
    void start(F f) {
        thread_ = std::thread{[this, f = std::move(f)] mutable { complete(f); }};
    }

private:
    void claim(std::source_location loc) {
        if (taken_) {
            panic(KIRX_MSG("同じスレッドの結果を 2 回 join した", "joined the same thread twice"),
                  loc);
        }
        taken_ = true;
    }

    std::mutex completion_mutex_;
    std::condition_variable completed_;
    std::function<void(Stored)> continuation_;
    std::mutex mutex_;
    std::thread thread_;
    std::optional<Stored> result_;
    std::atomic<bool> ready_{false};
    bool taken_ = false;
};

template <typename T>
struct CoroutineResult {
    std::optional<T> result;
    void return_value(T value) { result.emplace(std::move(value)); }
};

template <>
struct CoroutineResult<void> {
    void return_void() {}
};

template <typename T>
struct TaskAwaiter {
    std::shared_ptr<ThreadState<T>> state;
    std::source_location location;
    std::optional<typename ThreadState<T>::Stored> result;

    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> coroutine) {
        return state->suspend(coroutine, result, location);
    }
    T await_resume() {
        if constexpr (!std::is_void_v<T>) {
            return std::move(*result);
        }
    }
};

} // namespace detail

// The frame owns the lambda closure across suspensions. Publish at final_suspend
// after local variables (including defer guards) have been destroyed.
template <typename T>
struct AsyncTask {
    using Value = T;
    struct promise_type : detail::CoroutineResult<T> {
        std::shared_ptr<void> closure;
        std::shared_ptr<detail::ThreadState<T>> state;
        AsyncTask get_return_object() {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        std::suspend_never final_suspend() noexcept {
            if constexpr (std::is_void_v<T>) {
                state->complete([] {});
            } else {
                state->complete([this] { return std::move(*this->result); });
            }
            return {};
        }
        [[noreturn]] void unhandled_exception() const noexcept { std::abort(); }
    };
    std::coroutine_handle<promise_type> frame;
};

// `s.spawn(f)` で起動したスレッド。
template <typename T>
class ThreadHandle {
public:
    ThreadHandle() = default;

    explicit ThreadHandle(std::shared_ptr<detail::ThreadState<T>> state)
        : state_(std::move(state)) {}

    bool ready() const { return state_->ready(); }

    auto suspend(std::source_location loc = std::source_location::current()) const {
        return detail::TaskAwaiter<T>{state_, loc, {}};
    }

    template <typename F>
    auto then(F f, std::source_location loc = std::source_location::current()) const {
        using Stored = typename detail::ThreadState<T>::Stored;
        auto invoke = [f = std::move(f)](Stored value) mutable {
            if constexpr (std::is_void_v<T>) {
                return f();
            } else {
                return f(std::move(value));
            }
        };
        using U = std::invoke_result_t<decltype(invoke)&, Stored>;
        auto next = std::make_shared<detail::ThreadState<U>>();
        auto action = std::make_shared<decltype(invoke)>(std::move(invoke));
        state_->subscribe([next, action](Stored value) {
            next->complete([&] { return (*action)(std::move(value)); });
        }, loc);
        return ThreadHandle<U>{std::move(next)};
    }

    // スレッドが終わるのを待って、結果を受け取る（1 回だけ）。
    T join(std::source_location loc = std::source_location::current()) const {
        if constexpr (std::is_void_v<T>) {
            static_cast<void>(state_->take(loc));
        } else {
            return state_->take(loc);
        }
    }

private:
    std::shared_ptr<detail::ThreadState<T>> state_;
};

class ThreadScope {
public:
    ThreadScope() = default;

    // 新しいスコープ（生成コードは thread_scope の中でだけ作る）。
    struct Make {};

    explicit ThreadScope(Make /*tag*/) : state_(std::make_shared<State>()) {}

    // f を新しいスレッドで動かす。スコープが終わった後に呼ぶと panic。
    template <typename F>
    auto spawn(F f, std::source_location loc = std::source_location::current()) const {
        using T = std::invoke_result_t<F&>;
        auto thread = std::make_shared<detail::ThreadState<T>>();
        {
            const std::scoped_lock lock{state_->mutex};
            if (state_->finished) {
                panic(KIRX_MSG("終わった thread.scope で spawn した",
                               "spawn on a finished thread.scope"),
                      loc);
            }
            // finish が起動途中の std::thread に触れないよう、登録と起動をまとめる。
            state_->threads.push_back(thread);
            thread->start(std::move(f));
        }
        return ThreadHandle<T>{std::move(thread)};
    }

    template <typename F>
    auto async(F f, std::source_location loc = std::source_location::current()) const {
        using T = typename std::invoke_result_t<F&>::Value;
        auto state = std::make_shared<detail::ThreadState<T>>();
        auto closure = std::make_shared<F>(std::move(f));
        auto frame = (*closure)().frame;
        frame.promise().closure = std::move(closure);
        frame.promise().state = state;
        {
            const std::scoped_lock lock{state_->mutex};
            if (state_->finished) {
                panic("async on a finished thread.scope", loc);
            }
            state_->threads.push_back(state);
            state->launch([frame] { frame.resume(); });
        }
        return ThreadHandle<T>{std::move(state)};
    }

    // 中で起動したスレッドがすべて終わるのを待つ（thread_scope が呼ぶ）。
    void finish() const {
        {
            const std::scoped_lock lock{state_->mutex};
            state_->finished = true;
        }
        // finished 以降は spawn / async が一覧を変更できない。
        // 一覧のコピーを省き、複数の finish も同じ対象をロックの外で待つ。
        for (const auto& thread : state_->threads) {
            thread->wait();
        }
    }

private:
    struct State {
        std::mutex mutex;
        std::vector<std::shared_ptr<detail::Joinable>> threads;
        bool finished = false;
    };

    std::shared_ptr<State> state_;
};

// `thread.scope(f)`: スコープを作って f に渡し、f が終わったら、中で起動したスレッドが
// すべて終わるのを待つ。f の戻り値を返す。
template <typename R, typename F>
R thread_scope(F&& f) {
    const ThreadScope scope{ThreadScope::Make{}};
    if constexpr (std::is_void_v<R>) {
        f(scope);
        scope.finish();
    } else {
        R result = f(scope);
        scope.finish();
        return result;
    }
}

// ---------------------------------------------------------------------------
// スレッドプールと並列版のメソッド
// ---------------------------------------------------------------------------

namespace detail {

inline JobSystem& thread_pool() {
    static JobSystem pool{std::thread::hardware_concurrency()};
    return pool;
}

// n 個の要素を、スレッドの数の数倍の塊に分けて body(begin, end) を並列に行う。
inline void parallel_chunks(std::size_t n,
                            const std::function<void(std::size_t, std::size_t)>& body) {
    if (n == 0) {
        return;
    }
    JobSystem& pool = thread_pool();
    const std::size_t chunks = std::min(n, pool.thread_count() * 4);
    const std::size_t size = (n + chunks - 1) / chunks;
    const std::size_t count = (n + size - 1) / size;
    pool.parallel_for(count, [&](std::size_t c) { body(c * size, std::min(n, (c + 1) * size)); });
}

} // namespace detail

// `xs.par_map(f)`: map の並列版。結果の順は xs と同じ。
template <typename U, typename T, typename F>
[[nodiscard]] List<U> list_par_map(const List<T>& xs, F&& f) {
    const std::size_t n = xs.size();
    std::vector<std::optional<U>> slots(n);
    const T* items = xs.begin();
    detail::parallel_chunks(n, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            slots[i].emplace(
                f(items[i])); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        }
    });
    ListVector<U> out;
    out.reserve(n);
    for (std::optional<U>& slot : slots) {
        out.push_back(std::move(*slot));
    }
    return List<U>{std::move(out)};
}

// `xs.par_filter(f)`: filter の並列版。結果の順は xs と同じ。
template <typename T, typename F>
[[nodiscard]] List<T> list_par_filter(const List<T>& xs, F&& f) {
    const std::size_t n = xs.size();
    std::vector<char> keep(n, 0);
    const T* items = xs.begin();
    detail::parallel_chunks(n, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            keep[i] = f(items[i]) ? 1 : 0;
        }
    });
    ListVector<T> out;
    for (std::size_t i = 0; i < n; ++i) {
        if (keep[i] != 0) {
            out.push_back(items[i]); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        }
    }
    return List<T>{std::move(out)};
}

// `xs.par_for_each(f)`: for_each の並列版（呼ぶ順は決まらない）。
template <typename T, typename F>
void list_par_for_each(const List<T>& xs, F&& f) {
    const std::size_t n = xs.size();
    const T* items = xs.begin();
    detail::parallel_chunks(n, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            f(items[i]); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        }
    });
}

// `xs.par_reduce(init, f)`: reduce の並列版。塊ごとに init から f で畳み込み、塊の結果を
// 先頭から順に f でまとめる。f は結合的（`f(f(a, b), c) == f(a, f(b, c))`）で、init は単位元
// （`f(init, x) == x`）であること。
template <typename T, typename F>
[[nodiscard]] T list_par_reduce(const List<T>& xs, T init, F&& f) {
    const std::size_t n = xs.size();
    const T* items = xs.begin();
    std::mutex partial_mutex;
    // 塊の番号の順にまとめるため、塊の先頭の位置と結果を組にして集める
    std::vector<std::pair<std::size_t, T>> results;
    detail::parallel_chunks(n, [&](std::size_t begin, std::size_t end) {
        T acc = init;
        for (std::size_t i = begin; i < end; ++i) {
            acc = f(std::move(acc),
                    items[i]); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        }
        const std::scoped_lock lock{partial_mutex};
        results.emplace_back(begin, std::move(acc));
    });
    std::ranges::sort(results, [](const auto& a, const auto& b) { return a.first < b.first; });
    T acc = std::move(init);
    for (auto& [begin, value] : results) {
        acc = f(std::move(acc), value);
    }
    return acc;
}

} // namespace kirx::rt
