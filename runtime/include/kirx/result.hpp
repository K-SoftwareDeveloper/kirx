// Result<T, E>（std::expected<T, E>）と T?（std::optional<T>）の値を取り出す関数
// （docs/spec.md §13）。
//
// 取り出せないとき（Err / null のとき）は panic する。panic の位置は呼び出し元（生成コードは
// `#line` で .kirx の行を指している）。
// 最終使用と判定された値と一時値は右辺値のオーバーロードで中身を移す。
#pragma once

#include "kirx/lang.hpp"
#include "kirx/panic.hpp"
#include "kirx/string.hpp"

#include <expected>
#include <optional>
#include <source_location>
#include <type_traits>
#include <utility>

namespace kirx::rt {

template <typename T, typename E>
[[nodiscard]] bool is_ok(const std::expected<T, E>& r) noexcept {
    return r.has_value();
}

template <typename T, typename E>
[[nodiscard]] bool is_err(const std::expected<T, E>& r) noexcept {
    return !r.has_value();
}

// Ok の値。Err なら panic。
template <typename T, typename E>
T unwrap(const std::expected<T, E>& r,
         const std::source_location loc = std::source_location::current()) {
    if (!r.has_value()) {
        panic(KIRX_MSG("Err の値に unwrap() を呼んだ", "called unwrap() on an Err value"), loc);
    }
    if constexpr (!std::is_void_v<T>) {
        return *r;
    }
}

template <typename T, typename E>
T unwrap(std::expected<T, E>&& r,
         const std::source_location loc = std::source_location::current()) {
    if (!r.has_value()) {
        panic(KIRX_MSG("Err の値に unwrap() を呼んだ", "called unwrap() on an Err value"), loc);
    }
    if constexpr (!std::is_void_v<T>) {
        return *std::move(r);
    }
}

// Err の値。Ok なら panic。
template <typename T, typename E>
E unwrap_err(const std::expected<T, E>& r,
             const std::source_location loc = std::source_location::current()) {
    if (r.has_value()) {
        panic(KIRX_MSG("Ok の値に unwrap_err() を呼んだ", "called unwrap_err() on an Ok value"),
              loc);
    }
    return r.error();
}

template <typename T, typename E>
E unwrap_err(std::expected<T, E>&& r,
             const std::source_location loc = std::source_location::current()) {
    if (r.has_value()) {
        panic(KIRX_MSG("Ok の値に unwrap_err() を呼んだ", "called unwrap_err() on an Ok value"),
              loc);
    }
    return std::move(r).error();
}

// Ok の値。Err なら message を表示して panic。
template <typename T, typename E>
T expect(const std::expected<T, E>& r, const String& message,
         const std::source_location loc = std::source_location::current()) {
    if (!r.has_value()) {
        panic(message.view(), loc);
    }
    if constexpr (!std::is_void_v<T>) {
        return *r;
    }
}

template <typename T, typename E>
T expect(std::expected<T, E>&& r, const String& message,
         const std::source_location loc = std::source_location::current()) {
    if (!r.has_value()) {
        panic(message.view(), loc);
    }
    if constexpr (!std::is_void_v<T>) {
        return *std::move(r);
    }
}

// Ok の値。Err なら fallback。引数は呼び出し時に評価される。
template <typename T, typename E>
[[nodiscard]] T unwrap_or(const std::expected<T, E>& r, T fallback) {
    if (r.has_value()) {
        return *r;
    }
    return fallback;
}

template <typename T, typename E>
[[nodiscard]] T unwrap_or(std::expected<T, E>&& r, T fallback) {
    if (r.has_value()) {
        return *std::move(r);
    }
    return fallback;
}

// 中の値。null なら panic。
template <typename T>
T unwrap(const std::optional<T>& o,
         const std::source_location loc = std::source_location::current()) {
    if (!o.has_value()) {
        panic(KIRX_MSG("null の値に unwrap() を呼んだ", "called unwrap() on a null value"), loc);
    }
    return *o;
}

template <typename T>
T unwrap(std::optional<T>&& o,
         const std::source_location loc = std::source_location::current()) {
    if (!o.has_value()) {
        panic(KIRX_MSG("null の値に unwrap() を呼んだ", "called unwrap() on a null value"), loc);
    }
    return *std::move(o);
}

// 中の値。null なら message を表示して panic。
template <typename T>
T expect(const std::optional<T>& o, const String& message,
         const std::source_location loc = std::source_location::current()) {
    if (!o.has_value()) {
        panic(message.view(), loc);
    }
    return *o;
}

template <typename T>
T expect(std::optional<T>&& o, const String& message,
         const std::source_location loc = std::source_location::current()) {
    if (!o.has_value()) {
        panic(message.view(), loc);
    }
    return *std::move(o);
}

} // namespace kirx::rt
