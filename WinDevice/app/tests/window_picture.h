#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fstream>

// Saves what a window looks like, outside of the visible screen.
inline bool save_picture(HWND window, const char *path) {
    SetWindowPos(window, nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0u, 0u, PM_REMOVE)) {
        DispatchMessageW(&message);
    }
    RECT area{};
    GetWindowRect(window, &area);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), area.right - area.left, area.bottom - area.top, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *pixels = nullptr;
    const HDC memory = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0u);
    const HGDIOBJ before = SelectObject(memory, bitmap);
    const bool drawn = PrintWindow(window, memory, 0u) != FALSE;
    GdiFlush();
    const DWORD size = static_cast<DWORD>(info.bmiHeader.biWidth * info.bmiHeader.biHeight * 4);
    BITMAPFILEHEADER head{0x4d42, static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) + size, 0, 0,
                          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(&head), sizeof(head));
    file.write(reinterpret_cast<const char *>(&info.bmiHeader), sizeof(info.bmiHeader));
    file.write(static_cast<const char *>(pixels), size);
    SelectObject(memory, before);
    DeleteObject(bitmap);
    DeleteDC(memory);
    return drawn && file.good();
}
