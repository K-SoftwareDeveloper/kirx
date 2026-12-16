// C++ との境界（docs/spec.md §9.2）。`extern cpp` で宣言した C++ の関数を呼ぶラッパー
// （生成コードの <モジュール>.bridge.cpp）が使う。
//
//   to_cpp(x)            kirx の値を C++ の関数に渡す形にする。string は std::string /
//                        std::string_view / const char* のどれとしても渡せるもの（CppString）
//                        にする。整数は C の enum にも渡せるもの（CInt）、生ポインタは指す先の
//                        大きさが同じ型のポインタ（`*u8` → char*、C の enum を指すポインタ
//                        など）にも渡せるもの（CPointer）にする。ほかの値はそのまま渡す。
//   from_cpp<R>(x)       C++ の関数の戻り値を kirx の型 R にする。string は std::string /
//                        std::string_view / const char*（nullptr なら空）から作る。バイトを
//                        指すポインタどうし（char* → `*u8` など）は変換する。
//   cpp_exception(...)   境界まで飛んできた C++ の例外を panic にする（例外のメッセージを
//                        表示する）。
//
// このヘッダ自体は例外を使わない（-fno-exceptions でもコンパイルできる）。
#pragma once

#include "kirx/lang.hpp"
#include "kirx/panic.hpp"
#include "kirx/string.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <new>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace kirx::rt {

// kirx の string を C++ の関数に渡すときの値。C++ の関数の引数の型に合わせて変わる。
class CppString {
public:
    explicit CppString(std::string_view text) : text_(text) {}

    // NOLINTBEGIN(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)
    operator std::string() const& { return text_; }

    operator std::string() && { return std::move(text_); }

    operator std::string_view() const noexcept { return text_; }

    operator const char*() const noexcept { return text_.c_str(); }

    // NOLINTEND(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)

private:
    std::string text_;
};

// 生ポインタを C++ の関数に渡すときの値。指す先の型が違っても、大きさが同じなら（`*u8` と
// `char*`、C の enum を指すポインタと整数を指すポインタなど）その型のポインタとして渡せる。
// const の付け方は元のポインタと同じにして、C++ の const のオーバーロード（`strchr(char*)` と
// `strchr(const char*)`）が曖昧にならないようにする。void* にも渡せる。
template <typename T>
class CPointer {
public:
    explicit CPointer(T* p) noexcept : p_(p) {}

    // NOLINTBEGIN(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)
    operator T*() const noexcept { return p_; }

    template <typename U>
        requires(!std::is_same_v<U, T> && !std::is_void_v<U> && !std::is_function_v<U> &&
                 std::is_const_v<U> == std::is_const_v<T> && sizeof(U) == sizeof(T) &&
                 alignof(U) <= alignof(T))
    operator U*() const noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return reinterpret_cast<U*>(p_);
    }

    operator std::conditional_t<std::is_const_v<T>, const void*, void*>() const noexcept
        requires(!std::is_void_v<T>)
    {
        return p_;
    }

    // NOLINTEND(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)

private:
    T* p_;
};

template <typename T>
inline constexpr bool is_object_pointer_v =
    std::is_pointer_v<T> && !std::is_function_v<std::remove_pointer_t<T>>;

// kirx の整数を C++ の関数に渡すときの値。整数としても、C の enum（`VkFormat` など。
// bindgen は C の enum を整数にする）としても渡せる。
template <typename T>
class CInt {
public:
    explicit constexpr CInt(T value) noexcept : value_(value) {}

    // NOLINTBEGIN(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)
    constexpr operator T() const noexcept { return value_; }

    template <typename E>
        requires std::is_enum_v<E>
    constexpr operator E() const noexcept {
        return static_cast<E>(value_);
    }

    // NOLINTEND(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)

private:
    T value_;
};

template <typename T>
inline constexpr bool is_c_int_v =
    std::is_integral_v<T> && !std::same_as<T, bool> && !std::same_as<T, char32_t>;

template <typename T>
    requires is_c_int_v<std::remove_cvref_t<T>>
[[nodiscard]] constexpr CInt<std::remove_cvref_t<T>> to_cpp(T&& value) noexcept {
    return CInt<std::remove_cvref_t<T>>{value};
}

// C の関数ポインタ（kirx の関数のアドレス）を C++ の関数に渡すときの値。引数の型が C の enum
// などで違っても、呼び出し方（ABI）が同じ関数ポインタとして渡せる。
template <typename F>
class CFunctionPtr {
public:
    explicit CFunctionPtr(F* f) noexcept : f_(f) {}

    // NOLINTBEGIN(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)
    template <typename G>
        requires std::is_function_v<G>
    operator G*() const noexcept {
        // void(*)() を通すと、型の違う関数ポインタへの変換で警告が出ない
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return reinterpret_cast<G*>(reinterpret_cast<void (*)()>(f_));
    }

