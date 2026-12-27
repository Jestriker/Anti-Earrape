// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>

#include <string_view>
#include <vector>

#include "engine/win.h"

namespace ae {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(float px, float py) const { return px >= x && px < right() && py >= y && py < bottom(); }
    Rect grown(float by) const { return {x - by, y - by, w + 2 * by, h + 2 * by}; }
};

using Color = D2D1_COLOR_F;
constexpr Color rgb(unsigned hex, float alpha = 1) {
    return {float(hex >> 16 & 255) / 255, float(hex >> 8 & 255) / 255, float(hex & 255) / 255, alpha};
}

enum class Font { Title, Strong, Body, Small };
enum class Align { Left, Center, Right };

// Draws in device-independent pixels. Uses Direct2D's software renderer on
// purpose: the panel is small, and this keeps the graphics driver out of a
// process that sits next to games.
class Canvas {
public:
    bool begin(HWND window, float scale);
    void end();  // shows the frame

    void fill(Rect r, Color c, float radius = 0);
    void stroke(Rect r, Color c, float radius, float width = 1);
    void chevron(float x, float y, Color c);
    void tick(Rect r, Color c);
    void text(Rect r, std::wstring_view s, Font font, Color c, Align align = Align::Left);
    float textWidth(std::wstring_view s, Font font);
    void icon(HICON icon, Rect r);

private:
    bool init();
    ComPtr<IDWriteTextLayout> layout(std::wstring_view s, Font font, float width, float height);

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> round_;
    ComPtr<IDWriteTextFormat> fonts_[4];
    HWND window_ = nullptr;
    HDC screen_ = nullptr, memory_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ previous_ = nullptr;
    SIZE size_{};
    float scale_ = 1;
    std::vector<std::pair<HICON, Rect>> icons_;
};

}  // namespace ae
