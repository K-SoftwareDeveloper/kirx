#pragma once
#include "kirx_dx.hpp"

inline bool warp_test() {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(L"KIRX_DX_WARP_TEST", value, 2) == 1 && value[0] == L'1';
}

inline kirx_dx::Window open_window() {
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"KirxTriangle";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassW(&wc);
    constexpr DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT size{0, 0, 800, 600};
    AdjustWindowRect(&size, style, FALSE);
    return {CreateWindowExW(0, wc.lpszClassName, L"KIRX Direct3D 12", style | WS_VISIBLE,
                            CW_USEDEFAULT, CW_USEDEFAULT, size.right - size.left,
                            size.bottom - size.top, nullptr, nullptr, instance, nullptr)};
}

inline void wait_for_close(kirx_dx::Window window) {
    if (warp_test()) {
        DestroyWindow(window.handle);
        return;
    }
    MSG msg{};
    while (IsWindow(window.handle) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}
