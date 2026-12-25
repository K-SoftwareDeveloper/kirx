#include "kirx_audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>
#define MA_NO_NULL
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

namespace kirx_audio {
struct Voice {
    ma_sound sound{};
    bool initialized{};

    ~Voice() {
        if (initialized) {
            ma_sound_uninit(&sound);
        }
    }
};

struct State {
    std::unique_ptr<ma_context> context;
    ma_engine engine{};
    bool initialized{}, offline{};
    std::int32_t next{1};
    std::unordered_map<std::int32_t, std::unique_ptr<Voice>> voices;

    ~State() {
        voices.clear();
        if (initialized) {
            ma_engine_uninit(&engine);
        }
        if (context) {
            ma_context_uninit(context.get());
        }
    }

    ma_sound* find(std::int32_t id) const {
        auto it = voices.find(id);
        return it == voices.end() ? nullptr : &it->second->sound;
    }
};

bool Engine::open(bool offline, std::int32_t rate, std::int32_t device) {
    if (device < -1 || (offline && device != -1)) {
        return false;
    }
    if (rate < 8000 || rate > 192000) {
        return false;
    }
    auto next = std::make_shared<State>();
    auto config = ma_engine_config_init();
    ma_device_id id{};
    if (device >= 0) {
        auto context = std::make_unique<ma_context>();
        if (ma_context_init(nullptr, 0, nullptr, context.get()) != MA_SUCCESS) {
            return false;
        }
        next->context = std::move(context);
        ma_device_info* outputs{};
        ma_uint32 count{};
        if (ma_context_get_devices(next->context.get(), &outputs, &count, nullptr, nullptr) !=
                MA_SUCCESS ||
            static_cast<ma_uint32>(device) >= count) {
            return false;
        }
        id = outputs[device].id;
        config.pContext = next->context.get();
        config.pPlaybackDeviceID = &id;
    }
    config.noDevice = offline ? MA_TRUE : MA_FALSE;
    config.channels = 2;
    config.sampleRate = static_cast<ma_uint32>(rate);
    if (ma_engine_init(&config, &next->engine) != MA_SUCCESS) {
        return false;
    }
    next->initialized = true;
    next->offline = offline;
    state = std::move(next);
    return true;
}

std::int32_t Engine::play(const std::string& path, bool loop, float gain, bool spatial) {
    if (!state || !std::isfinite(gain) || gain < 0 || path.find('\0') != std::string::npos) {
        return 0;
    }
    if (state->next == std::numeric_limits<std::int32_t>::max()) {
        return 0;
    }
    std::erase_if(state->voices,
                  [](const auto& item) { return ma_sound_at_end(&item.second->sound) != 0; });
    if (state->voices.size() >= 256) {
        return 0;
    }
    auto voice = std::make_unique<Voice>();
    auto* sound = &voice->sound;
    const ma_uint32 flags = spatial ? 0u : static_cast<ma_uint32>(MA_SOUND_FLAG_NO_SPATIALIZATION);
    if (ma_sound_init_from_file(&state->engine, path.c_str(), flags, nullptr, nullptr, sound) !=
        MA_SUCCESS) {
        return 0;
    }
    voice->initialized = true;
    ma_sound_set_looping(sound, loop ? MA_TRUE : MA_FALSE);
    ma_sound_set_volume(sound, gain);
    if (ma_sound_start(sound) != MA_SUCCESS) {
        return 0;
    }
    const auto id = state->next++;
    state->voices.emplace(id, std::move(voice));
    return id;
}

bool Engine::stop(std::int32_t id) {
    if (!state) {
        return false;
    }
    auto* sound = state->find(id);
    if (!sound || ma_sound_stop(sound) != MA_SUCCESS) {
        return false;
    }
    state->voices.erase(id);
    return true;
}

bool Engine::volume(std::int32_t id, float gain) {
    auto* sound = state ? state->find(id) : nullptr;
    if (!sound || !std::isfinite(gain) || gain < 0) {
        return false;
    }
    ma_sound_set_volume(sound, gain);
    return true;
}

bool Engine::position(std::int32_t id, float x, float y, float z) {
    auto* sound = state ? state->find(id) : nullptr;
    if (!sound || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    ma_sound_set_position(sound, x, y, z);
    return true;
}

bool Engine::listener(float x, float y, float z) {
    if (!state || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    ma_engine_listener_set_position(&state->engine, 0, x, y, z);
    return true;
}

bool Engine::playing(std::int32_t id) const {
    auto* sound = state ? state->find(id) : nullptr;
    return sound && ma_sound_is_playing(sound) != 0;
}

bool Engine::render(float* output, std::int32_t frames) {
    if (!state || !state->offline || !output || frames <= 0) {
        return false;
    }
    const auto requested = static_cast<ma_uint64>(frames);
    ma_uint64 read{};
    const auto result = ma_engine_read_pcm_frames(&state->engine, output, requested, &read);
    if (result != MA_SUCCESS || read > requested) {
        return false;
    }
    // 音源がない場合や曲の終了後も、指定フレーム数のステレオ出力を返す。
    if (read < requested) {
        std::fill(output + static_cast<std::size_t>(read) * 2,
                  output + static_cast<std::size_t>(requested) * 2, 0.0f);
    }
    return true;
}

void Engine::close() {
    state.reset();
}
} // namespace kirx_audio
