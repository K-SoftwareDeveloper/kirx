#pragma once

// AST 用のアリーナアロケータ。ノードは Arena と一緒にまとめて解放する。
#include "ast/modern.hpp"

#include <cstddef>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace kirx::ast {

class Arena {
public:
    static constexpr std::size_t kBlockSize = std::size_t{64} * 1024;
    static constexpr std::size_t kMaxAlign =
        alignof(std::max_align_t) > 16 ? alignof(std::max_align_t) : 16;

    Arena() = default;
    ~Arena() = default;
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    Arena(Arena&&) = delete;
    Arena& operator=(Arena&&) = delete;

    [[nodiscard]] void* allocate(std::size_t size, std::size_t align);

    template <typename T, typename... Args>
    [[nodiscard]] T* make(Args&&... args) {
        static_assert(std::is_trivially_destructible_v<T>,
                      "Arena のノードは trivially destructible であること");
        void* p = allocate(sizeof(T), alignof(T));
        auto* node = ::new (p) T(std::forward<Args>(args)...);
        syntax.observe(node);
        return node;
    }

    template <typename T>
    [[nodiscard]] std::span<T> copy(std::span<const T> items) {
        static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>,
                      "Arena にコピーできるのは trivially copyable な型だけ");
        if (items.empty()) {
            return {};
        }
        auto* p = static_cast<T*>(allocate(items.size_bytes(), alignof(T)));
        std::uninitialized_copy(items.begin(), items.end(), p);
        return {p, items.size()};
    }

    template <typename T>
    [[nodiscard]] std::span<T> copy(const std::vector<T>& items) {
        return copy(std::span<const T>{items});
    }

    [[nodiscard]] std::string_view copy(std::string_view text);
    [[nodiscard]] std::size_t bytes_allocated() const { return bytes_allocated_; }
    [[nodiscard]] std::size_t block_count() const { return blocks_.size(); }

    ModernSyntax syntax;

private:
    void add_block(std::size_t size);
    struct BlockDeleter {
        void operator()(std::byte* p) const { ::operator delete(p, std::align_val_t{kMaxAlign}); }
    };
    using Block = std::unique_ptr<std::byte, BlockDeleter>;
    [[nodiscard]] static Block new_block(std::size_t size);
    std::vector<Block> blocks_;
    std::byte* cur_ = nullptr;
    std::byte* end_ = nullptr;
    std::size_t bytes_allocated_ = 0;
};

} // namespace kirx::ast
