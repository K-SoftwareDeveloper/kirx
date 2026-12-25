#pragma once

#include <zstd.h>

#include <cstdint>
#include <limits>
#include <memory>

namespace kirx_zstd {
inline std::int32_t bound(std::int32_t size) noexcept {
    if (size < 0) {
        return -1;
    }
    const auto n = ZSTD_compressBound(static_cast<std::size_t>(size));
    if (ZSTD_isError(n) || n > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        return -1;
    }
    return static_cast<std::int32_t>(n);
}

inline std::int32_t encode(const std::uint8_t* src, std::int32_t size, std::uint8_t* dst,
                           std::int32_t capacity, std::int32_t level) noexcept {
    if (size < 0 || capacity <= 0 || dst == nullptr || (size > 0 && src == nullptr) ||
        level < ZSTD_minCLevel() || level > ZSTD_maxCLevel()) {
        return -1;
    }
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
    if (!context ||
        ZSTD_isError(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, level)) ||
        ZSTD_isError(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1))) {
        return -1;
    }
    const std::uint8_t empty = 0;
    const auto n = ZSTD_compress2(context.get(), dst, static_cast<std::size_t>(capacity),
                                  size == 0 ? &empty : src, static_cast<std::size_t>(size));
    return ZSTD_isError(n) ? -1 : static_cast<std::int32_t>(n);
}

inline std::int32_t decoded_size(const std::uint8_t* src, std::int32_t size,
                                 std::int32_t limit) noexcept {
    if (src == nullptr || size <= 0 || limit < 0) {
        return -1;
    }
    const auto count = static_cast<std::size_t>(size);
    const auto frame = ZSTD_findFrameCompressedSize(src, count);
    if (ZSTD_isError(frame) || frame != count) {
        return -1;
    }
    const auto n = ZSTD_getFrameContentSize(src, count);
    if (n == ZSTD_CONTENTSIZE_ERROR) {
        return -1;
    }
    if (n == ZSTD_CONTENTSIZE_UNKNOWN) {
        return -2;
    }
    if (n > static_cast<unsigned long long>(limit)) {
        return -3;
    }
    return static_cast<std::int32_t>(n);
}

inline bool decode(const std::uint8_t* src, std::int32_t size, std::uint8_t* dst,
                   std::int32_t capacity) noexcept {
    if (src == nullptr || size <= 0 || capacity < 0 || (capacity > 0 && dst == nullptr)) {
        return false;
    }
    std::uint8_t empty = 0;
    const auto n = ZSTD_decompress(capacity == 0 ? &empty : dst, static_cast<std::size_t>(capacity),
                                   src, static_cast<std::size_t>(size));
    return !ZSTD_isError(n) && n == static_cast<std::size_t>(capacity);
}
} // namespace kirx_zstd
