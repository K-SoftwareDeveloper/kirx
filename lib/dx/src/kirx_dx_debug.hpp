#pragma once

#ifdef _WIN32
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>

#include <cstring>
#include <limits>

namespace kirx_dx_debug {

// デバイスの作成前に一度呼ぶ。
inline HRESULT enable(bool requested) noexcept {
    if (!requested) { return S_OK; }
    static HMODULE module = LoadLibraryW(L"d3d12.dll");
    if (!module) { return HRESULT_FROM_WIN32(GetLastError()); }
    using GetDebug = HRESULT(WINAPI*)(REFIID, void**);
    const auto get_debug = reinterpret_cast<GetDebug>(
        GetProcAddress(module, "D3D12GetDebugInterface"));
    if (!get_debug) { return E_NOINTERFACE; }
    ID3D12Debug* debug = nullptr;
    const HRESULT result = get_debug(IID_PPV_ARGS(&debug));
    if (FAILED(result)) { return result; }
    debug->EnableDebugLayer();
    debug->Release();
    return S_OK;
}

inline HRESULT name(ID3D12Object* object, const wchar_t* text) noexcept {
    if (!object || !text) { return E_INVALIDARG; }
    return object->SetName(text);
}

class Event {
public:
    Event(ID3D12GraphicsCommandList* commands, const char* text) noexcept {
        if (!commands || !text) { return; }
        const auto bytes = std::strlen(text) + 1;
        if (bytes > (std::numeric_limits<UINT>::max)()) { return; }
        // PIX_EVENT_ANSI_VERSION。文字列の終端も含める。
        commands->BeginEvent(1, text, static_cast<UINT>(bytes));
        commands_ = commands;
    }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    ~Event() { if (commands_) { commands_->EndEvent(); } }
private:
    ID3D12GraphicsCommandList* commands_ = nullptr;
};

} // namespace kirx_dx_debug
#endif
