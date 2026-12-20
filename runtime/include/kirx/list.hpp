// リスト `List<T>`（docs/spec.md §5.2、docs/tech-stack.md のランタイムの表）。
//
// - 値型として振る舞う。コピーは要素のバッファを共有するだけで、書き換えるときに、ほかと共有して
//   いれば先に複製する（Copy-on-Write）。共有の数は std::shared_ptr のアトミックな参照カウント。
// - 添字が範囲外なら panic。
// - 今は std::vector を包むだけ（性能は後で改善する。docs/tech-stack.md）。
#pragma once

#include "kirx/allocator.hpp"
#include "kirx/arena.hpp"
#include "kirx/cow.hpp"
#include "kirx/generic.hpp"
#include "kirx/int.hpp"
#include "kirx/lang.hpp"
#include "kirx/panic.hpp"
#include "kirx/string.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <source_location>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace kirx::rt {

template <typename T>
using ListVector = std::vector<T, detail::ListAllocator<T>>;

namespace detail {

// List の要素のバッファ。要素を前から順に破棄する（std::vector の要素を破棄する順番は標準
// ライブラリで違う。libstdc++ は前から、libc++ は後ろから）。kirx では、リストの要素は前から
// 破棄する（デストラクタの出力の順番がどの OS でも同じになるように）。
template <typename T>
struct ListItems : ListVector<T> {
    using Base = ListVector<T>;
    using Base::Base;
    ListItems() = default;

    explicit ListItems(ListVector<T>&& items) noexcept : ListVector<T>(std::move(items)) {}

    template <typename A>
    explicit ListItems(std::vector<T, A>&& items)
        : ListVector<T>(std::make_move_iterator(items.begin()),
                        std::make_move_iterator(items.end())) {}

    ListItems(const ListItems&) = default;
    ListItems(ListItems&&) noexcept = default;
    ListItems& operator=(const ListItems&) = default;
    ListItems& operator=(ListItems&&) noexcept = default;

    ~ListItems() { drop_elements(); }

    void drop_elements() {
        if constexpr (!std::is_trivially_destructible_v<T> && std::is_move_constructible_v<T>) {
            // 前から順に一時変数へ移して破棄する。移した後の値（残った殻）のデストラクタは
            // 何もしない（kirx の値は、所有権を移した後では後始末をしない）
            for (T& item : *this) {
                [[maybe_unused]] const T dead{std::move(item)};
            }
        }
    }
};

} // namespace detail

// List の要素を順に移して作るコンストラクタの印。
struct FromValues {};

inline constexpr FromValues from_values{};

template <typename T>
class List {
public:
    List() = default;

    List(std::initializer_list<T> items)
        : data_(items.size() == 0 ? nullptr : std::make_shared<detail::ListItems<T>>(items)) {}

    // 要素を順に移して作る（`List<T>{from_values, a, b}`。コピーできない要素のリストのリテラル）。
    // 波かっこの初期化なので、要素は書いた順に評価される。
    template <typename... Items>
    explicit List(FromValues /*tag*/, Items&&... items) {
        if constexpr (sizeof...(Items) > 0) {
            data_ = std::make_shared<detail::ListItems<T>>();
            data_->reserve(sizeof...(Items));
            (data_->push_back(std::forward<Items>(items)), ...);
        }
    }

    template <typename A>
    explicit List(std::vector<T, A> items)
        : data_(items.empty() ? nullptr
                              : std::make_shared<detail::ListItems<T>>(std::move(items))) {}

    [[nodiscard]] std::size_t size() const noexcept { return data_ ? data_->size() : 0; }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    // i 番目の要素を読む。範囲外なら panic。
    template <Integer I>
    [[nodiscard]] typename ListVector<T>::const_reference
    get(I index, std::source_location loc = std::source_location::current()) const {
        const std::size_t i = checked_index(index, loc);
        // vector<bool> reads by value and writes through a proxy.
        // 添字は checked_index で確かめてある
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        return std::as_const(*data_)[i];
    }

    // i 番目の要素を書き換えるための参照。範囲外なら panic。ほかと共有していれば先に複製する。
    // 返した参照は、このリストを次に書き換えるまで有効。
    template <Integer I>
    [[nodiscard]] typename ListVector<T>::reference
    at_mut(I index, std::source_location loc = std::source_location::current()) {
        const std::size_t i = checked_index(index, loc);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        return mutable_data()[i];
    }

