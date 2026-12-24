#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace kirx_gltf {
struct Vertex {
    float x{}, y{}, z{}, nx{}, ny{}, nz{}, u{}, v{};
};

struct Material {
    float r{1}, g{1}, b{1}, a{1}, metallic{1}, roughness{1};
};
struct State;

struct Model {
    std::shared_ptr<State> state;
    std::string diagnostic;
    bool open(const std::string& path);

    std::string error() const { return diagnostic; }

    std::int32_t count() const;
    std::int32_t vertices(std::int32_t part) const;
    std::int32_t indices(std::int32_t part) const;
    bool vertex(std::int32_t part, std::int32_t index, Vertex& out) const;
    bool index(std::int32_t part, std::int32_t at, std::uint32_t& out) const;
    bool material(std::int32_t part, Material& out) const;
    std::string texture(std::int32_t part) const;
    float transform(std::int32_t part, std::int32_t at) const;

    void close() { state.reset(); }
};
} // namespace kirx_gltf
