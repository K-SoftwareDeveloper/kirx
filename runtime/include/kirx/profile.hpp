#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>

#ifndef KIRX_PROFILE
#define KIRX_PROFILE 0
#endif

namespace kirx::rt::profile {

#if KIRX_PROFILE
namespace detail {
using Clock = std::chrono::steady_clock;

struct Event {
    std::uint64_t frame = 0;
    std::uint64_t thread = 0;
    std::uint64_t start = 0;
    std::uint64_t duration = 0;
    std::uint64_t bytes = 0;
    std::uint64_t live = 0;
    std::uint64_t peak = 0;
    std::array<char, 64> name{};
};

struct State {
    std::mutex mutex;
    std::array<Event, 32768> events{};
    std::size_t size = 0;
    std::uint64_t dropped = 0;
    std::uint64_t frame = 0;
    std::uint64_t next_thread = 1;
    std::uint64_t live = 0;
    std::uint64_t peak = 0;
    Clock::time_point epoch = Clock::now();
};

inline State& state() noexcept {
    static State value;
    return value;
}

inline std::uint64_t now() noexcept {
    const auto elapsed = Clock::now() - state().epoch;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
}

inline std::uint64_t thread_locked(State& s) noexcept {
    static thread_local const std::uint64_t id = s.next_thread++;
    return id;
}

inline void append_locked(State& s, const char* name, std::uint64_t frame,
                          std::uint64_t start, std::uint64_t duration,
                          std::uint64_t bytes) noexcept {
    if (s.size == s.events.size()) {
        ++s.dropped;
        return;
    }
    Event& event = s.events[s.size++];
    event.frame = frame;
    event.thread = thread_locked(s);
    event.start = start;
    event.duration = duration;
    event.bytes = bytes;
    event.live = s.live;
    event.peak = s.peak;
    std::size_t i = 0;
    if (name != nullptr) {
        while (i + 1 < event.name.size() && name[i] != '\0') {
            const auto c = static_cast<unsigned char>(name[i]);
            event.name[i] = c < 32 || c == ',' || c == '"' ? '_' : name[i];
            ++i;
        }
    }
    event.name[i] = '\0';
}
} // namespace detail

inline void begin_frame(std::uint64_t number) noexcept {
    auto& s = detail::state();
    const std::scoped_lock lock{s.mutex};
    s.frame = number;
    s.peak = s.live;
    detail::append_locked(s, "frame", number, detail::now(), 0, 0);
}

inline void allocated(std::size_t bytes) noexcept {
    auto& s = detail::state();
    const std::scoped_lock lock{s.mutex};
    s.live += bytes;
    s.peak = std::max(s.peak, s.live);
    detail::append_locked(s, "allocate", s.frame, detail::now(), 0, bytes);
}

inline void freed(std::size_t bytes) noexcept {
    auto& s = detail::state();
    const std::scoped_lock lock{s.mutex};
    s.live -= std::min<std::uint64_t>(s.live, bytes);
    detail::append_locked(s, "free", s.frame, detail::now(), 0, bytes);
}

inline void cow(std::uint64_t bytes) noexcept {
    auto& s = detail::state();
    const std::scoped_lock lock{s.mutex};
    detail::append_locked(s, "cow", s.frame, detail::now(), 0, bytes);
}

class Scope {
public:
    explicit Scope(const char* name) noexcept : name_(name) {
        auto& s = detail::state();
        const std::scoped_lock lock{s.mutex};
        frame_ = s.frame;
        start_ = detail::now();
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() {
        const auto end = detail::now();
        auto& s = detail::state();
        const std::scoped_lock lock{s.mutex};
        detail::append_locked(s, name_, frame_, start_, end - start_, 0);
    }
private:
    const char* name_;
    std::uint64_t frame_ = 0;
    std::uint64_t start_ = 0;
};

// フレームの境界で呼ぶ。書き出し中はワーカーからの記録を直列化する。
inline bool save_csv(const char* path) noexcept {
    if (!path) { return false; }
    auto& s = detail::state();
    const std::scoped_lock lock{s.mutex};
    auto* file = std::fopen(path, "wb");
    if (!file) { return false; }
    bool ok = std::fputs("frame,thread,name,start_ns,duration_ns,bytes,live_bytes,peak_bytes,dropped\n",
                         file) >= 0;
    for (std::size_t i = 0; i < s.size && ok; ++i) {
        const auto& e = s.events[i];
        ok = std::fprintf(file, "%llu,%llu,%s,%llu,%llu,%llu,%llu,%llu,%llu\n",
                          static_cast<unsigned long long>(e.frame),
                          static_cast<unsigned long long>(e.thread), e.name.data(),
                          static_cast<unsigned long long>(e.start),
                          static_cast<unsigned long long>(e.duration),
                          static_cast<unsigned long long>(e.bytes),
                          static_cast<unsigned long long>(e.live),
                          static_cast<unsigned long long>(e.peak),
                          static_cast<unsigned long long>(s.dropped)) >= 0;
    }
    ok = std::fclose(file) == 0 && ok;
    if (ok) {
        s.size = 0;
        s.dropped = 0;
    }
    return ok;
}
#else
inline void begin_frame(std::uint64_t) noexcept {}
inline void allocated(std::size_t) noexcept {}
inline void freed(std::size_t) noexcept {}
inline void cow(std::uint64_t) noexcept {}
class Scope {
public:
    explicit Scope(const char*) noexcept {}
};
inline bool save_csv(const char*) noexcept { return false; }
#endif

} // namespace kirx::rt::profile
