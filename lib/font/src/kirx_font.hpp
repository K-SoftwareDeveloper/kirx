#pragma once
#include <ft2build.h>
#include FT_FREETYPE_H
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace kirx_font {
struct Glyph {
    std::int32_t x{}, y{}, width{}, height{}, left{}, top{}, advance{};
    bool missing{};
};

struct State {
    FT_Library library{};
    FT_Face face{};
    std::vector<std::uint8_t> pixels;
    std::unordered_map<std::uint32_t, Glyph> glyphs;
    int side{}, x{1}, y{1}, row{};

    ~State() {
        if (face) {
            FT_Done_Face(face);
        }
        if (library) {
            FT_Done_FreeType(library);
        }
    }
};

struct Atlas {
    std::shared_ptr<State> state;

    bool open(const std::string& path, std::int32_t size, std::int32_t side) {
        if (size < 1 || size > 512 || side < 8 || side > 4096 ||
            path.find('\0') != std::string::npos) {
            return false;
        }
        auto next = std::make_shared<State>();
        if (FT_Init_FreeType(&next->library) ||
            FT_New_Face(next->library, path.c_str(), 0, &next->face) ||
            FT_Select_Charmap(next->face, FT_ENCODING_UNICODE) ||
            FT_Set_Pixel_Sizes(next->face, 0, static_cast<FT_UInt>(size))) {
            return false;
        }
        next->side = side;
        next->pixels.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
        state = std::move(next);
        return true;
    }

    bool add(std::uint32_t code, Glyph& output) {
        if (!state || code > 0x10ffffu || (code >= 0xd800u && code <= 0xdfffu)) {
            return false;
        }
        auto& s = *state;
        if (auto it = s.glyphs.find(code); it != s.glyphs.end()) {
            output = it->second;
            return true;
        }
        const auto index = FT_Get_Char_Index(s.face, code);
        if (FT_Load_Glyph(s.face, index, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP)) {
            return false;
        }
        const auto slot = s.face->glyph;
        const auto& bitmap = slot->bitmap;
        if (bitmap.width > static_cast<unsigned>(s.side - 2) ||
            bitmap.rows > static_cast<unsigned>(s.side - 2)) {
            return false;
        }
        if (bitmap.width && bitmap.rows && bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
            return false;
        }
        const int w = static_cast<int>(bitmap.width), h = static_cast<int>(bitmap.rows);
        int x = s.x, y = s.y, row = s.row;
        if (x + w >= s.side) {
            x = 1;
            y += row + 1;
            row = 0;
        }
        if (y + h >= s.side) {
            return false;
        }
        for (int i = 0; i < h && w > 0; ++i) {
            const auto* source = bitmap.buffer + static_cast<std::ptrdiff_t>(i) * bitmap.pitch;
            std::copy_n(source, w, s.pixels.data() + (y + i) * s.side + x);
        }
        output = Glyph{x,
                       y,
                       w,
                       h,
                       slot->bitmap_left,
                       slot->bitmap_top,
                       static_cast<int>(slot->advance.x / 64),
                       index == 0};
        s.glyphs.emplace(code, output);
        s.x = x + w + 1;
        s.y = y;
        s.row = std::max(row, h);
        return true;
    }

    std::int32_t side() const { return state ? state->side : 0; }

    std::int32_t alpha(std::int32_t x, std::int32_t y) const {
        if (!state || x < 0 || y < 0 || x >= state->side || y >= state->side) {
            return 0;
        }
        return state->pixels[static_cast<std::size_t>(y * state->side + x)];
    }

    void close() { state.reset(); }
};
} // namespace kirx_font
