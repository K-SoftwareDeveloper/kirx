#pragma once

#include "kirx/array.hpp"
#include "kirx/list.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <type_traits>

namespace kirx::rt {

// 値として渡すのはスコープの番号だけ。実際の参照は呼び出し中のスタックに置き、
// 同じスレッドでまだ有効なスコープからのみ取り出す。
template <typename T, bool Writable>
class RangeView {
    using Source = std::conditional_t<Writable, List<T>, const List<T>>;
    using Element = std::conditional_t<Writable, T, const T>;

    struct Binding {
        Source* list;
        Element* array;
        std::size_t first;
        std::size_t count;
        std::uint64_t id;
        Binding* previous;

        ~Binding() { current_ = previous; }
    };

    inline static thread_local Binding* current_ = nullptr;
    inline static std::atomic<std::uint64_t> next_{1};
    std::uint64_t id_ = 0;

    [[nodiscard]] const Binding& binding(std::source_location loc) const {
        for (auto* frame = current_; frame; frame = frame->previous) {
            if (frame->id == id_) {
                return *frame;
            }
        }
        panic(KIRX_MSG("部分参照の有効範囲を過ぎた", "view is outside its scope"), loc);
    }

    template <Integer I>
    [[nodiscard]] static std::size_t offset(const Binding& frame, I index,
                                            std::source_location loc) {
        if (static_cast<std::uint64_t>(index) >= frame.count) {
            panic(KIRX_MSG("部分参照の添字が範囲外", "view index out of range"), loc);
        }
        return frame.first + static_cast<std::size_t>(index);
    }

    // List<bool> はビット列、bool[N] は bool の配列。
    struct Bit {
        List<bool>* list;
        bool* array;
        std::size_t index;

        operator bool() const { return list ? list->get(index) : array[index]; }

        Bit& operator=(bool value) {
            if (list) {
                list->at_mut(index) = value;
            } else {
                array[index] = value;
            }
            return *this;
        }
    };

public:
    template <typename F>
    static bool visit(Source* list, Element* array, std::size_t size, std::int32_t start,
                      std::int32_t count, F&& body) {
        if (start < 0 || count < 0 || static_cast<std::size_t>(start) > size ||
            static_cast<std::size_t>(count) > size - static_cast<std::size_t>(start)) {
            return false;
        }
        RangeView view;
        view.id_ = next_.fetch_add(1, std::memory_order_relaxed);
        if (!view.id_) {
            panic(KIRX_MSG("部分参照の ID を使い切った", "view identifiers exhausted"));
        }
        Binding frame{
            list,     array,   static_cast<std::size_t>(start), static_cast<std::size_t>(count),
            view.id_, current_};
        current_ = &frame;
        body(view);
        return true;
    }

    [[nodiscard]] std::int32_t size(std::source_location loc) const {
        return static_cast<std::int32_t>(binding(loc).count);
    }

    template <Integer I>
    [[nodiscard]] std::conditional_t<std::is_same_v<T, bool>, bool, const T&>
    get(I index, std::source_location loc = std::source_location::current()) const {
        const auto& frame = binding(loc);
        const auto i = offset(frame, index, loc);
        if (frame.list) {
            return frame.list->get(i, loc);
        }
        return frame.array[i];
    }

    template <Integer I>
    [[nodiscard]] decltype(auto)
    at_mut(I index, std::source_location loc = std::source_location::current()) const
        requires Writable
    {
        const auto& frame = binding(loc);
        const auto i = offset(frame, index, loc);
        if constexpr (std::is_same_v<T, bool>) {
            return Bit{frame.list, frame.array, i};
        } else {
            return frame.list ? frame.list->at_mut(i, loc) : frame.array[i];
        }
    }
};

template <typename T, bool Writable>
[[nodiscard]] std::int32_t len(RangeView<T, Writable> view,
                               std::source_location loc = std::source_location::current()) {
    return view.size(loc);
}

template <typename T, typename F>
bool with_slice(const List<T>& values, std::int32_t start, std::int32_t count, F&& body) {
    const List<T> snapshot = values;
    return RangeView<T, false>::visit(&snapshot, nullptr, snapshot.size(), start, count, body);
}

template <typename T, typename F>
bool with_span(List<T>& values, std::int32_t start, std::int32_t count, F&& body) {
    // 要素のアドレスを保持しない。書き込み時だけ at_mut が COW を行う。
    return RangeView<T, true>::visit(&values, nullptr, values.size(), start, count, body);
}

template <typename T, std::size_t N, typename F>
bool with_slice(const Array<T, N>& values, std::int32_t start, std::int32_t count, F&& body) {
    return RangeView<T, false>::visit(nullptr, values.as_ptr(), N, start, count, body);
}

template <typename T, std::size_t N, typename F>
bool with_span(Array<T, N>& values, std::int32_t start, std::int32_t count, F&& body) {
    return RangeView<T, true>::visit(nullptr, values.as_mut_ptr(), N, start, count, body);
}

} // namespace kirx::rt