    void push(T value) { mutable_data().push_back(std::move(value)); }

    // 要素の並びの先頭（空なら nullptr）。as_mut_ptr はほかと共有していれば先に複製する。
    [[nodiscard]] const T* as_ptr() const noexcept { return begin(); }

    [[nodiscard]] T* as_mut_ptr() { return empty() ? nullptr : mutable_data().data(); }

    // 最後の要素を取り除いて返す。空なら panic。
    T pop(std::source_location loc = std::source_location::current()) {
        if (empty()) {
            panic(KIRX_MSG("空のリストから pop しようとした", "pop from an empty list"), loc);
        }
        auto& items = mutable_data();
        T value = std::move(items.back());
        items.pop_back();
        return value;
    }

    // 空のリストだけが設定を変更できる。失敗時は変更しない。
    bool set_allocator(std::int32_t id, std::int32_t alignment) {
        if (!empty() || alignment <= 0 ||
            !std::has_single_bit(static_cast<std::uint32_t>(alignment))) {
            return false;
        }
        detail::ListAllocator<T> allocator;
        if (id != 0) {
            allocator.owner.resource = id < 0 ? detail::ArenaScope::find(id) : Allocators::find(id);
            if (!allocator.owner.resource) {
                return false;
            }
        }
        allocator.alignment = static_cast<std::size_t>(alignment);
        data_ = std::make_shared<detail::ListItems<T>>(allocator);
        return true;
    }

    [[nodiscard]] std::int32_t
    capacity(std::source_location loc = std::source_location::current()) const {
        const auto n = data_ ? data_->capacity() : 0;
        if (n > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
            panic(KIRX_MSG("容量が int に収まらない", "capacity does not fit in int"), loc);
        }
        return static_cast<std::int32_t>(n);
    }

    bool reserve(std::int32_t count) {
        if (count < 0) {
            return false;
        }
        const auto n = static_cast<std::size_t>(count);
        if (n > size() && (!data_ || data_.use_count() > 1 || n > data_->capacity())) {
            // COW で分離しても、すでに予約した容量は縮めない。
            const auto target = data_ ? std::max(n, data_->capacity()) : n;
            if constexpr (std::is_copy_constructible_v<T>) {
                if (data_.use_count() > 1) {
                    // 旧サイズで複製してから拡張すると、領域を二度確保してしまう。
                    auto fresh = std::make_shared<detail::ListItems<T>>(data_->get_allocator());
                    fresh->reserve(target);
                    for (const auto& item : std::as_const(*data_)) {
                        fresh->push_back(item);
                    }
                    record_copy();
                    data_ = std::move(fresh);
                    return true;
                }
            }
            mutable_data().reserve(target);
        }
        return true;
    }

    void clear_keep_capacity() {
        if (!data_) {
            return;
        }
        if (data_.use_count() > 1) {
            // 共有元には触れず、捨てる要素をコピーせずに同じ容量を確保する。
            auto fresh = std::make_shared<detail::ListItems<T>>(data_->get_allocator());
            fresh->reserve(data_->capacity());
            data_ = std::move(fresh);
            return;
        }
        data_->drop_elements();
        data_->clear();
    }

    void clear() noexcept {
        if (data_) {
            auto allocator = data_->get_allocator();
            if (allocator.owner.resource || allocator.alignment != 1) {
                data_ = std::make_shared<detail::ListItems<T>>(allocator);
                return;
            }
            data_.reset();
        }
    }

    [[nodiscard]] bool contains(const T& value) const {
        return data_ && std::ranges::any_of(*data_, [&](const T& item) { return eq(item, value); });
    }

    // 範囲 for で要素を読む（読む間に書き換えても、読んでいるバッファは変わらない）。
    [[nodiscard]] const T* begin() const noexcept { return !empty() ? data_->data() : nullptr; }

