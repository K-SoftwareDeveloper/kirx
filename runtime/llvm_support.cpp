// C ABI helpers for operations whose observable behavior must match the C++ backend.
#include "kirx/format.hpp"
#include "kirx/panic.hpp"

#include <cstdio>

namespace {
template <class T>
void print_float(T value) {
    std::array<char, kirx::rt::detail::kFloatBufferSize> buffer{};
    const auto text = kirx::rt::detail::float_text(value, buffer);
    std::fwrite(text.data(), 1, text.size(), stdout);
}
} // namespace

extern "C" void kirx_print_f32(float value) {
    print_float(value);
}

extern "C" void kirx_print_f64(double value) {
    print_float(value);
}

extern "C" [[noreturn]] void kirx_div_zero(int remainder, const char* path, std::uint32_t line) {
    if (remainder != 0) {
        kirx::rt::panic_at(KIRX_MSG("0 で割った余りを求めた", "remainder by zero"), path, line);
    }
    kirx::rt::panic_at(KIRX_MSG("0 で割った", "division by zero"), path, line);
}

extern "C" [[noreturn]] void kirx_array_bounds(int negative, const char* path, std::uint32_t line) {
    if (negative != 0) {
        kirx::rt::panic_at(KIRX_MSG("配列の添字が負の数", "array index is negative"), path, line);
    }
    kirx::rt::panic_at(KIRX_MSG("配列の添字が範囲外", "array index out of range"), path, line);
}
