#pragma once

#include "kirx/profile.hpp"

#include <cstdint>
#include <tuple>

namespace kirx::rt {

namespace detail {

// COW で分離したときの要素本体だけを数える。スレッド間で同期しない。
struct CowStats {
    std::uint64_t copies = 0;
    std::uint64_t bytes = 0;

    void record(std::uint64_t payload) noexcept {
        if (payload != 0) {
            ++copies;
            bytes += payload;
            profile::cow(payload);
        }
    }

    [[nodiscard]] auto snapshot() const noexcept { return std::tuple{copies, bytes}; }
};

inline thread_local CowStats list_cow;
inline thread_local CowStats map_cow;
inline thread_local CowStats set_cow;

} // namespace detail

inline void memory_reset_cow_stats() noexcept {
    detail::list_cow = {};
    detail::map_cow = {};
    detail::set_cow = {};
}

inline auto memory_list_cow_stats() noexcept { return detail::list_cow.snapshot(); }
inline auto memory_map_cow_stats() noexcept { return detail::map_cow.snapshot(); }
inline auto memory_set_cow_stats() noexcept { return detail::set_cow.snapshot(); }

} // namespace kirx::rt
