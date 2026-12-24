#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace kirx_shader {
// std.process deliberately uses an explicit executable path. Only resolve the two defaults.
inline std::string executable(const std::string& tool) {
    if (tool != "dxc" && tool != "glslc") {
        return tool;
    }
    const char* env = std::getenv("PATH");
    if (!env) {
        return {};
    }
#ifdef _WIN32
    constexpr char delimiter = ';';
    const auto name = tool + ".exe";
#else
    constexpr char delimiter = ':';
    const auto& name = tool;
#endif
    std::string_view paths(env);
    while (!paths.empty()) {
        const auto at = paths.find(delimiter);
        const std::filesystem::path dir(paths.substr(0, at));
        const auto file = dir / name;
        std::error_code ec;
        if (dir.is_absolute() && std::filesystem::is_regular_file(file, ec)
#ifndef _WIN32
            && ::access(file.c_str(), X_OK) == 0
#endif
        )
            return file.string();
        if (at == paths.npos) {
            break;
        }
        paths.remove_prefix(at + 1);
    }
    return {};
}
} // namespace kirx_shader
