// Build from the repository root. See tools/benchmarks/README.md.
#include "../../lib/math/src/kirx_math_simd.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

int main() {
    constexpr int count = 262145;
    const float m[] = {0.81f, 0.33f, -0.4f, 0.01f, -0.2f, 1.15f, 0.4f, 0.0f,
                       0.52f, 0.37f, 1.3f,  -0.1f, 12.7f, -6.3f, 2.5f, 1.0f};
    std::mt19937 rng(199);
    std::vector<float> input(4 * count);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = i % 4 == 3 ? 1.0f : static_cast<float>(rng() % 200001) / 1000.0f - 100.0f;
    }
    std::vector<double> reference(input.size());
    for (std::size_t i = 0; i < input.size(); i += 4) {
        for (std::size_t r = 0; r < 4; ++r) {
            for (std::size_t k = 0; k < 4; ++k) {
                reference[i + r] += static_cast<double>(m[4 * k + r]) * input[i + k];
            }
        }
    }

    auto baseline = input;
    kirx_math::scalar(m, baseline.data(), count);
    auto out = input;
    for (auto name : {"scalar", "sse2", "sse4.1", "avx", "avx2", "neon"}) {
        const auto path = kirx_math::select_kernel(name);
        if (path.id == 0 && std::string_view(name) != "scalar") {
            std::printf("%s unavailable (scalar fallback)\n", name);
            continue;
        }
        std::array<double, 31> times{};
        for (auto& time : times) {
            out = input;
            auto begin = std::chrono::steady_clock::now();
            path.run(m, out.data(), count);
            time =
                std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin)
                    .count() /
                count;
        }
        std::sort(times.begin(), times.end());
        double error = 0, delta = 0;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (!std::isfinite(out[i])) {
                return 1;
            }
            error = std::max(error, std::abs(out[i] - reference[i]));
            delta = std::max(delta, std::abs(static_cast<double>(out[i]) - baseline[i]));
        }
        std::printf("%s %.3f ns/vec4 max_abs_f64=%.6g max_abs_scalar=%.6g\n", name,
                    times[times.size() / 2], error, delta);
        if (error > 0.0001) {
            return 1;
        }
    }
}