    [[nodiscard]] const T* end() const noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        return !empty() ? data_->data() + data_->size() : nullptr;
    }

    // other と要素のバッファを共有しているなら true（テスト用）。
    [[nodiscard]] bool shares_buffer_with(const List& other) const noexcept {
        return data_ != nullptr && data_ == other.data_;
    }

    static std::optional<List> aligned_buffer(std::int32_t count, std::int32_t alignment,
                                              std::int32_t id) {
        List result;
        if (count < 0 || !result.set_allocator(id, alignment)) {
            return std::nullopt;
        }
        result.data_->resize(static_cast<std::size_t>(count));
        return result;
    }

private:
    template <Integer I>
    std::size_t checked_index(I index, std::source_location loc) const {
        if constexpr (std::is_signed_v<I>) {
            if (index < 0) {
                panic(KIRX_MSG("リストの添字が負の数", "list index is negative"), loc);
            }
        }
        if (static_cast<std::uint64_t>(index) >= size()) {
            panic(KIRX_MSG("リストの添字が範囲外", "list index out of range"), loc);
        }
        return static_cast<std::size_t>(index);
    }

    void record_copy() const noexcept {
        const auto n = static_cast<std::uint64_t>(size());
        detail::list_cow.record(std::is_same_v<T, bool> ? (n + 7) / 8 : n * sizeof(T));
    }

    // 書き換えるためのバッファ。ほかと共有していれば複製する。
    detail::ListItems<T>& mutable_data() {
        if (!data_) {
            data_ = std::make_shared<detail::ListItems<T>>();
        } else if (data_.use_count() > 1) {
            // コピーできない要素のリストは、意味解析でコピーしないことを確かめてあるので共有しない
            if constexpr (std::is_copy_constructible_v<T>) {
                data_ = std::make_shared<detail::ListItems<T>>(*data_);
                record_copy();
            }
        }
        return *data_;
    }

    std::shared_ptr<detail::ListItems<T>> data_;
};

// リストの要素の数（`xs.len`）。i32 に収まらなければ panic。
template <typename T>
[[nodiscard]] std::int32_t len(const List<T>& list,
                               std::source_location loc = std::source_location::current()) {
    if (list.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        panic(KIRX_MSG("長さが int に収まらない", "length does not fit in int"), loc);
    }
    return static_cast<std::int32_t>(list.size());
}

// --- 関数を受け取るメソッド（`xs.map(f)` など）------------------------------------------
// f はラムダ（C++ のラムダ）か std::function。どれも xs を書き換えず、新しい値を返す。
// 結果の要素の型 U は、テンプレート引数で明示する（コード生成が決めた型）。

// `xs.map(f)`: 各要素に f を適用した新しいリスト。
template <typename U, typename T, typename F>
[[nodiscard]] List<U> list_map(const List<T>& xs, F&& f) {
    ListVector<U> out;
    out.reserve(xs.size());
    for (const T& x : xs) {
        out.push_back(f(x));
    }
    return List<U>{std::move(out)};
}

// `xs.filter(f)`: f が true を返す要素だけの新しいリスト。
template <typename T, typename F>
[[nodiscard]] List<T> list_filter(const List<T>& xs, F&& f) {
    ListVector<T> out;
    for (const T& x : xs) {
        if (f(x)) {
            out.push_back(x);
        }
    }
    return List<T>{std::move(out)};
}

// `xs.reduce(init, f)`: init から始めて、acc = f(acc, x) を先頭の要素から順に適用した値。
template <typename U, typename T, typename F>
[[nodiscard]] U list_reduce(const List<T>& xs, U init, F&& f) {
    U acc = std::move(init);
    for (const T& x : xs) {
        acc = f(std::move(acc), x);
    }
    return acc;
}

// `xs.sort()`: 小さい順（`<`）に並べた新しいリスト。等しい要素の順は変えない。
template <typename T>
[[nodiscard]] List<T> list_sort(const List<T>& xs) {
    ListVector<T> out(xs.begin(), xs.end());
    std::ranges::stable_sort(out, [](const T& a, const T& b) { return lt(a, b); });
    return List<T>{std::move(out)};
}

// `xs.sort(less)`: less(a, b) が true なら a を b より前に並べた新しいリスト（安定）。
template <typename T, typename F>
[[nodiscard]] List<T> list_sort_by(const List<T>& xs, F&& less) {
    ListVector<T> out(xs.begin(), xs.end());
    std::ranges::stable_sort(out, [&](const T& a, const T& b) { return less(a, b); });
    return List<T>{std::move(out)};
}

