#pragma once
#include "kirx/allocator.hpp"

namespace pool_test {
struct Counter final : kirx::rt::MemoryResource {
    int allocations = 0;
    int releases = 0;

    void* allocate(std::size_t bytes, std::size_t alignment) noexcept override {
        ++allocations;
        return kirx::rt::Allocator{}.allocate(bytes, alignment);
    }

    void deallocate(void* p, std::size_t bytes, std::size_t alignment) noexcept override {
        ++releases;
        kirx::rt::Allocator{}.deallocate(p, bytes, alignment);
    }
};

inline auto counter = std::make_shared<Counter>();

inline bool install() {
    return kirx::rt::Allocators::register_resource(42, counter);
}

inline int allocations() {
    return counter->allocations;
}

inline int releases() {
    return counter->releases;
}
} // namespace pool_test
