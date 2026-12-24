#include "kirx_image.hpp"

#include <cstring>
#include <memory>

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_HDR
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 16384
#define STB_IMAGE_IMPLEMENTATION
#if __has_include(<stb_image.h>)
#include <stb_image.h>
#else
#include <stb/stb_image.h>
#endif

namespace kirx_image {
bool inspect(const std::uint8_t* data, std::int32_t size, Info* result) noexcept {
    if (data == nullptr || size <= 0 || result == nullptr) {
        return false;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    if (stbi_info_from_memory(data, size, &width, &height, &channels) == 0 || width <= 0 ||
        height <= 0 || width > 16384 || height > 16384) {
        return false;
    }
    *result = Info{width, height, channels, stbi_is_hdr_from_memory(data, size)};
    return true;
}

namespace {
bool valid(const std::uint8_t* data, std::int32_t size, const void* output, std::int32_t capacity,
           std::int32_t width, std::int32_t height, bool hdr) noexcept {
    Info info{};
    return output != nullptr && inspect(data, size, &info) && info.width == width &&
           info.height == height && (info.hdr != 0) == hdr &&
           static_cast<std::int64_t>(width) * height * 4 == capacity;
}
} // namespace

bool read_rgba8(const std::uint8_t* data, std::int32_t size, std::uint8_t* output,
                std::int32_t capacity, std::int32_t width, std::int32_t height) noexcept {
    if (!valid(data, size, output, capacity, width, height, false)) {
        return false;
    }
    int w = 0;
    int h = 0;
    int channels = 0;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(data, size, &w, &h, &channels, 4), stbi_image_free);
    if (!pixels || w != width || h != height) {
        return false;
    }
    std::memcpy(output, pixels.get(), static_cast<std::size_t>(capacity));
    return true;
}

bool read_rgba32f(const std::uint8_t* data, std::int32_t size, float* output, std::int32_t capacity,
                  std::int32_t width, std::int32_t height) noexcept {
    if (!valid(data, size, output, capacity, width, height, true)) {
        return false;
    }
    int w = 0;
    int h = 0;
    int channels = 0;
    std::unique_ptr<float, decltype(&stbi_image_free)> pixels(
        stbi_loadf_from_memory(data, size, &w, &h, &channels, 4), stbi_image_free);
    if (!pixels || w != width || h != height) {
        return false;
    }
    std::memcpy(output, pixels.get(), static_cast<std::size_t>(capacity) * sizeof(float));
    return true;
}
} // namespace kirx_image
