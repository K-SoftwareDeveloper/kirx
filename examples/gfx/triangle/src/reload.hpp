#pragma once

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <system_error>

inline bool kirx_triangle_reload_enabled() noexcept {
    const char* value = std::getenv("KIRX_HOT_RELOAD");
    return value && std::string_view{value} == "1";
}

// 描画スレッドから呼ぶ。書き込み途中のファイルは次の確認まで待つ。
inline bool kirx_triangle_changed() {
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    using Stamp = std::array<fs::file_time_type, 3>;
    static Clock::time_point next{};
    static Stamp observed{};
    static Stamp accepted{};
    static bool initialized = false;
    const auto now = Clock::now();
    if (now < next) { return false; }
    next = now + std::chrono::milliseconds{250};
    constexpr std::array paths{"shaders/triangle.vert.spv", "shaders/triangle.frag.spv",
                               "background.rgb"};
    Stamp current{};
    for (std::size_t i = 0; i < paths.size(); ++i) {
        std::error_code error;
        current[i] = fs::last_write_time(paths[i], error);
        if (error) { current[i] = fs::file_time_type::min(); }
    }
    if (!initialized) {
        initialized = true;
        observed = current;
        accepted = current;
        return true;
    }
    if (current != observed) {
        observed = current;
        return false;
    }
    if (current == accepted) { return false; }
    accepted = current;
    return true;
}
