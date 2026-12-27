// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/panel.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <format>

#include "app/resource.h"
#include "app/version.h"

namespace ae {

namespace {
constexpr wchar_t kClass[] = L"AntiEarrapePanel";
constexpr float kWidth = 376, kPad = 16, kHeader = 76, kRow = 60, kFooter = 194, kEmpty = 72;
constexpr int kMaxRows = 6;
constexpr UINT_PTR kRefreshTimer = 1;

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
bool highContrast() {
    HIGHCONTRASTW hc{sizeof hc};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}
}  // namespace

void appendModeItems(HMENU menu, UINT firstId, Mode current, Profile automatic) {
    for (int i = 0; i < kModeCount; ++i) {
        std::wstring label = modeLabel(Mode(i));
        if (Mode(i) == Mode::Auto) label += std::format(L" ({})", profileLabel(automatic));
        AppendMenuW(menu, MF_STRING, firstId + UINT(i), label.c_str());
        if (i == 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    CheckMenuRadioItem(menu, firstId, firstId + kModeCount - 1, firstId + UINT(current), MF_BYCOMMAND);
}

// Blue is the colour of the "wear ear protection" sign, orange that of foam
// earplugs. Orange only ever means that something is being turned down.
struct Panel::Theme {
    Color back, raised, line, text, quiet, guard, onGuard, loud, track;

    static Theme current() {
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
};

// ------------------------------------------------------------------ window
Panel::Panel(HWND owner, Programs& programs, PanelActions actions)
    : owner_(owner), programs_(programs), actions_(std::move(actions)) {
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
}

Panel::~Panel() { close(); }

void Panel::open(RECT anchor) {
    anchor_ = anchor;
    if (window_) {
        SetForegroundWindow(window_);
        return;
    }
    model_ = actions_.read();
    focus_ = hover_ = pressed_ = {};
    showFocus_ = false;
    scroll_ = 0;
    CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClass, L"Anti-Earrape", WS_POPUP, 0, 0, 10, 10, owner_, nullptr,
                    GetModuleHandleW(nullptr), this);
    if (!window_) return;
    const int round = 2;  // DWMWCP_ROUND; older Windows ignores it
    DwmSetWindowAttribute(window_, 33, &round, sizeof round);
    canvas_ = std::make_unique<Canvas>();
    place();
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetTimer(window_, kRefreshTimer, 50, nullptr);
}

void Panel::close() {
    if (!window_) return;
    closedAt_ = GetTickCount64();
    DestroyWindow(std::exchange(window_, nullptr));
    canvas_.reset();
    programs_.dropIcons();
    for (auto& mark : marks_)
        if (mark) DestroyIcon(std::exchange(mark, nullptr));
}

int Panel::visibleRows() const { return std::min(int(model_.rows.size()), kMaxRows); }

float Panel::height() const {
    return kHeader + (model_.rows.empty() ? kEmpty : float(visibleRows()) * kRow) + kFooter;
}

void Panel::place() {
    const HMONITOR monitor = MonitorFromRect(&anchor_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof info};
    GetMonitorInfoW(monitor, &info);
    // Move there first, so that the window takes on that monitor's scaling.
    SetWindowPos(window_, nullptr, info.rcWork.left, info.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    const float scale = float(GetDpiForWindow(window_)) / 96;
    if (scale != scale_) {
        scale_ = scale;
        for (auto& mark : marks_)
            if (mark) DestroyIcon(std::exchange(mark, nullptr));
    }
    const int w = int(std::lround(kWidth * scale_)), h = int(std::lround(height() * scale_)), gap = int(12 * scale_);
    const RECT& work = info.rcWork;
    const int middle = (anchor_.left + anchor_.right) / 2;
    const int x = std::clamp(middle - w / 2, int(work.left) + gap, std::max(int(work.left) + gap, int(work.right) - w - gap));
    const bool above = anchor_.top > (work.top + work.bottom) / 2;
    const int y = std::clamp(above ? int(work.bottom) - h - gap : int(work.top) + gap, int(work.top), std::max(int(work.top), int(work.bottom) - h));
    SetWindowPos(window_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    InvalidateRect(window_, nullptr, FALSE);
}

void Panel::refresh() {
    if (!window_) return;
    const float before = height();
    model_ = actions_.read();
    scroll_ = std::clamp(scroll_, 0, std::max(0, int(model_.rows.size()) - kMaxRows));
    if (height() != before) place();
    InvalidateRect(window_, nullptr, FALSE);
}

LRESULT CALLBACK Panel::proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<Panel*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Panel*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self && self->window_ == window ? self->handle(message, w, l) : DefWindowProcW(window, message, w, l);
}

LRESULT Panel::handle(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
        case WM_PAINT:
            paint();
            ValidateRect(window_, nullptr);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_TIMER: refresh(); return 0;
        case WM_ACTIVATE:
            if (LOWORD(w) == WA_INACTIVE && !inMenu_) close();
            return 0;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE: place(); return 0;
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE: InvalidateRect(window_, nullptr, FALSE); return 0;
        case WM_MOUSEMOVE: {
            const Target now = at(l);
            if (!now.same(hover_)) InvalidateRect(window_, nullptr, FALSE);
            hover_ = now;
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window_, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_MOUSELEAVE:
            hover_ = {};
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) != HTCLIENT) break;
            SetCursor(LoadCursorW(nullptr, hover_.kind == Kind::None ? IDC_ARROW : IDC_HAND));
            return TRUE;
        case WM_LBUTTONDOWN:
            showFocus_ = false;
            pressed_ = at(l);
            SetCapture(window_);
            return 0;
        case WM_LBUTTONUP: {
            ReleaseCapture();
            const Target released = at(l);
            if (released.kind != Kind::None && released.same(pressed_)) {
                focus_ = released;
                press(released);
            }
            pressed_ = {};
            return 0;
        }
        case WM_MOUSEWHEEL:
            scroll_ += GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1;
            refresh();
            return 0;
        case WM_KEYDOWN: key(w); return 0;
        case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    }
    return DefWindowProcW(window_, message, w, l);
}

// ------------------------------------------------------------------ input
void Panel::add(Kind kind, Rect area, const std::wstring& exe, int index) { targets_.push_back({kind, exe, index, area}); }

bool Panel::hovered(Kind kind, const std::wstring& exe, int index) const { return hover_.same({kind, exe, index, {}}); }

Panel::Target Panel::at(LPARAM position) const {
    const float x = float(GET_X_LPARAM(position)) / scale_, y = float(GET_Y_LPARAM(position)) / scale_;
    for (auto& t : targets_)
        if (t.area.contains(x, y)) return t;
    return {};
}

void Panel::press(const Target& t) {
    switch (t.kind) {
        case Kind::Protection: actions_.setProtection(!(model_.status.enabled && model_.status.pauseLeftMs <= 0)); break;
        case Kind::Mode: return chooseMode(t);
        case Kind::Sensitivity: actions_.setSensitivity(Sensitivity(t.index)); break;
        case Kind::Delay: actions_.setDelay(!model_.delay); break;
        case Kind::Startup: actions_.setStartup(!model_.startsWithWindows); break;
        case Kind::Restore: actions_.restore(); break;
        case Kind::About: actions_.about(); break;
        case Kind::None: return;
    }
    refresh();
}

void Panel::chooseMode(const Target& t) {
    const auto row = std::find_if(model_.rows.begin(), model_.rows.end(), [&](auto& r) { return r.exe == t.exe; });
    if (row == model_.rows.end()) return;
    const HMENU menu = CreatePopupMenu();
    appendModeItems(menu, 1, row->mode, resolve(Mode::Auto, row->exe));
    POINT corner{int(t.area.right() * scale_), int(t.area.bottom() * scale_)};
    ClientToScreen(window_, &corner);
    inMenu_ = true;
    const int chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_TOPALIGN, corner.x, corner.y, window_, nullptr);
    inMenu_ = false;
    DestroyMenu(menu);
    if (chosen > 0) actions_.setMode(t.exe, Mode(chosen - 1));
    if (GetForegroundWindow() != window_) return close();
    refresh();
}

void Panel::moveFocus(int step) {
    if (targets_.empty()) return;
    const int n = int(targets_.size());
    const auto now = std::find_if(targets_.begin(), targets_.end(), [&](auto& t) { return t.same(focus_); });
    const int index = now == targets_.end() ? (step > 0 ? 0 : n - 1) : (int(now - targets_.begin()) + step + n) % n;
    // Leaving the last visible row downwards (or the first upwards) scrolls.
    if (now != targets_.end() && now->kind == Kind::Mode && targets_[size_t(index)].kind != Kind::Mode) {
        const int rows = int(model_.rows.size());
        const auto row = std::find_if(model_.rows.begin(), model_.rows.end(), [&](auto& r) { return r.exe == focus_.exe; });
        const int next = int(row - model_.rows.begin()) + step;
        if (next >= 0 && next < rows) {
            scroll_ += step;
            focus_ = {Kind::Mode, model_.rows[size_t(next)].exe, 0, {}};
            return refresh();
        }
    }
    focus_ = targets_[size_t(index)];
}

void Panel::key(WPARAM code) {
    showFocus_ = true;
    switch (code) {
        case VK_ESCAPE: return close();
        case VK_TAB: moveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); break;
        case VK_DOWN:
        case VK_RIGHT: moveFocus(1); break;
        case VK_UP:
        case VK_LEFT: moveFocus(-1); break;
        case VK_SPACE:
        case VK_RETURN: {
            const auto now = std::find_if(targets_.begin(), targets_.end(), [&](auto& t) { return t.same(focus_); });
            if (now != targets_.end()) return press(Target(*now));
            break;
        }
    }
    InvalidateRect(window_, nullptr, FALSE);
}

