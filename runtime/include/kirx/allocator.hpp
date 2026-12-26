#pragma once

#include "kirx/panic.hpp"
#include "kirx/profile.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>

namespace kirx::rt {

// バイト単位の契約。解放には確保時と同じサイズ・アラインメントを渡す。
struct MemoryResource {
    virtual ~MemoryResource() = default;
    virtual void* allocate(std::size_t bytes, std::size_t alignment) noexcept = 0;
    virtual void deallocate(void* ptr, std::size_t bytes, std::size_t alignment) noexcept = 0;
};

struct Allocator {
    std::shared_ptr<MemoryResource> resource{};

    [[nodiscard]] void* allocate(std::size_t bytes, std::size_t alignment) const noexcept {
        if (bytes == 0 || !std::has_single_bit(alignment) ||
            bytes > std::numeric_limits<std::size_t>::max() - (alignment - 1)) {
            return nullptr;
        }
        void* result = nullptr;
        if (resource) {
            result = resource->allocate(bytes, alignment);
        } else if (alignment <= __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
            result = ::operator new(bytes, std::nothrow);
        } else {
            result = ::operator new(bytes, std::align_val_t{alignment}, std::nothrow);
        }
        if (result) {
            profile::allocated(bytes);
        }
        return result;
    }

    void deallocate(void* ptr, std::size_t bytes, std::size_t alignment) const noexcept {
        if (!ptr) {
            return;
        }
        if (resource) {
            resource->deallocate(ptr, bytes, alignment);
        } else if (alignment <= __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
            ::operator delete(ptr);
        } else {
            ::operator delete(ptr, std::align_val_t{alignment});
        }
        profile::freed(bytes);
    }

    // 生バイト専用。失敗時は元の領域を呼び出し側が引き続き所有する。
    [[nodiscard]] void* reallocate(void* ptr, std::size_t old_bytes, std::size_t bytes,
                                   std::size_t alignment) const noexcept {
        if (!bytes) {
            deallocate(ptr, old_bytes, alignment);
            return nullptr;
        }
        void* next = allocate(bytes, alignment);
        if (next && ptr) {
            std::memcpy(next, ptr, std::min(old_bytes, bytes));
            deallocate(ptr, old_bytes, alignment);
        }
        return next;
    }
};

// ID 0 は常に既定。登録を外しても既存の List は解放元を保持する。
class Allocators {
public:
    static bool register_resource(std::int32_t id, std::shared_ptr<MemoryResource> resource) {
        if (id <= 0 || !resource) {
            return false;
        }
        auto& state = registry();
        std::lock_guard lock(state.mutex);
        return state.entries.try_emplace(id, std::move(resource)).second;
    }

    static void unregister_resource(std::int32_t id) {
        // 利用者のデストラクタはロックの外で呼ぶ。
        Entries::node_type removed;
        auto& state = registry();
        std::lock_guard lock(state.mutex);
        removed = state.entries.extract(id);
    }

    static std::shared_ptr<MemoryResource> find(std::int32_t id) {
        auto& state = registry();
        std::lock_guard lock(state.mutex);
        auto it = state.entries.find(id);
        return it == state.entries.end() ? nullptr : it->second;
    }

private:
    using Entries = std::unordered_map<std::int32_t, std::shared_ptr<MemoryResource>>;

    struct Registry {
        std::mutex mutex;
        Entries entries;
    };

    static Registry& registry() {
        static Registry state;
        return state;
    }
};

namespace detail {
template <typename T>
struct ListAllocator {
    using value_type = T;
    Allocator owner{};
    std::size_t alignment = 1;

    ListAllocator() = default;

    template <typename U>
    ListAllocator(const ListAllocator<U>& other) noexcept
        : owner(other.owner), alignment(other.alignment) {}

    [[nodiscard]] T* allocate(std::size_t n) {
        if (n <= std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            if (auto* p = owner.allocate(n * sizeof(T), std::max(alignment, alignof(T)))) {
                return static_cast<T*>(p);
            }
        }
        panic(KIRX_MSG("リストのメモリ確保に失敗した", "list allocation failed"));
    }

    void deallocate(T* p, std::size_t n) noexcept {
        owner.deallocate(p, n * sizeof(T), std::max(alignment, alignof(T)));
    }

    template <typename U>
    bool operator==(const ListAllocator<U>& other) const noexcept {
        return owner.resource == other.owner.resource && alignment == other.alignment;
    }
};
} // namespace detail
} // namespace kirx::rt
