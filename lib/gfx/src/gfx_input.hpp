#pragma once

#include "gfx_glfw.h"

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace kirx_input {
struct PadData {
    std::uint8_t buttons[15];
    float axes[6];
};

inline bool read_pad(std::int32_t id, PadData* output) noexcept {
    if (output == nullptr || id < GLFW_JOYSTICK_1 || id > GLFW_JOYSTICK_LAST) {
        return false;
    }
    GLFWgamepadstate state{};
    if (glfwGetGamepadState(id, &state) != GLFW_TRUE) {
        return false;
    }
    std::copy(std::begin(state.buttons), std::end(state.buttons), output->buttons);
    std::copy(std::begin(state.axes), std::end(state.axes), output->axes);
    return true;
}
} // namespace kirx_input
