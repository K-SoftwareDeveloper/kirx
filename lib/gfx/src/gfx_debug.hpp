#pragma once

#include <volk.h>

#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace kirx_gfx_debug {

struct Options {
    bool labels = false;
    bool validation = false;
};

// 呼び出し元が所有する配列に、利用可能な拡張とレイヤーを追加する。
// vkCreateInstance が終わるまで配列を保持する。
inline VkResult configure(Options options, std::vector<const char*>& extensions,
                          std::vector<const char*>& layers) {
    if (!vkEnumerateInstanceExtensionProperties || !vkEnumerateInstanceLayerProperties) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (options.labels) {
        std::uint32_t count = 0;
        auto result = vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
        if (result != VK_SUCCESS) { return result; }
        std::vector<VkExtensionProperties> available(count);
        result = vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
        if (result != VK_SUCCESS) { return result; }
        bool found = false;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (std::strcmp(available[i].extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) {
                found = true;
            }
        }
        if (!found) { return VK_ERROR_EXTENSION_NOT_PRESENT; }
    }
    constexpr const char* validation = "VK_LAYER_KHRONOS_validation";
    if (options.validation) {
        std::uint32_t count = 0;
        auto result = vkEnumerateInstanceLayerProperties(&count, nullptr);
        if (result != VK_SUCCESS) { return result; }
        std::vector<VkLayerProperties> available(count);
        result = vkEnumerateInstanceLayerProperties(&count, available.data());
        if (result != VK_SUCCESS) { return result; }
        bool found = false;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (std::strcmp(available[i].layerName, validation) == 0) { found = true; }
        }
        if (!found) { return VK_ERROR_LAYER_NOT_PRESENT; }
    }
    const auto add = [](std::vector<const char*>& list, const char* name) {
        for (const auto* item : list) {
            if (item && std::strcmp(item, name) == 0) { return; }
        }
        list.push_back(name);
    };
    if (options.labels) { add(extensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME); }
    if (options.validation) { add(layers, validation); }
    return VK_SUCCESS;
}

class Debug {
public:
    Debug(VkDevice device, bool enabled) noexcept : device_(device) {
        if (!enabled || device == VK_NULL_HANDLE || !vkGetDeviceProcAddr) { return; }
        name_ = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            vkGetDeviceProcAddr(device, "vkSetDebugUtilsObjectNameEXT"));
        begin_ = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetDeviceProcAddr(device, "vkCmdBeginDebugUtilsLabelEXT"));
        end_ = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetDeviceProcAddr(device, "vkCmdEndDebugUtilsLabelEXT"));
    }

    [[nodiscard]] bool available() const noexcept { return name_ && begin_ && end_; }

    template <typename Handle>
    VkResult name(VkObjectType type, Handle object, const char* text) const noexcept {
        if (!name_) { return VK_ERROR_EXTENSION_NOT_PRESENT; }
        if (!text || !object) { return VK_ERROR_INITIALIZATION_FAILED; }
        VkDebugUtilsObjectNameInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        info.objectType = type;
        if constexpr (std::is_pointer_v<Handle>) {
            info.objectHandle = reinterpret_cast<std::uintptr_t>(object);
        } else {
            info.objectHandle = static_cast<std::uint64_t>(object);
        }
        info.pObjectName = text;
        return name_(device_, &info);
    }

    class Event {
    public:
        Event(const Debug& debug, VkCommandBuffer commands, const char* text) noexcept
            : commands_(commands) {
            if (!commands || !text || !debug.begin_ || !debug.end_) { return; }
            VkDebugUtilsLabelEXT label{};
            label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
            label.pLabelName = text;
            label.color[0] = 0.15F;
            label.color[1] = 0.65F;
            label.color[2] = 1.0F;
            label.color[3] = 1.0F;
            debug.begin_(commands, &label);
            end_ = debug.end_;
        }
        Event(const Event&) = delete;
        Event& operator=(const Event&) = delete;
        ~Event() { if (end_) { end_(commands_); } }
    private:
        VkCommandBuffer commands_;
        PFN_vkCmdEndDebugUtilsLabelEXT end_ = nullptr;
    };

private:
    VkDevice device_;
    PFN_vkSetDebugUtilsObjectNameEXT name_ = nullptr;
    PFN_vkCmdBeginDebugUtilsLabelEXT begin_ = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT end_ = nullptr;
};

} // namespace kirx_gfx_debug
