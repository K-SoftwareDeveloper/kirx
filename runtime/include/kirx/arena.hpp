#pragma once

#include "kirx/allocator.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>

namespace kirx::rt {

namespace detail {

// 要素の破棄は List が行う。最後の領域が返却されるまで巻き戻さない。
class FrameArena final : public MemoryResource {
public:
    explicit FrameArena(std::size_t capacity)
        : base_(Allocator{}.allocate(capacity, kAlignment)), capacity_(capacity) {}

    ~FrameArena() override { Allocator{}.deallocate(base_, capacity_, kAlignment); }

    [[nodiscard]] bool ready() const noexcept { return base_ != nullptr; }

    void* allocate(std::size_t bytes, std::size_t alignment) noexcept override {
        if (!base_ || !bytes || !std::has_single_bit(alignment)) {
            return nullptr;
        }
        std::lock_guard lock(mutex_);
        std::size_t space = capacity_ - used_;
        if (bytes > space) {
            return nullptr;
        }
        void* next = static_cast<std::byte*>(base_) + used_;
        if (!std::align(alignment, bytes, next, space)) {
            return nullptr;
        }
        used_ = capacity_ - space + bytes;
        ++live_;
        return next;
    }

    void deallocate(void*, std::size_t, std::size_t) noexcept override {
        std::lock_guard lock(mutex_);
        --live_;
    }

    [[nodiscard]] bool reset() noexcept {
        std::lock_guard lock(mutex_);
        if (live_ != 0) {
            return false;
        }
        used_ = 0;
        return true;
    }

    [[nodiscard]] std::size_t used() const noexcept {
        std::lock_guard lock(mutex_);
        return used_;
    }

private:
    static constexpr std::size_t kAlignment = 256;
    void* const base_;
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::size_t used_ = 0;
    std::size_t live_ = 0;
};

// 負の ID は現在のスレッドのスコープ内だけで有効。失効した ID は再利用しない。
class ArenaScope {
public:
    ArenaScope(std::int32_t id, std::size_t capacity)
        : arena_(std::make_shared<FrameArena>(capacity)), id_(id), previous_(current_) {
        current_ = this;
    }

    ArenaScope(const ArenaScope&) = delete;
    ArenaScope& operator=(const ArenaScope&) = delete;

    ~ArenaScope() { current_ = previous_; }

    [[nodiscard]] static std::int32_t next_id() noexcept {
        static std::atomic<std::int32_t> next{-1};
        auto id = next.load();
        while (id != std::numeric_limits<std::int32_t>::min()) {
            if (next.compare_exchange_weak(id, id - 1)) {
                return id;
            }
        }
        return 0;
    }

    [[nodiscard]] static std::shared_ptr<FrameArena> find(std::int32_t id) noexcept {
        for (auto* scope = current_; scope; scope = scope->previous_) {
            if (scope->id_ == id) {
                return scope->arena_;
            }
        }
        return {};
    }

    [[nodiscard]] bool ready() const noexcept { return arena_->ready(); }

    [[nodiscard]] bool escaped() const noexcept { return arena_.use_count() != 1; }

private:
    inline static thread_local ArenaScope* current_ = nullptr;
    const std::shared_ptr<FrameArena> arena_;
    const std::int32_t id_;
    ArenaScope* const previous_;
};

} // namespace detail

template <typename F>
bool memory_with_arena(std::int32_t bytes, F&& body,
                       std::source_location loc = std::source_location::current()) {
    if (bytes <= 0) {
        return false;
    }
    const auto id = detail::ArenaScope::next_id();
    if (id == 0) {
        return false;
    }
    detail::ArenaScope scope(id, static_cast<std::size_t>(bytes));
    if (!scope.ready()) {
        return false;
    }
    body(id);
    if (scope.escaped()) {
        panic(
            KIRX_MSG("Arena のリストをスコープの外に持ち出せない", "arena list escaped its scope"),
            loc);
    }
    return true;
}

[[nodiscard]] inline bool memory_reset_arena(std::int32_t id) {
    auto arena = detail::ArenaScope::find(id);
    return arena && arena->reset();
}

[[nodiscard]] inline std::optional<std::int32_t> memory_arena_used(std::int32_t id) {
    auto arena = detail::ArenaScope::find(id);
    if (!arena) {
        return std::nullopt;
    }
    return static_cast<std::int32_t>(arena->used());
}

} // namespace kirx::rt
