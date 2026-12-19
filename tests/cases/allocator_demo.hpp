// KIRX から生ポインタを扱わずに、エンジン側で確保回数を記録する例。
#pragma once

#include "kirx/allocator.hpp"

namespace allocator_demo {

struct CountingResource final : kirx::rt::MemoryResource {
    int live = 0;

    void* allocate(std::size_t bytes, std::size_t alignment) noexcept override {
        auto* p = kirx::rt::Allocator{}.allocate(bytes, alignment);
        if (p) {
            ++live;
        }
        return p;
    }

    void deallocate(void* p, std::size_t bytes, std::size_t alignment) noexcept override {
        --live;
        kirx::rt::Allocator{}.deallocate(p, bytes, alignment);
    }
};

inline auto counter = std::make_shared<CountingResource>();

inline bool install_counter() {
    return kirx::rt::Allocators::register_resource(42, counter);
}

inline int live_buffers() {
    return counter->live;
}

} // namespace allocator_demo
