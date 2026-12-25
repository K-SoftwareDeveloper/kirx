#pragma once
#include <imgui.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace kirx_ui {
struct State {
    ImGuiContext* context{};
    bool frame{};
    bool ready{};

    ~State() {
        if (!context) {
            return;
        }
        auto* old = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context);
        if (frame) {
            ImGui::EndFrame();
        }
        ImGui::DestroyContext(context);
        if (old != context) {
            ImGui::SetCurrentContext(old);
        }
    }
};

struct Scope {
    ImGuiContext* previous;

    explicit Scope(ImGuiContext* current) : previous(ImGui::GetCurrentContext()) {
        ImGui::SetCurrentContext(current);
    }

    ~Scope() { ImGui::SetCurrentContext(previous); }
};

struct Panel {
    std::shared_ptr<State> state;

    bool open() {
        auto next = std::make_shared<State>();
        auto* old = ImGui::GetCurrentContext();
        next->context = ImGui::CreateContext();
        ImGui::SetCurrentContext(old);
        if (!next->context) {
            return false;
        }
        {
            Scope scope(next->context);
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            // This panel uses pixel coordinates. Before the first begin(), ImGui
            // would otherwise assume a Retina display on macOS and switch fonts.
            if (!io.Fonts->AddFontDefaultBitmap()) {
                return false;
            }
            unsigned char* pixels{};
            int w{}, h{};
            io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
            if (!pixels || w <= 0 || h <= 0) {
                return false;
            }
            ImGui::StyleColorsDark();
        }
        state = std::move(next);
        return true;
    }

    bool pointer(float x, float y, bool left, bool right, float wheel) {
        if (!state || state->frame || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(wheel)) {
            return false;
        }
        Scope scope(state->context);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y);
        io.AddMouseButtonEvent(0, left);
        io.AddMouseButtonEvent(1, right);
        if (wheel != 0) {
            io.AddMouseWheelEvent(0, wheel);
        }
        return true;
    }

    bool input(const std::string& text) {
        if (!state || state->frame || text.find('\0') != std::string::npos) {
            return false;
        }
        Scope scope(state->context);
        ImGui::GetIO().AddInputCharactersUTF8(text.c_str());
        return true;
    }

    bool begin(std::int32_t width, std::int32_t height, float seconds) {
        if (!state || state->frame || width <= 0 || height <= 0 || !std::isfinite(seconds) ||
            seconds <= 0) {
            return false;
        }
        Scope scope(state->context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        io.DeltaTime = seconds;
        state->ready = false;
        ImGui::NewFrame();
        state->frame = true;
        return true;
    }

    bool debug(const std::string& label, float fps, std::int32_t draws) {
        if (!state || !state->frame) {
            return false;
        }
        Scope scope(state->context);
        ImGui::SetNextWindowPos(ImVec2(8, 8), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(280, 140), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("KIRX Debug")) {
            ImGui::TextUnformatted(label.c_str());
            ImGui::Separator();
            ImGui::Text("FPS %.1f", static_cast<double>(fps));
            ImGui::Text("Draw calls %d", static_cast<int>(draws));
        }
        ImGui::End();
        return true;
    }

    bool finish() {
        if (!state || !state->frame) {
            return false;
        }
        Scope scope(state->context);
        ImGui::Render();
        state->frame = false;
        state->ready = true;
        return true;
    }

    ImDrawData* draw_data() const {
        if (!state || !state->ready) {
            return nullptr;
        }
        Scope scope(state->context);
        return ImGui::GetDrawData();
    }

    std::int32_t vertices() const {
        const auto* data = draw_data();
        return data ? data->TotalVtxCount : 0;
    }

    // Flatten indexed triangles so the consumer only needs one vertex buffer and one draw.
    std::int32_t words() const {
        const auto* data = draw_data();
        return data && data->TotalIdxCount <= INT32_MAX / 9 ? data->TotalIdxCount * 9 : 0;
    }

    bool dimensions(int& w, int& h) const {
        if (!draw_data()) {
            return false;
        }
        Scope scope(state->context);
        unsigned char* pixels{};
        ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        return pixels && w > 0 && h > 0 && w <= INT32_MAX / h;
    }

    bool copy_frame(uint32_t* dest, int count, uint32_t* atlas, int size) const {
        int w{}, h{};
        if (!dest || !atlas || !dimensions(w, h) || size != w * h || count != words()) {
            return false;
        }
        Scope scope(state->context);
        unsigned char* pixels{};
        ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        std::memcpy(atlas, pixels, size_t(size) * 4);
        const auto& data = *ImGui::GetDrawData();
        const auto origin = data.DisplayPos;
        const auto extent = data.DisplaySize;
        auto x = [&](float a) { return (a - origin.x) / extent.x; };
        auto y = [&](float a) { return (a - origin.y) / extent.y; };

        struct Vertex {
            float x, y, u, v;
            ImU32 color;
            float clip[4];
        };

        static_assert(sizeof(Vertex) == 36);
        for (int i = 0; i < data.CmdListsCount; ++i) {
            const auto& list = *data.CmdLists[i];
            for (const auto& cmd : list.CmdBuffer) {
                if (cmd.UserCallback || cmd.ElemCount > unsigned(count / 9)) {
                    return false;
                }
                const auto rect = cmd.ClipRect;
                for (unsigned j = 0; j < cmd.ElemCount; ++j) {
                    const auto& v =
                        list.VtxBuffer[int(cmd.VtxOffset + list.IdxBuffer[int(cmd.IdxOffset + j)])];
                    Vertex vertex{x(v.pos.x), y(v.pos.y),
                                  v.uv.x,     v.uv.y,
                                  v.col,      {x(rect.x), y(rect.y), x(rect.z), y(rect.w)}};
                    std::memcpy(dest, &vertex, sizeof vertex);
                    dest += 9;
                    count -= 9;
                }
            }
        }
        return count == 0;
    }

    bool capture_mouse() const {
        if (!state) {
            return false;
        }
        Scope scope(state->context);
        return ImGui::GetIO().WantCaptureMouse;
    }

    void close() { state.reset(); }
};
} // namespace kirx_ui
