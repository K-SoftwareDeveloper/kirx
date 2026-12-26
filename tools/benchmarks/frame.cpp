#include "main.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace {
std::atomic<std::uint64_t> allocations{0};
std::atomic<bool> counting{false};

void count_allocation() noexcept {
    if (counting.load(std::memory_order_relaxed)) {
        allocations.fetch_add(1, std::memory_order_relaxed);
    }
}

void* allocate_bytes(std::size_t n) {
    void* p = std::malloc(n == 0 ? 1 : n);
    if (!p) { throw std::bad_alloc{}; }
    count_allocation();
    return p;
}

void* allocate_aligned(std::size_t n, std::size_t alignment) {
    n = std::max<std::size_t>(n, 1);
    if (n > std::numeric_limits<std::size_t>::max() - alignment + 1) {
        throw std::bad_alloc{};
    }
#ifdef _WIN32
    void* p = _aligned_malloc(n, alignment);
#else
    void* p = std::aligned_alloc(alignment, ((n + alignment - 1) / alignment) * alignment);
#endif
    if (!p) { throw std::bad_alloc{}; }
    count_allocation();
    return p;
}

void free_aligned(void* p) noexcept {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
} // namespace

void* operator new(std::size_t n) { return allocate_bytes(n); }
void* operator new[](std::size_t n) { return allocate_bytes(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    return allocate_aligned(n, static_cast<std::size_t>(a));
}
void* operator new[](std::size_t n, std::align_val_t a) {
    return allocate_aligned(n, static_cast<std::size_t>(a));
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { free_aligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { free_aligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { free_aligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { free_aligned(p); }

namespace {
using Clock = std::chrono::steady_clock;
using I64 = std::int64_t;
constexpr int entities = 100000;
constexpr int warmup = 60;
constexpr double budget = 1000.0 / 60.0;

I64 cpp_simulate(I64 state, int count) {
    for (int i = 0; i < count; ++i) {
        state = (state * 48271 + i) % 2147483647;
    }
    return state;
}

I64 cpp_visible(I64 seed, int count) {
    I64 total = 0;
    for (int i = 0; i < count; ++i) {
        const I64 x = (seed + static_cast<I64>(i) * 37) % 4096;
        const I64 y = (seed + static_cast<I64>(i) * 53) % 2048;
        if (x < 1920 && y < 1080) { ++total; }
    }
    return total;
}

struct Sample {
    I64 state;
    I64 visible;
    double update_ms;
    double visibility_ms;
    double total_ms;
};

template <typename Update, typename Visibility>
Sample run(I64 seed, Update update, Visibility visibility) {
    const auto start = Clock::now();
    const I64 state = update(seed, entities);
    const auto middle = Clock::now();
    const I64 visible = visibility(state, entities);
    const auto finish = Clock::now();
    using Milliseconds = std::chrono::duration<double, std::milli>;
    return {state, visible, Milliseconds(middle - start).count(),
            Milliseconds(finish - middle).count(), Milliseconds(finish - start).count()};
}

double percentile(std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    const auto position = static_cast<std::size_t>(std::ceil(fraction * values.size()));
    return values[std::max<std::size_t>(position, 1) - 1];
}

struct Times {
    std::vector<double> update;
    std::vector<double> visibility;
    std::vector<double> total;

    explicit Times(int frames) {
        update.reserve(frames);
        visibility.reserve(frames);
        total.reserve(frames);
    }

    void add(const Sample& sample) {
        update.push_back(sample.update_ms);
        visibility.push_back(sample.visibility_ms);
        total.push_back(sample.total_ms);
    }
};

void distribution(const char* name, const std::vector<double>& values) {
    const auto misses = std::count_if(values.begin(), values.end(),
                                      [](double value) { return value > budget; });
    std::printf("\"%s\":{\"p50_ms\":%.6f,\"p95_ms\":%.6f,\"p99_ms\":%.6f,"
                "\"max_ms\":%.6f,\"over_budget\":%lld}", name,
                percentile(values, 0.50), percentile(values, 0.95), percentile(values, 0.99),
                *std::max_element(values.begin(), values.end()), static_cast<long long>(misses));
}
} // namespace

int main(int argc, char** argv) {
    const int frames = argc > 1 ? std::atoi(argv[1]) : 600;
    if (frames < 10 || frames > 1000000) { return 2; }
    Times kirx{frames};
    Times cpp{frames};
    std::vector<double> intervals;
    intervals.reserve(frames);
    I64 seed = 1;
    for (int i = 0; i < warmup; ++i) {
        const auto a = run(seed, ks::f_simulate, ks::f_visible);
        const auto b = run(seed, cpp_simulate, cpp_visible);
        if (a.state != b.state || a.visible != b.visible) { return 3; }
        seed = a.state;
    }
    allocations.store(0);
    for (int i = 0; i < frames; ++i) {
        Sample a{};
        Sample b{};
        const auto measure_kirx = [&] {
            counting.store(true, std::memory_order_relaxed);
            a = run(seed, ks::f_simulate, ks::f_visible);
            counting.store(false, std::memory_order_relaxed);
        };
        if (i % 2 == 0) {
            measure_kirx();
            b = run(seed, cpp_simulate, cpp_visible);
        } else {
            b = run(seed, cpp_simulate, cpp_visible);
            measure_kirx();
        }
        if (a.state != b.state || a.visible != b.visible) {
            std::fprintf(stderr, "result mismatch at frame %d\n", i);
            return 3;
        }
        kirx.add(a);
        cpp.add(b);
        seed = a.state;
    }
    const auto steady_allocations = allocations.load();
    const auto epoch = Clock::now();
    auto previous = epoch;
    I64 checksum = 0;
    for (int i = 0; i < frames; ++i) {
        const auto sample = run(seed, ks::f_simulate, ks::f_visible);
        seed = sample.state;
        checksum += sample.visible;
        const auto end = epoch + std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>((i + 1) / 60.0));
        std::this_thread::sleep_until(end);
        const auto now = Clock::now();
        intervals.push_back(std::chrono::duration<double, std::milli>(now - previous).count());
        previous = now;
    }
    const auto relative = [](const auto& baseline, const auto& actual) {
        const double denominator = percentile(actual, 0.5);
        return denominator > 0 ? 100.0 * percentile(baseline, 0.5) / denominator : 0.0;
    };
    const double update = relative(cpp.update, kirx.update);
    const double visibility = relative(cpp.visibility, kirx.visibility);
    std::printf("{\"frames\":%d,\"entities\":%d,\"warmup\":%d,\"budget_ms\":%.6f,",
                frames, entities, warmup, budget);
    distribution("kirx_cpu", kirx.total);
    std::printf(",");
    distribution("cpp_cpu", cpp.total);
    std::printf(",");
    distribution("paced_interval", intervals);
    std::printf(",\"relative_percent\":{\"update\":%.3f,\"visibility\":%.3f},"
                "\"target_90_percent\":%s,\"steady_cpp_new_calls\":%llu,"
                "\"results_equal\":true,\"checksum\":%lld}\n", update, visibility,
                update >= 90.0 && visibility >= 90.0 ? "true" : "false",
                static_cast<unsigned long long>(steady_allocations),
                static_cast<long long>(checksum));
    return steady_allocations == 0 ? 0 : 4;
}