// ------------------------------------------------------------------ drawing
void Panel::paint() {
    if (!canvas_ || !canvas_->begin(window_, scale_)) return;
    targets_.clear();
    const Theme theme = Theme::current();
    canvas_->fill({0, 0, kWidth, height() + 1}, theme.back);
    drawHeader(theme);
    float y = kHeader;
    for (int i = 0; i < visibleRows(); ++i, y += kRow) drawRow(theme, model_.rows[size_t(scroll_ + i)], y);
    if (model_.rows.empty()) {
        canvas_->text({kPad, y, kWidth - 2 * kPad, kEmpty}, L"Apps appear here as soon as they play sound.", Font::Body, theme.quiet);
        y += kEmpty;
    } else if (int(model_.rows.size()) > kMaxRows) {
        const float all = kRow * kMaxRows, part = all * kMaxRows / float(model_.rows.size());
        canvas_->fill({kWidth - 5, kHeader + (all - part) * float(scroll_) / float(model_.rows.size() - kMaxRows), 3, part}, theme.line, 1.5f);
    }
    drawFooter(theme, y);
    if (showFocus_)
        for (auto& t : targets_)
            if (t.same(focus_)) canvas_->stroke(t.area.grown(2), theme.text, 7, 2);
    canvas_->end();
}

