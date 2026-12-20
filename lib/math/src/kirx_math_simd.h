#pragma once

#include <cstddef>
#include <cstdlib>
#include <string_view>

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#define KIRX_MATH_X86
#include <immintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#define KIRX_MATH_NEON
#include <arm_neon.h>
#endif

namespace kirx_math {
using Kernel = void (*)(const float*, float*, int);

// count is the number of complete xyzw tuples. The matrix never aliases p.
inline void scalar(const float* m, float* p, int count) {
    for (int i = 0; i < count; ++i, p += 4) {
        const float x = p[0], y = p[1], z = p[2], w = p[3];
        for (int r = 0; r < 4; ++r) {
            p[r] = m[r] * x + m[r + 4] * y + m[r + 8] * z + m[r + 12] * w;
        }
    }
}

#ifdef KIRX_MATH_X86
__attribute__((target("sse2"))) inline void sse2(const float* m, float* p, int count) {
    const auto a = _mm_loadu_ps(m), b = _mm_loadu_ps(m + 4);
    const auto c = _mm_loadu_ps(m + 8), d = _mm_loadu_ps(m + 12);
    for (int i = 0; i < count; ++i, p += 4) {
        const auto v = _mm_loadu_ps(p);
        auto result = _mm_mul_ps(a, _mm_shuffle_ps(v, v, 0x00));
        result = _mm_add_ps(result, _mm_mul_ps(b, _mm_shuffle_ps(v, v, 0x55)));
        result = _mm_add_ps(result, _mm_mul_ps(c, _mm_shuffle_ps(v, v, 0xaa)));
        result = _mm_add_ps(result, _mm_mul_ps(d, _mm_shuffle_ps(v, v, 0xff)));
        _mm_storeu_ps(p, result);
    }
}

// Each 128-bit lane holds an independent vector, so no cross-lane shuffle is needed.
__attribute__((target("avx"))) inline void avx(const float* m, float* p, int count) {
    const auto a = _mm256_set_m128(_mm_loadu_ps(m), _mm_loadu_ps(m));
    const auto b = _mm256_set_m128(_mm_loadu_ps(m + 4), _mm_loadu_ps(m + 4));
    const auto c = _mm256_set_m128(_mm_loadu_ps(m + 8), _mm_loadu_ps(m + 8));
    const auto d = _mm256_set_m128(_mm_loadu_ps(m + 12), _mm_loadu_ps(m + 12));
    for (; count >= 2; count -= 2, p += 8) {
        const auto v = _mm256_loadu_ps(p);
        auto result = _mm256_mul_ps(a, _mm256_permute_ps(v, 0x00));
        result = _mm256_add_ps(result, _mm256_mul_ps(b, _mm256_permute_ps(v, 0x55)));
        result = _mm256_add_ps(result, _mm256_mul_ps(c, _mm256_permute_ps(v, 0xaa)));
        result = _mm256_add_ps(result, _mm256_mul_ps(d, _mm256_permute_ps(v, 0xff)));
        _mm256_storeu_ps(p, result);
    }
    if (count) {
        scalar(m, p, 1);
    }
}
#elif defined(KIRX_MATH_NEON)
inline void neon(const float* m, float* p, int count) {
    const auto a = vld1q_f32(m), b = vld1q_f32(m + 4);
    const auto c = vld1q_f32(m + 8), d = vld1q_f32(m + 12);
    for (int i = 0; i < count; ++i, p += 4) {
        const auto v = vld1q_f32(p);
        auto result = vmulq_laneq_f32(a, v, 0);
        result = vaddq_f32(result, vmulq_laneq_f32(b, v, 1));
        result = vaddq_f32(result, vmulq_laneq_f32(c, v, 2));
        result = vaddq_f32(result, vmulq_laneq_f32(d, v, 3));
        vst1q_f32(p, result);
    }
}
#endif

struct Dispatch {
    Kernel run = scalar;
    int id = 0;
};

inline Dispatch select_kernel(std::string_view mode) {
#ifdef KIRX_MATH_X86
    // These builtins also check OS support for saving the AVX register state.
    if ((mode == "auto" || mode == "avx" || (mode == "avx2" && __builtin_cpu_supports("avx2"))) &&
        __builtin_cpu_supports("avx")) {
        return {avx, 2};
    }
    if ((mode == "auto" || mode == "sse2" ||
         (mode == "sse4.1" && __builtin_cpu_supports("sse4.1"))) &&
        __builtin_cpu_supports("sse2")) {
        return {sse2, 1};
    }
#elif defined(KIRX_MATH_NEON)
    if (mode == "auto" || mode == "neon") {
        return {neon, 3};
    }
#else
    (void)mode;
#endif
    return {};
}

inline Dispatch current() {
    static const Dispatch selected = [] {
        const char* mode = std::getenv("KIRX_MATH_SIMD");
        return select_kernel(mode ? mode : "auto");
    }();
    return selected;
}

inline int selected_backend() {
    return current().id;
}

inline void transform(const float* m, float* p, int count) {
    current().run(m, p, count);
}
} // namespace kirx_math

#undef KIRX_MATH_X86
#undef KIRX_MATH_NEON