    // NOLINTEND(cppcoreguidelines-explicit-constructor,google-explicit-constructor,hicpp-explicit-conversions)

private:
    F* f_;
};

template <typename T>
inline constexpr bool is_function_pointer_v =
    std::is_pointer_v<T> && std::is_function_v<std::remove_pointer_t<T>>;

template <typename T>
    requires is_function_pointer_v<std::remove_cvref_t<T>>
[[nodiscard]] CFunctionPtr<std::remove_pointer_t<std::remove_cvref_t<T>>> to_cpp(T&& f) noexcept {
    return CFunctionPtr<std::remove_pointer_t<std::remove_cvref_t<T>>>{f};
}

template <typename T>
    requires is_object_pointer_v<std::remove_cvref_t<T>>
[[nodiscard]] CPointer<std::remove_pointer_t<std::remove_cvref_t<T>>> to_cpp(T&& p) noexcept {
    return CPointer<std::remove_pointer_t<std::remove_cvref_t<T>>>{p};
}

template <typename T>
    requires(!is_c_int_v<std::remove_cvref_t<T>> &&
             !is_function_pointer_v<std::remove_cvref_t<T>> &&
             !is_object_pointer_v<std::remove_cvref_t<T>> &&
             !std::same_as<std::remove_cvref_t<T>, String>)
[[nodiscard]] constexpr T&& to_cpp(T&& value) noexcept {
    return std::forward<T>(value);
}

[[nodiscard]] inline CppString to_cpp(const String& value) {
    return CppString{value.view()};
}

template <typename R, typename T>
[[nodiscard]] R from_cpp(T&& value) {
    using From = std::remove_cvref_t<T>;
    if constexpr (std::same_as<R, String>) {
        if constexpr (std::is_pointer_v<From>) {
            return value == nullptr ? String{} : String{std::string_view{value}};
        } else {
            return String{std::string_view{value}};
        }
    } else if constexpr (is_object_pointer_v<R> && is_object_pointer_v<From> &&
                         !std::is_convertible_v<From, R>) {
        // 指す先の型が違うが大きさの同じポインタ（`const char**` → `**const u8` など）
        static_assert(sizeof(std::remove_pointer_t<R>) == sizeof(std::remove_pointer_t<From>));
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return reinterpret_cast<R>(value);
    } else if constexpr (is_function_pointer_v<R> && is_function_pointer_v<From> &&
                         !std::is_convertible_v<From, R>) {
        // 引数の型が C の enum などで違うが、呼び出し方の同じ関数ポインタ
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return reinterpret_cast<R>(reinterpret_cast<void (*)()>(value));
    } else if constexpr (std::is_arithmetic_v<R> || std::is_pointer_v<R>) {
        return static_cast<R>(value);
    } else {
        return R(std::forward<T>(value));
    }
}

// `p.read_c_string()`: 0 で終わる C の文字列を読む（null なら空文字列）。
template <typename B>
    requires(sizeof(B) == 1)
[[nodiscard]] inline String read_c_string(const B* p) {
    if (p == nullptr) {
        return String{};
    }
    return String{std::string_view{reinterpret_cast<const char*>(p)}}; // NOLINT
}

// C の構造体（extern cpp の struct）のフィールド field を、kirx の型 T として読み書きする。
// 型が同じならそのまま。違っても大きさが同じなら（C の enum と整数、`char*` と `*u8`、
// C の配列と kirx の固定長の配列など）同じ場所を T として指す。
template <typename T, typename F>
[[nodiscard]] constexpr T& c_field(F& field) noexcept {
    if constexpr (std::is_same_v<T, F>) {
        return field;
    } else {
        static_assert(sizeof(T) == sizeof(F) && alignof(T) <= alignof(F),
                      "extern cpp の struct のフィールドの型が C の型と合わない");
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return *std::launder(reinterpret_cast<T*>(&field));
    }
}

template <typename T, typename F>
[[nodiscard]] constexpr const T& c_field(const F& field) noexcept {
    return c_field<T>(const_cast<F&>(field)); // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

// Used by both the native and LLVM C++ wrappers. The LLVM caller has
// explicit path/line data rather than a C++ std::source_location.
[[noreturn]] inline void cpp_exception_at(std::string_view function, const char* what,
                                          std::string_view path, std::uint_least32_t line) noexcept {
    std::string message = KIRX_MSG("C++ の関数 `", "C++ function `");
    message += function;
    message += KIRX_MSG("` が例外を投げた", "` threw an exception");
    if (what != nullptr) {
        message += ": ";
        message += what;
    } else {
        message += KIRX_MSG("（std::exception ではない例外）", " (not a std::exception)");
    }
    panic_at(message, path, line);
}

[[noreturn]] inline void cpp_exception(std::string_view function, const char* what,
                                       std::source_location location) noexcept {
    cpp_exception_at(function, what, location.file_name(), location.line());
}

} // namespace kirx::rt
