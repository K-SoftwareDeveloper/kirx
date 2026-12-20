// 辞書 `Map<K, V>` と集合 `Set<T>`（docs/spec.md §3、docs/tech-stack.md のランタイムの表）。
//
// - List と同じく値型として振る舞う。コピーは中身を共有するだけで、書き換えるときに、ほかと共有
//   していれば先に複製する（Copy-on-Write）。
// - 今は std::map / std::set を包む。キーの小さい順に並ぶので、順に取り出す順番は実行ごとに
//   変わらない（性能は後で改善する。docs/tech-stack.md）。
// - キーがないときに `m[k]` で読むと panic。
#pragma once

#include "kirx/lang.hpp"
#include "kirx/list.hpp"
#include "kirx/panic.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <source_location>
#include <utility>

namespace kirx::rt {

template <typename K, typename V>
class Map {
public:
    Map() = default;

    // 同じキーが 2 回あれば、後ろの値を使う。
    Map(std::initializer_list<std::pair<K, V>> entries) {
        for (const auto& [key, value] : entries) {
            set(key, value);
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return data_ ? data_->size() : 0; }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    // `m[k]` で読む。キーがなければ panic。
    [[nodiscard]] const V& get(const K& key,
                               std::source_location loc = std::source_location::current()) const {
        if (data_) {
            if (const auto it = data_->find(key); it != data_->end()) {
                return it->second;
            }
        }
        panic(KIRX_MSG("辞書にキーがない", "key not found in map"), loc);
    }

    // `m[k]` を書き換えるための参照（`m[k] += 1` など）。キーがなければ panic。ほかと共有して
    // いれば先に複製する。返した参照は、この辞書を次に書き換えるまで有効。
    [[nodiscard]] V& at_mut(const K& key,
                            std::source_location loc = std::source_location::current()) {
        if (!contains(key)) {
            panic(KIRX_MSG("辞書にキーがない", "key not found in map"), loc);
        }
        return mutable_data().find(key)->second;
    }

    // `m.get(k)`: キーがなければ値なし。
    [[nodiscard]] std::optional<V> find(const K& key) const {
        if (data_) {
            if (const auto it = data_->find(key); it != data_->end()) {
                return it->second;
            }
        }
        return std::nullopt;
    }

    // `m[k] = v`: キーがなければ加え、あれば値を置き換える。入れた値を返す（この辞書を次に
    // 書き換えるまで有効）。
    V& set(K key, V value) {
        return mutable_data().insert_or_assign(std::move(key), std::move(value)).first->second;
    }

    [[nodiscard]] bool contains(const K& key) const { return data_ && data_->contains(key); }

    // キーを取り除く。あれば true。
    bool remove(const K& key) {
        if (!contains(key)) {
            return false;
        }
        mutable_data().erase(key);
        return true;
    }

    void clear() noexcept { data_.reset(); }

    // キーのリスト（小さい順）。
    [[nodiscard]] List<K> keys() const {
        List<K> result;
        if (data_) {
            for (const auto& entry : *data_) {
                result.push(entry.first);
            }
        }
        return result;
    }

    // 値のリスト（キーの小さい順）。
    [[nodiscard]] List<V> values() const {
        List<V> result;
        if (data_) {
            for (const auto& entry : *data_) {
                result.push(entry.second);
            }
        }
        return result;
    }

    // other と中身を共有しているなら true（テスト用）。
    [[nodiscard]] bool shares_buffer_with(const Map& other) const noexcept {
        return data_ != nullptr && data_ == other.data_;
    }

private:
    std::map<K, V>& mutable_data() {
        if (!data_) {
            data_ = std::make_shared<std::map<K, V>>();
        } else if (data_.use_count() > 1) {
            data_ = std::make_shared<std::map<K, V>>(*data_);
            detail::map_cow.record(size() * sizeof(typename std::map<K, V>::value_type));
        }
        return *data_;
    }

    std::shared_ptr<std::map<K, V>> data_;
};

template <typename T>
class Set {
public:
    Set() = default;

    Set(std::initializer_list<T> items) {
        for (const T& item : items) {
            insert(item);
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return data_ ? data_->size() : 0; }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    [[nodiscard]] bool contains(const T& value) const { return data_ && data_->contains(value); }

    // 値を加える。なかったら true。
    bool insert(T value) {
        if (contains(value)) {
            return false;
        }
        mutable_data().insert(std::move(value));
        return true;
    }

    // 値を取り除く。あったら true。
    bool remove(const T& value) {
        if (!contains(value)) {
            return false;
        }
        mutable_data().erase(value);
        return true;
    }

    void clear() noexcept { data_.reset(); }

    // 要素のリスト（小さい順）。
    [[nodiscard]] List<T> items() const {
        List<T> result;
        if (data_) {
            for (const T& item : *data_) {
                result.push(item);
            }
        }
        return result;
    }

    // other と中身を共有しているなら true（テスト用）。
    [[nodiscard]] bool shares_buffer_with(const Set& other) const noexcept {
        return data_ != nullptr && data_ == other.data_;
    }

private:
    std::set<T>& mutable_data() {
        if (!data_) {
            data_ = std::make_shared<std::set<T>>();
        } else if (data_.use_count() > 1) {
            data_ = std::make_shared<std::set<T>>(*data_);
            detail::set_cow.record(size() * sizeof(typename std::set<T>::value_type));
        }
        return *data_;
    }

    std::shared_ptr<std::set<T>> data_;
};

// 要素の数（`m.len` / `s.len`）。i32 に収まらなければ panic。
template <typename K, typename V>
[[nodiscard]] std::int32_t len(const Map<K, V>& map,
                               std::source_location loc = std::source_location::current()) {
    if (map.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        panic(KIRX_MSG("長さが int に収まらない", "length does not fit in int"), loc);
    }
    return static_cast<std::int32_t>(map.size());
}

template <typename T>
[[nodiscard]] std::int32_t len(const Set<T>& set,
                               std::source_location loc = std::source_location::current()) {
    if (set.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        panic(KIRX_MSG("長さが int に収まらない", "length does not fit in int"), loc);
    }
    return static_cast<std::int32_t>(set.size());
}

} // namespace kirx::rt
