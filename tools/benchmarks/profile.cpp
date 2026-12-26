#include <kirx/allocator.hpp>
#include <kirx/cow.hpp>
#include <kirx/profile.hpp>

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <thread>

int main() {
    namespace profile = kirx::rt::profile;
    kirx::rt::Allocator allocator;
    std::uint64_t checksum = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t frame = 0; frame < 1000; ++frame) {
        profile::begin_frame(frame);
        profile::Scope scope{"update"};
        auto* p = static_cast<unsigned char*>(allocator.allocate(64, 8));
        if (!p) { return 1; }
        p[0] = static_cast<unsigned char>(frame);
        checksum += p[0];
        kirx::rt::detail::list_cow.record(64);
        allocator.deallocate(p, 64, 8);
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::thread worker{[] {
        profile::Scope scope{"worker"};
        kirx::rt::detail::map_cow.record(32);
    }};
    worker.join();
#if KIRX_PROFILE
    if (!profile::save_csv("frames.csv")) { return 2; }
#endif
    std::printf("%lld %llu\n", static_cast<long long>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
        static_cast<unsigned long long>(checksum));
    return checksum == 124716 ? 0 : 3;
}
