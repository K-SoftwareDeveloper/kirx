#pragma once
#include <volk.h>

// Initialize the active union member directly, without aliasing its C array as a KIRX Array.
inline VkClearValue kirx_vk_clear_color(float r, float g, float b, float a) {
    VkClearValue value{};
    value.color = {{r, g, b, a}};
    return value;
}
