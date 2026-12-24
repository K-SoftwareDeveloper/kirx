#pragma once

#include <cstdint>

namespace kirx_image {
struct Info {
    std::int32_t width;
    std::int32_t height;
    std::int32_t channels;
    std::int32_t hdr;
};

bool inspect(const std::uint8_t* data, std::int32_t size, Info* result) noexcept;
bool read_rgba8(const std::uint8_t* data, std::int32_t size, std::uint8_t* output,
                std::int32_t capacity, std::int32_t width, std::int32_t height) noexcept;
bool read_rgba32f(const std::uint8_t* data, std::int32_t size, float* output, std::int32_t capacity,
                  std::int32_t width, std::int32_t height) noexcept;
} // namespace kirx_image
