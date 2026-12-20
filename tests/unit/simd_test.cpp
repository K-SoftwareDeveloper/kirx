#include "../../lib/math/src/kirx_math_simd.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>

TEST_CASE("SIMD transform handles unaligned inputs and odd tails", "[math]") {
    using namespace kirx_math;
    REQUIRE(select_kernel("scalar").run == scalar);
    REQUIRE(select_kernel("invalid").run == scalar);
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    REQUIRE(select_kernel("sse2").id == 1);
    REQUIRE(select_kernel("auto").id == (__builtin_cpu_supports("avx") ? 2 : 1));
    REQUIRE(select_kernel("neon").run == scalar);
#elif defined(__aarch64__) && defined(__ARM_NEON)
    REQUIRE(select_kernel("auto").id == 3);
    REQUIRE(select_kernel("avx").run == scalar);
#endif
    alignas(32)
        const float matrix[] = {0, 1.2f, -2, 3, 4, 5, 6, 7, 8, 9, 0.1f, 11, 12, 13, 14, 15, 16};
    for (auto mode : {"auto", "scalar", "sse2", "sse4.1", "avx", "avx2", "neon"}) {
        CAPTURE(mode);
        for (int count : {0, 1, 2, 3, 4, 17}) {
            CAPTURE(count);
            alignas(32) std::array<float, 70> data{};
            for (std::size_t i = 0; i < data.size(); ++i) {
                data[i] = static_cast<float>(i) / 7.0f - 3.0f;
            }
            auto expected = data;
            scalar(matrix + 1, expected.data() + 1, count);
            select_kernel(mode).run(matrix + 1, data.data() + 1, count);
            for (std::size_t i = 0; i < data.size(); ++i) {
                if (i == 0 || i > static_cast<std::size_t>(4 * count)) {
                    REQUIRE(data[i] == expected[i]);
                } else {
                    REQUIRE(std::abs(data[i] - expected[i]) < 0.00005f);
                }
            }
        }
    }
}