// `xs.find(f)`: f が true を返す最初の要素。なければ値なし。
template <typename T, typename F>
[[nodiscard]] std::optional<T> list_find(const List<T>& xs, F&& f) {
    for (const T& x : xs) {
        if (f(x)) {
            return x;
        }
    }
    return std::nullopt;
}

// `xs.any(f)`: f が true を返す要素があれば true（空なら false）。
template <typename T, typename F>
[[nodiscard]] bool list_any(const List<T>& xs, F&& f) {
    return std::ranges::any_of(xs, [&](const T& x) { return static_cast<bool>(f(x)); });
}

// `xs.all(f)`: すべての要素で f が true を返せば true（空なら true）。
template <typename T, typename F>
[[nodiscard]] bool list_all(const List<T>& xs, F&& f) {
    return std::ranges::all_of(xs, [&](const T& x) { return static_cast<bool>(f(x)); });
}

// `xs.for_each(f)`: 要素ごとに f を呼ぶ。
template <typename T, typename F>
void list_for_each(const List<T>& xs, F&& f) {
    for (const T& x : xs) {
        f(x);
    }
}

// `xs.zip(ys)`: 同じ位置の要素の組のリスト。長さは短い方に合わせる。
template <typename T, typename U>
[[nodiscard]] List<std::tuple<T, U>> list_zip(const List<T>& xs, const List<U>& ys) {
    const std::size_t n = std::min(xs.size(), ys.size());
    ListVector<std::tuple<T, U>> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.emplace_back(xs.get(i), ys.get(i));
    }
    return List<std::tuple<T, U>>{std::move(out)};
}

// `xs.enumerate()`: 添字（0 から）と要素の組のリスト。長さが int に収まらなければ panic。
template <typename T>
[[nodiscard]] List<std::tuple<std::int32_t, T>>
list_enumerate(const List<T>& xs, std::source_location loc = std::source_location::current()) {
    const std::int32_t n = len(xs, loc);
    ListVector<std::tuple<std::int32_t, T>> out;
    out.reserve(xs.size());
    for (std::int32_t i = 0; i < n; ++i) {
        out.emplace_back(i, xs.get(i));
    }
    return List<std::tuple<std::int32_t, T>>{std::move(out)};
}

// s を sep で区切った部分のリスト（`s.split(sep)`）。sep が空なら panic。
// 区切りが続くところや前後は空文字列になる（`"a,,b".split(",")` は ["a", "", "b"]）。
[[nodiscard]] inline List<String>
split(const String& s, const String& sep,
      std::source_location loc = std::source_location::current()) {
    if (sep.empty()) {
        panic(KIRX_MSG("split の区切りが空文字列", "split separator is an empty string"), loc);
    }
    List<String> parts;
    const std::string_view text = s.view();
    std::size_t start = 0;
    while (true) {
        const std::size_t found = text.find(sep.view(), start);
        if (found == std::string_view::npos) {
            parts.push(String{text.substr(start)});
            return parts;
        }
        parts.push(String{text.substr(start, found - start)});
        start = found + sep.size();
    }
}

// s の文字（Unicode スカラ値）のリスト（`s.chars()`）。s は正しい UTF-8 であること
// （kirx の文字列は常にそう）。
[[nodiscard]] inline List<char32_t> chars(const String& s) {
    List<char32_t> result;
    const std::string_view text = s.view();
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text.at(i));
        std::size_t length = 1;
        char32_t cp = lead;
        if (lead >= 0xF0) {
            length = 4;
            cp = lead & 0x07U;
        } else if (lead >= 0xE0) {
            length = 3;
            cp = lead & 0x0FU;
        } else if (lead >= 0xC0) {
            length = 2;
            cp = lead & 0x1FU;
        }
        for (std::size_t k = 1; k < length && i + k < text.size(); ++k) {
            cp = (cp << 6U) | (static_cast<unsigned char>(text.at(i + k)) & 0x3FU);
        }
        result.push(cp);
        i += length;
    }
    return result;
}

// s が part を含むなら true（`s.contains(part)`）。
[[nodiscard]] inline bool contains(const String& s, const String& part) noexcept {
    return s.view().contains(part.view());
}

} // namespace kirx::rt
