#include "main.hpp"

#include <chrono>
#include <cstdio>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

int main() {
    using namespace kirx::rt;
    using Clock = std::chrono::steady_clock;
    constexpr int count = 20000;
    constexpr int width = 1024;
    long long checksum = 0;
    memory_reset_cow_stats();
    const auto start = Clock::now();
    for (int i = 0; i < count; ++i) {
        List<int> a{std::vector<int>(width, i)};
        List<int> b{std::vector<int>(width, i)};
        checksum += ks::f_update(std::expected<List<int>, String>{std::move(a)}, i);
        checksum += ks::f_optional_update(std::optional<List<int>>{std::move(b)}, i);
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    const auto [copies, bytes] = memory_list_cow_stats();
    std::printf("%lld %lld %llu %llu\n", static_cast<long long>(elapsed), checksum,
                static_cast<unsigned long long>(copies), static_cast<unsigned long long>(bytes));
    return checksum == 1LL * count * (count - 1 + 2 * width) ? 0 : 1;
}
