// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/style.h"

namespace ae {

const wchar_t* modeLabel(Mode mode) {
    switch (mode) {
        case Mode::Voice: return L"Voice";
        case Mode::Game: return L"Game";
        case Mode::Media: return L"Media";
        case Mode::Off: return L"Leave alone";
        default: return L"Automatic";
    }
}
const wchar_t* profileLabel(Profile profile) {
    return modeLabel(profile == Profile::Voice ? Mode::Voice : profile == Profile::Game ? Mode::Game : Mode::Media);
}

bool appsUseLightTheme() {
    DWORD light = 1, bytes = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    return light != 0;
}

static bool highContrast() {
    HIGHCONTRASTW hc{sizeof hc};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

Theme Theme::current() {
    if (highContrast()) {
        const auto sys = [](int index) {
            const COLORREF c = GetSysColor(index);
            return Color{GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, 1};
        };
        const Color text = sys(COLOR_WINDOWTEXT), back = sys(COLOR_WINDOW), mark = sys(COLOR_HIGHLIGHT);
        return {back, back, text, text, text, mark, sys(COLOR_HIGHLIGHTTEXT), sys(COLOR_HOTLIGHT), sys(COLOR_GRAYTEXT)};
    }
    if (appsUseLightTheme())
        return {rgb(0xF2F6F8), rgb(0xFFFFFF), rgb(0xCBD8DF), rgb(0x0D2230), rgb(0x496372),
                rgb(0x00629E), rgb(0xFFFFFF), rgb(0xB54800), rgb(0xD5E0E6)};
    return {rgb(0x13222C), rgb(0x1D313D), rgb(0x34505F), rgb(0xEDF4F7), rgb(0xA3B9C5),
            rgb(0x4BA6DC), rgb(0x0B1820), rgb(0xFF9345), rgb(0x2C4452)};
}

void drawSwitch(Canvas& canvas, const Theme& theme, Rect r, bool on) {
    const float knob = r.h - 8;
    if (on) canvas.fill(r, theme.guard, r.h / 2);
    else canvas.stroke(r, theme.quiet, r.h / 2, 1.5f);
    canvas.fill({on ? r.right() - knob - 4 : r.x + 4, r.y + 4, knob, knob}, on ? theme.onGuard : theme.quiet, knob / 2);
}

void drawButton(Canvas& canvas, const Theme& theme, Rect r, std::wstring_view label, bool hovered, bool main) {
    canvas.fill(r, main ? theme.guard : hovered ? theme.track : theme.back, 6);
    if (!main) canvas.stroke(r, theme.line, 6);
    else if (hovered) canvas.stroke(r, theme.text, 6, 1.5f);
    canvas.text(r, label, Font::Small, main ? theme.onGuard : theme.text, Align::Center);
}

}  // namespace ae