void Panel::drawSwitch(const Theme& theme, Rect r, bool on) {
    const float knob = r.h - 8;
    if (on) canvas_->fill(r, theme.guard, r.h / 2);
    else canvas_->stroke(r, theme.quiet, r.h / 2, 1.5f);
    canvas_->fill({on ? r.right() - knob - 4 : r.x + 4, r.y + 4, knob, knob}, on ? theme.onGuard : theme.quiet, knob / 2);
}

void Panel::drawHeader(const Theme& theme) {
    const Status& s = model_.status;
    const bool on = s.enabled && s.pauseLeftMs <= 0;
    const int which = !on ? 2 : s.holding.empty() ? 0 : 1;
    if (!marks_[which]) {
        const int ids[] = {IDI_APP, IDI_ACTIVE, IDI_OFF};
        const int size = int(std::lround(44 * scale_));
        marks_[which] = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(ids[which]), IMAGE_ICON, size, size, 0));
    }
    canvas_->icon(marks_[which], {kPad, 16, 44, 44});
    const float x = kPad + 44 + 12, right = kWidth - kPad - 44 - 10;
    const bool two = !model_.lastCatch.empty();
    canvas_->text({x, two ? 16.f : 26.f, right - x, 24}, statusText(s), Font::Title, which == 1 ? theme.loud : theme.text);
    if (two) canvas_->text({x, 39, right - x, 18}, model_.lastCatch, Font::Small, theme.quiet);
    const Rect toggle{kWidth - kPad - 44, 26, 44, 24};
    drawSwitch(theme, toggle, on);
    add(Kind::Protection, toggle);
}

