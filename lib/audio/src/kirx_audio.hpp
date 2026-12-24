#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace kirx_audio {
struct State;

struct Engine {
    std::shared_ptr<State> state;
    bool open(bool offline, std::int32_t rate, std::int32_t device);
    std::int32_t play(const std::string& path, bool loop, float volume, bool spatial);
    bool stop(std::int32_t id);
    bool volume(std::int32_t id, float value);
    bool position(std::int32_t id, float x, float y, float z);
    bool listener(float x, float y, float z);
    bool playing(std::int32_t id) const;
    bool render(float* output, std::int32_t frames);
    void close();
};
} // namespace kirx_audio
