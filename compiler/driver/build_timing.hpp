#pragma once

#include <chrono>
#include <cstdlib>
#include <print>
#include <string_view>
#include <utility>

namespace kirx::driver {

// Keep timing records on stderr and off the normal build path unless requested.
template <typename Run>
decltype(auto) time_build_step(std::string_view name, Run&& run) {
    const char* enabled = std::getenv("KIRX_BUILD_TIMING");
    if (enabled == nullptr || std::string_view{enabled} != "1") {
        return std::forward<Run>(run)();
    }
    const auto start = std::chrono::steady_clock::now();
    decltype(auto) result = std::forward<Run>(run)();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);
    std::println(stderr, "kirx-timing {} {}", name, elapsed.count());
    return result;
}

} // namespace kirx::driver
