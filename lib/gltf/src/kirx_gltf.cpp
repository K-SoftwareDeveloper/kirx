#include "kirx_gltf.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <vector>
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

namespace kirx_gltf {
namespace fs = std::filesystem;

struct Part {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::array<float, 16> matrix{};
    Material material;
    std::string texture;
};

struct State {
    std::vector<Part> parts;
};

namespace {
const Part* get(const std::shared_ptr<State>& state, int part) {
    if (!state || part < 0 || static_cast<std::size_t>(part) >= state->parts.size()) {
        return nullptr;
    }
    return &state->parts[static_cast<std::size_t>(part)];
}

bool local(const fs::path& root, const char* uri, fs::path& result) {
    if (!uri || !*uri) {
        return false;
    }
    const std::string value(uri);
    if (value.find_first_of("%:\\?#") != std::string::npos) {
        return false;
    }
    const fs::path rel(value);
    if (rel.is_absolute() || rel.has_root_name()) {
        return false;
    }
    std::error_code ec;
    result = fs::canonical(root / rel, ec);
    if (ec || !fs::is_regular_file(result, ec)) {
        return false;
    }
    const auto relative = result.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

bool read_attribute(const cgltf_accessor* a, cgltf_size i, float* values, cgltf_size n) {
    if (!a || a->is_sparse || i >= a->count || cgltf_num_components(a->type) != n) {
        return false;
    }
    if (!cgltf_accessor_read_float(a, i, values, n)) {
        return false;
    }
    for (cgltf_size k = 0; k < n; ++k) {
        if (!std::isfinite(values[k])) {
            return false;
        }
    }
    return true;
}
} // namespace

bool Model::open(const std::string& path) {
    diagnostic.clear();
    auto fail = [this](const std::string& message) {
        diagnostic = message;
        return false;
    };
    if (path.empty() || path.find('\0') != std::string::npos) {
        return fail("invalid path");
    }
    std::error_code ec;
    const auto file = fs::canonical(path, ec);
    if (ec || fs::file_size(file, ec) > 67108864u || ec) {
        return fail("missing or oversized glTF file");
    }
    const auto root = file.parent_path();
    cgltf_options options{};
    cgltf_data* raw{};
    if (cgltf_parse_file(&options, file.string().c_str(), &raw) != cgltf_result_success) {
        return fail("invalid glTF document");
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    if (data->extensions_required_count || data->skins_count || data->animations_count) {
        return fail("unsupported required extension, skin or animation");
    }
    std::uint64_t total{};
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        const auto& buffer = data->buffers[i];
        if (buffer.size > 268435456u - total) {
            return fail("buffer size limit exceeded");
        }
        total += buffer.size;
        if (buffer.uri) {
            fs::path resolved;
            if (!local(root, buffer.uri, resolved) || fs::file_size(resolved, ec) < buffer.size ||
                ec) {
                return fail("missing or unsafe external buffer");
            }
        }
    }
    if (cgltf_load_buffers(&options, data.get(), file.string().c_str()) != cgltf_result_success) {
        return fail("cannot read buffers");
    }
    if (cgltf_validate(data.get()) != cgltf_result_success) {
        return fail("invalid glTF references or buffer ranges");
    }
    auto next = std::make_shared<State>();
    std::vector<const cgltf_node*> pending;
    const auto* scene =
        data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
    if (scene) {
        for (cgltf_size i = scene->nodes_count; i > 0; --i) {
            pending.push_back(scene->nodes[i - 1]);
        }
    } else {
        for (cgltf_size i = data->nodes_count; i > 0; --i) {
            if (!data->nodes[i - 1].parent) {
                pending.push_back(&data->nodes[i - 1]);
            }
        }
    }
    std::size_t visited{}, vertex_total{}, index_total{};
    while (!pending.empty()) {
        const auto* node = pending.back();
        pending.pop_back();
        if (!node || ++visited > data->nodes_count) {
            return fail("invalid node hierarchy");
        }
        for (cgltf_size i = node->children_count; i > 0; --i) {
            pending.push_back(node->children[i - 1]);
        }
        if (!node->mesh) {
            continue;
        }
        for (cgltf_size p = 0; p < node->mesh->primitives_count; ++p) {
            const auto& primitive = node->mesh->primitives[p];
            if (primitive.type != cgltf_primitive_type_triangles || primitive.targets_count ||
                primitive.has_draco_mesh_compression) {
                return fail("only uncompressed static triangles are supported");
            }
            const auto* pos = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
            const auto* normal = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
            const auto* uv = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
            if (!pos || !pos->count || pos->count > 4000000u - vertex_total) {
                return fail("missing POSITION or vertex limit exceeded");
            }
            vertex_total += pos->count;
            const auto* idx = primitive.indices;
            const auto count = idx ? idx->count : pos->count;
            if (!count || count % 3 || count > 12000000u - index_total || (idx && idx->is_sparse)) {
                return fail("invalid or unsupported triangle indices");
            }
            index_total += count;
            Part part;
            cgltf_node_transform_world(node, part.matrix.data());
            for (float value : part.matrix) {
                if (!std::isfinite(value)) {
                    return fail("invalid transform");
                }
            }
            part.vertices.reserve(pos->count);
            for (cgltf_size i = 0; i < pos->count; ++i) {
                float xyz[3]{}, n[3]{}, st[2]{};
                if (!read_attribute(pos, i, xyz, 3) ||
                    (normal && !read_attribute(normal, i, n, 3)) ||
                    (uv && !read_attribute(uv, i, st, 2))) {
                    return fail("invalid or sparse vertex attribute");
                }
                part.vertices.push_back({xyz[0], xyz[1], xyz[2], n[0], n[1], n[2], st[0], st[1]});
            }
            part.indices.reserve(count);
            for (cgltf_size i = 0; i < count; ++i) {
                const auto index = idx ? cgltf_accessor_read_index(idx, i) : i;
                if (index >= pos->count) {
                    return fail("index out of range");
                }
                part.indices.push_back(static_cast<std::uint32_t>(index));
            }
            if (primitive.material && primitive.material->has_pbr_metallic_roughness) {
                const auto& pbr = primitive.material->pbr_metallic_roughness;
                const auto* c = pbr.base_color_factor;
                part.material = {c[0], c[1], c[2], c[3], pbr.metallic_factor, pbr.roughness_factor};
                if (const auto* tex = pbr.base_color_texture.texture) {
                    fs::path resolved;
                    if (!uv || pbr.base_color_texture.texcoord != 0 ||
                        pbr.base_color_texture.has_transform || !tex->image ||
                        !local(root, tex->image->uri, resolved)) {
                        return fail("unsupported or missing base color texture");
                    }
                    part.texture = resolved.string();
                }
            }
            next->parts.push_back(std::move(part));
        }
    }
    if (next->parts.empty()) {
        return fail("no triangle mesh in scene");
    }
    state = std::move(next);
    return true;
}

std::int32_t Model::count() const {
    return state ? static_cast<std::int32_t>(state->parts.size()) : 0;
}

std::int32_t Model::vertices(std::int32_t p) const {
    const auto* v = get(state, p);
    return v ? static_cast<std::int32_t>(v->vertices.size()) : 0;
}

std::int32_t Model::indices(std::int32_t p) const {
    const auto* v = get(state, p);
    return v ? static_cast<std::int32_t>(v->indices.size()) : 0;
}

bool Model::vertex(std::int32_t p, std::int32_t i, Vertex& out) const {
    const auto* v = get(state, p);
    if (!v || i < 0 || i >= vertices(p)) {
        return false;
    }
    out = v->vertices[static_cast<std::size_t>(i)];
    return true;
}

bool Model::index(std::int32_t p, std::int32_t i, std::uint32_t& out) const {
    const auto* v = get(state, p);
    if (!v || i < 0 || i >= indices(p)) {
        return false;
    }
    out = v->indices[static_cast<std::size_t>(i)];
    return true;
}

bool Model::material(std::int32_t p, Material& out) const {
    const auto* v = get(state, p);
    if (!v) {
        return false;
    }
    out = v->material;
    return true;
}

std::string Model::texture(std::int32_t p) const {
    const auto* v = get(state, p);
    return v ? v->texture : std::string{};
}

float Model::transform(std::int32_t p, std::int32_t i) const {
    const auto* v = get(state, p);
    return v && i >= 0 && i < 16 ? v->matrix[static_cast<std::size_t>(i)] : 0.0F;
}
} // namespace kirx_gltf
