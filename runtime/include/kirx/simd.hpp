// std.simd: the KIRX wrapper validates the ranges before borrowing any pointers.
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>

namespace kirx_simd {
inline void copy4(const float* src, std::int32_t start, float* dst, std::int32_t offset) {
    std::memcpy(dst + offset, src + start, 4 * sizeof(float));
}

#if !defined(KIRX_SIMD_SCALAR) && (defined(__clang__) || defined(__GNUC__)) &&                     \
    (defined(__SSE2__) || (defined(__aarch64__) && defined(__ARM_NEON)))
// Only use the baseline ISA of the target. memcpy allows arbitrary float alignment.
using Pack = float __attribute__((vector_size(16)));

inline int vector_width() {
    return 4;
}

template <class Op>
inline void apply(const float* a, const float* b, float* out, Op op) {
    Pack x, y;
    std::memcpy(&x, a, sizeof(x));
    std::memcpy(&y, b, sizeof(y));
    const Pack result = op(x, y);
    std::memcpy(out, &result, sizeof(result));
}
#else
inline int vector_width() {
    return 1;
}

template <class Op>
inline void apply(const float* a, const float* b, float* out, Op op) {
    for (int i = 0; i < 4; ++i) {
        out[i] = op(a[i], b[i]);
    }
}
#endif

inline void add4(const float* a, const float* b, float* out) {
    apply(a, b, out, std::plus<>{});
}

inline void sub4(const float* a, const float* b, float* out) {
    apply(a, b, out, std::minus<>{});
}

inline void mul4(const float* a, const float* b, float* out) {
    apply(a, b, out, std::multiplies<>{});
}

inline void div4(const float* a, const float* b, float* out) {
    apply(a, b, out, std::divides<>{});
}
} // namespace kirx_simd
