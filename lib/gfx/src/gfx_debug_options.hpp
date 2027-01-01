#pragma once

#include "gfx_vulkan_loader.h"

#include <cstdlib>
#include <cstring>

// ウィンドウ用のインスタンスを作る前に確認する。
// 通常の実行では Vulkan のローダーや拡張を追加で初期化しない。
inline bool kirx_gfx_debug_requested() noexcept {
    const char* value = std::getenv("KIRX_GPU_DEBUG");
    return value != nullptr && std::strcmp(value, "1") == 0;
}

inline bool kirx_gfx_debug_labels_supported() noexcept {
    if (!kirx_gfx_debug_requested() || !kirx_gfx_vulkan_load()) {
        return false;
    }
    return kirx_gfx_vulkan_has_instance_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME) != 0;
}
