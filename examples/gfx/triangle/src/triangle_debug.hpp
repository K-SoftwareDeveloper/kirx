#pragma once

#include "gfx_debug.hpp"
#include "gfx_debug_options.hpp"

#include <cstdio>
#include <optional>

// このサンプルは 1 つのデバイスを描画スレッドで使用する。
// イベントはコマンドバッファの記録中に閉じる。
namespace kirx_triangle_debug {
inline thread_local std::optional<kirx_gfx_debug::Debug> debug;
inline thread_local std::optional<kirx_gfx_debug::Debug::Event> event;
} // namespace kirx_triangle_debug

inline bool kirx_triangle_debug_init(VkDevice device) {
    using namespace kirx_triangle_debug;
    event.reset();
    debug.reset();
    if (!kirx_gfx_debug_requested()) {
        return false;
    }
    if (kirx_gfx_debug_labels_supported()) {
        debug.emplace(device, true);
        if (debug->available()) {
            return true;
        }
        debug.reset();
    }
    std::fputs("VK_EXT_debug_utils is unavailable; GPU labels disabled\n", stderr);
    return false;
}

inline void kirx_triangle_debug_name(VkPipeline pipeline) {
    const auto& debug = kirx_triangle_debug::debug;
    if (debug && debug->name(VK_OBJECT_TYPE_PIPELINE, pipeline, "Triangle pipeline") != VK_SUCCESS) {
        std::fputs("Cannot name the triangle pipeline\n", stderr);
    }
}

inline void kirx_triangle_debug_begin(VkCommandBuffer commands) {
    using namespace kirx_triangle_debug;
    if (debug) {
        event.emplace(*debug, commands, "Triangle pass");
    }
}

inline void kirx_triangle_debug_end() {
    kirx_triangle_debug::event.reset();
}

inline void kirx_triangle_debug_shutdown() {
    kirx_triangle_debug::event.reset();
    kirx_triangle_debug::debug.reset();
}