void Panel::drawRow(const Theme& theme, const AppView& row, float y) {
    const bool off = row.mode == Mode::Off || !model_.status.enabled || model_.status.pauseLeftMs > 0;
    const bool held = row.state == State::Ducked || row.state == State::Muted;
    canvas_->fill({kPad, y, kWidth - 2 * kPad, 1}, theme.line);

    const Rect icon{kPad, y + 16, 28, 28};
    const auto& name = programs_.name(row.exe, row.path);
    if (const HICON h = programs_.icon(row.exe, row.path, int(std::lround(28 * scale_)))) {
        canvas_->icon(h, icon);
    } else {
        canvas_->fill(icon, theme.track, 6);
        canvas_->text(icon, std::wstring_view(name).substr(0, 1), Font::Strong, theme.quiet, Align::Center);
    }

    // Mode button.
    const std::wstring label = row.mode == Mode::Auto ? profileLabel(row.profile) : modeLabel(row.mode);
    const float buttonW = canvas_->textWidth(label, Font::Small) + 34;
    const Rect button{kWidth - kPad - buttonW, y + 8, buttonW, 26};
    canvas_->fill(button, hovered(Kind::Mode, row.exe) ? theme.track : theme.raised, 6);
    canvas_->stroke(button, theme.line, 6);
    canvas_->text({button.x + 10, button.y, buttonW - 30, button.h}, label, Font::Small, theme.text);
    canvas_->chevron(button.right() - 13, button.y + button.h / 2, theme.quiet);
    add(Kind::Mode, button, row.exe);

    // Name, and what happened to it.
    const float x = icon.right() + 12, nameRight = button.x - 10;
    const float nameW = std::min(canvas_->textWidth(name, Font::Strong) + 1, nameRight - x);
    canvas_->text({x, y + 10, nameW, 22}, name, Font::Strong, row.playing ? theme.text : theme.quiet);
    const auto caught = model_.catches.find(row.exe);
    const std::wstring note = rowNote(row, model_.duckPercent, caught == model_.catches.end() ? 0 : caught->second);
    if (!note.empty() && nameRight - x - nameW > 50)
        canvas_->text({x + nameW + 8, y + 11, nameRight - x - nameW - 8, 22}, note, Font::Small, held ? theme.loud : theme.quiet);

    // The level bar runs into the app's stop. What is past the stop is held back.
    const Rect track{x, y + 41, kWidth - kPad - x, 6};
    canvas_->fill(track, theme.track, 3);
    const float level = row.playing ? float(meterPosition(row.levelDb)) * track.w : 0;
    const float stop = float(meterPosition(row.thresholdDb)) * track.w;
    if (level > 1) canvas_->fill({track.x, track.y, std::max(level, 6.f), track.h}, off ? theme.quiet : theme.guard, 3);
    if (off) return;
    if (level > stop) canvas_->fill({track.x + stop, track.y, level - stop, track.h}, theme.loud, 3);
    canvas_->fill({track.x + stop - 1.5f, track.y - 4, 3, track.h + 8}, theme.back);
    canvas_->fill({track.x + stop - 1, track.y - 4, 2, track.h + 8}, held ? theme.loud : theme.text, 1);
}

void Panel::drawFooter(const Theme& theme, float y) {
    canvas_->fill({0, y, kWidth, kFooter + 1}, theme.raised);
    canvas_->fill({0, y, kWidth, 1}, theme.line);

    // Sensitivity
    canvas_->text({kPad, y + 12, 90, 30}, L"Sensitivity", Font::Body, theme.text);
    const Rect group{kWidth - kPad - 234, y + 12, 234, 30};
    canvas_->fill(group, theme.back, 7);
    canvas_->stroke(group, theme.line, 7);
    const wchar_t* names[] = {L"Relaxed", L"Balanced", L"Strict"};
    for (int i = 0; i < 3; ++i) {
        const Rect part{group.x + 3 + 76 * float(i), group.y + 3, 76, 24};
        const bool chosen = int(model_.sensitivity) == i;
        if (chosen) canvas_->fill(part, theme.guard, 5);
        else if (hovered(Kind::Sensitivity, {}, i)) canvas_->fill(part, theme.track, 5);
        canvas_->text(part, names[i], Font::Small, chosen ? theme.onGuard : theme.text, Align::Center);
        add(Kind::Sensitivity, part, {}, i);
    }

    // Delay mode
    const Rect delay{kWidth - kPad - 44, y + 60, 44, 24};
    canvas_->text({kPad, y + 52, delay.x - 10 - kPad, 22}, L"Delay voice chat (beta)", Font::Body, theme.text);
    canvas_->text({kPad, y + 73, delay.x - 10 - kPad, 18},
                  model_.delayDropped ? L"Switched off, because the app had to restart." : L"Cuts blasts before you hear them. Adds 0.06 s.",
                  Font::Small, theme.quiet);
    drawSwitch(theme, delay, model_.delay);
    add(Kind::Delay, delay);

    // Start with Windows
    canvas_->text({kPad, y + 104, 200, 30}, L"Start with Windows", Font::Body, theme.text);
    const Rect toggle{kWidth - kPad - 44, y + 107, 44, 24};
    drawSwitch(theme, toggle, model_.startsWithWindows);
    add(Kind::Startup, toggle);

    // Actions
    const std::wstring restore = L"Restore all volumes now";
    const Rect button{kPad, y + 148, canvas_->textWidth(restore, Font::Small) + 28, 30};
    canvas_->fill(button, hovered(Kind::Restore) ? theme.track : theme.back, 6);
    canvas_->stroke(button, theme.line, 6);
    canvas_->text(button, restore, Font::Small, theme.text, Align::Center);
    add(Kind::Restore, button);
    const std::wstring about = L"About version " AE_VERSION_W;
    const float aboutW = canvas_->textWidth(about, Font::Small);
    const Rect link{kWidth - kPad - aboutW, y + 148, aboutW, 30};
    canvas_->text(link, about, Font::Small, hovered(Kind::About) ? theme.text : theme.quiet);
    if (hovered(Kind::About)) canvas_->fill({link.x, link.y + 23, link.w, 1}, theme.text);
    add(Kind::About, link);
}

}  // namespace ae
