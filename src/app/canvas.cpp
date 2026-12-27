// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/canvas.h"

#include <cmath>

namespace ae {

bool Canvas::init() {
    if (target_) return true;
    if (!d2d_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (!dwrite_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
            return false;
        // Bahnschrift is the DIN lettering of road and safety signs and ships
        // with Windows. Missing glyphs fall back to other system fonts.
        const struct { float size; DWRITE_FONT_WEIGHT weight; } styles[] = {
            {18, DWRITE_FONT_WEIGHT_SEMI_BOLD}, {14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD},
            {13.5f, DWRITE_FONT_WEIGHT_NORMAL}, {12.5f, DWRITE_FONT_WEIGHT_NORMAL}};
        for (int i = 0; i < 4; ++i) {
            if (FAILED(dwrite_->CreateTextFormat(L"Bahnschrift", nullptr, styles[i].weight, DWRITE_FONT_STYLE_NORMAL,
                                                 DWRITE_FONT_STRETCH_NORMAL, styles[i].size, L"", &fonts_[i])))
                return false;
            fonts_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fonts_[i]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            ComPtr<IDWriteInlineObject> dots;
            dwrite_->CreateEllipsisTrimmingSign(fonts_[i].Get(), &dots);
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            fonts_[i]->SetTrimming(&trimming, dots.Get());
        }
    }
    const auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
    if (FAILED(d2d_->CreateDCRenderTarget(&properties, &target_)) ||
        FAILED(target_->CreateSolidColorBrush(rgb(0), &brush_)))
        return false;
    d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                        D2D1_LINE_JOIN_ROUND),
                            nullptr, 0, &round_);
    return true;
}

bool Canvas::begin(HWND window, float scale) {
    if (!init()) return false;
    window_ = window;
    scale_ = scale;
    RECT client;
    GetClientRect(window, &client);
    size_ = {client.right, client.bottom};
    screen_ = GetDC(window);
    memory_ = CreateCompatibleDC(screen_);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, size_.cx, -size_.cy, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    bitmap_ = CreateDIBSection(memory_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    previous_ = SelectObject(memory_, bitmap_);
    target_->SetDpi(96 * scale, 96 * scale);
    target_->BindDC(memory_, &client);
    target_->BeginDraw();
    icons_.clear();
    return true;
}

void Canvas::end() {
    if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
        brush_.Reset();
        target_.Reset();
    }
    for (auto& [icon, r] : icons_)
        DrawIconEx(memory_, int(std::lround(r.x * scale_)), int(std::lround(r.y * scale_)), icon,
                   int(std::lround(r.w * scale_)), int(std::lround(r.h * scale_)), 0, nullptr, DI_NORMAL);
    BitBlt(screen_, 0, 0, size_.cx, size_.cy, memory_, 0, 0, SRCCOPY);
    SelectObject(memory_, previous_);
    DeleteObject(bitmap_);
    DeleteDC(memory_);
    ReleaseDC(window_, screen_);
}

static D2D1_ROUNDED_RECT rounded(Rect r, float radius) {
    return {{r.x, r.y, r.right(), r.bottom()}, radius, radius};
}

void Canvas::fill(Rect r, Color c, float radius) {
    if (r.w <= 0 || r.h <= 0) return;
    brush_->SetColor(c);
    target_->FillRoundedRectangle(rounded(r, radius), brush_.Get());
}

void Canvas::stroke(Rect r, Color c, float radius, float width) {
    brush_->SetColor(c);
    target_->DrawRoundedRectangle(rounded(r.grown(-width / 2), radius), brush_.Get(), width);
}

void Canvas::chevron(float x, float y, Color c) {
    brush_->SetColor(c);
    target_->DrawLine({x - 3.5f, y - 1.75f}, {x, y + 1.75f}, brush_.Get(), 1.5f, round_.Get());
    target_->DrawLine({x, y + 1.75f}, {x + 3.5f, y - 1.75f}, brush_.Get(), 1.5f, round_.Get());
}

void Canvas::tick(Rect r, Color c) {
    brush_->SetColor(c);
    const D2D1_POINT_2F low{r.x + r.w * 0.42f, r.y + r.h * 0.70f};
    target_->DrawLine({r.x + r.w * 0.24f, r.y + r.h * 0.52f}, low, brush_.Get(), 2, round_.Get());
    target_->DrawLine(low, {r.x + r.w * 0.76f, r.y + r.h * 0.32f}, brush_.Get(), 2, round_.Get());
}

ComPtr<IDWriteTextLayout> Canvas::layout(std::wstring_view s, Font font, float width, float height) {
    ComPtr<IDWriteTextLayout> out;
    dwrite_->CreateTextLayout(s.data(), UINT32(s.size()), fonts_[int(font)].Get(), width, height, &out);
    return out;
}

void Canvas::text(Rect r, std::wstring_view s, Font font, Color c, Align align) {
    const auto l = layout(s, font, r.w, r.h);
    if (!l) return;
    l->SetTextAlignment(align == Align::Left     ? DWRITE_TEXT_ALIGNMENT_LEADING
                        : align == Align::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                                                 : DWRITE_TEXT_ALIGNMENT_TRAILING);
    brush_->SetColor(c);
    target_->DrawTextLayout({r.x, r.y}, l.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float Canvas::textWidth(std::wstring_view s, Font font) {
    const auto l = layout(s, font, 1000, 100);
    DWRITE_TEXT_METRICS m{};
    if (l) l->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

void Canvas::icon(HICON icon, Rect r) {
    if (icon) icons_.emplace_back(icon, r);
}

}  // namespace ae
