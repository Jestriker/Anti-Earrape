// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/setup.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <format>

#include "app/resource.h"

namespace ae {

namespace {
constexpr wchar_t kClass[] = L"AntiEarrapeSetup";
constexpr float kWidth = 480, kPad = 24, kHeader = 92, kList = 368, kFooter = 64, kRow = 46, kTallRow = 64;
constexpr int kPages = 3;
constexpr UINT_PTR kLookTimer = 1;
constexpr UINT kLookMs = 2000;
}  // namespace

Setup::Setup(Programs& programs, std::function<std::vector<SoundApp>()> look, std::function<void(const SetupAnswers*)> finished)
    : programs_(programs), look_(std::move(look)), finished_(std::move(finished)) {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
}

Setup::~Setup() {
    if (window_) DestroyWindow(std::exchange(window_, nullptr));
    if (mark_) DestroyIcon(mark_);
}

void Setup::show() {
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

void Setup::open(SetupAnswers answers, std::vector<Output> outputs, std::vector<SoundApp> apps, bool protecting) {
    if (window_) return show();
    protecting_ = protecting;
    answers_ = std::move(answers);
    outputs_ = std::move(outputs);
    apps_ = look_();  // what is there right now, then what was before
    addNew(apps_, apps);
    page_ = Page::Output;
    scroll_ = 0;
    focus_ = hover_ = pressed_ = {};
    showFocus_ = false;
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    CreateWindowExW(WS_EX_APPWINDOW, kClass, L"Set up Anti-Earrape", style, CW_USEDEFAULT, CW_USEDEFAULT, 10, 10, nullptr, nullptr,
                    GetModuleHandleW(nullptr), this);
    if (!window_) return;
    canvas_ = std::make_unique<Canvas>();
    SetTimer(window_, kLookTimer, kLookMs, nullptr);
    place();
    show();
}

void Setup::place() {
    const BOOL dark = !appsUseLightTheme();
    DwmSetWindowAttribute(window_, 20, &dark, sizeof dark);  // DWMWA_USE_IMMERSIVE_DARK_MODE
    MONITORINFO info{sizeof info};
    GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTOPRIMARY), &info);
    const UINT dpi = GetDpiForWindow(window_);
    scale_ = float(dpi) / 96;
    const RECT& work = info.rcWork;
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, DWORD(GetWindowLongPtrW(window_, GWL_STYLE)), FALSE, DWORD(GetWindowLongPtrW(window_, GWL_EXSTYLE)), dpi);
    const float room = float(work.bottom - work.top - (frame.bottom - frame.top)) / scale_;
    list_ = std::clamp(std::floor(room) - kHeader - kFooter, kPages * kTallRow, kList);
    const int w = int(std::lround(kWidth * scale_)) + frame.right - frame.left,
              h = int(std::lround((kHeader + list_ + kFooter) * scale_)) + frame.bottom - frame.top;
    SetWindowPos(window_, nullptr, std::max(work.left, (work.left + work.right - w) / 2), std::max(work.top, (work.top + work.bottom - h) / 2), w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    if (mark_) DestroyIcon(mark_);
    const int size = int(std::lround(44 * scale_));
    mark_ = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, size, size, 0));
    InvalidateRect(window_, nullptr, FALSE);
}

void Setup::close(bool done) {
    if (!window_) return;
    DestroyWindow(std::exchange(window_, nullptr));
    canvas_.reset();
    programs_.dropIcons();
    const SetupAnswers answers = answers_;
    finished_(done ? &answers : nullptr);
}

void Setup::turn(int step) {
    const int next = int(page_) + step;
    if (next >= kPages) return close(true);
    page_ = Page(std::max(next, 0));
    if (page_ == Page::Apps) arrange();
    scroll_ = 0;
    focus_ = {};
    if (showFocus_) focus_.kind = Kind::Row;
    hover_ = {};
    InvalidateRect(window_, nullptr, FALSE);
}

// Voice apps on top, and what is chosen above everything.
void Setup::arrange() {
    std::ranges::stable_sort(apps_, std::greater{}, [&](const SoundApp& app) {
        return 2 * int(answers_.focus.contains(app.exe)) + int(classify(app.exe) == Profile::Voice);
    });
}

// Somebody may start their voice app only now. With the mouse on the list it goes
// to the end: if the rows moved, a click could hit the wrong one.
void Setup::lookAgain() {
    if (!addNew(apps_, look_())) return;
    if (hover_.kind != Kind::Row && focus_.kind != Kind::Row) arrange();
    InvalidateRect(window_, nullptr, FALSE);
}

// ------------------------------------------------------------------ content
std::vector<Setup::Row> Setup::rows() const {
    std::vector<Row> out;
    if (page_ == Page::Output) {
        const bool known = std::ranges::any_of(outputs_, [&](auto& o) { return o.id == answers_.output; });
        out.push_back({Mark::Radio, !known, L"All outputs", L"Safest"});
        for (auto& o : outputs_) out.push_back({Mark::Radio, o.id == answers_.output, o.name, o.standard ? L"In use now" : L""});
    } else if (page_ == Page::Apps) {
        out.push_back({Mark::Radio, answers_.focus.empty(), L"Every app", L"Safest"});
        for (auto& app : apps_)
            out.push_back({Mark::Check, answers_.focus.contains(app.exe), programs_.name(app.exe, app.path),
                           classify(app.exe) == Profile::Voice ? L"Voice chat" : L"", &app});
    } else {
        out.push_back({Mark::Switch, answers_.startsWithWindows, L"Start with Windows", L"Quietly, as an icon next to the clock."});
        out.push_back({Mark::Switch, answers_.update, L"Update by itself", L"Asks GitHub once a day. Sends nothing about you."});
        out.push_back({Mark::Switch, answers_.delay, L"Delay voice chat (beta)", L"Cuts blasts before you hear them, but voices come 0.06 s later."});
    }
    return out;
}

float Setup::rowHeight() const { return page_ == Page::Options ? kTallRow : kRow; }
int Setup::visibleRows() const { return int(list_ / rowHeight()); }

void Setup::press(const Target& t) {
    if (t.kind == Kind::Back) return turn(-1);
    if (t.kind == Kind::Next) return turn(1);
    if (t.kind != Kind::Row) return;
    const size_t i = size_t(t.index);
    if (page_ == Page::Output) {
        answers_.output = i == 0 ? L"" : outputs_[i - 1].id;
    } else if (page_ == Page::Apps) {
        if (i == 0) answers_.focus.clear();
        else if (!answers_.focus.erase(apps_[i - 1].exe)) answers_.focus.insert(apps_[i - 1].exe);
    } else {
        bool* const options[] = {&answers_.startsWithWindows, &answers_.update, &answers_.delay};
        *options[i] = !*options[i];
    }
    InvalidateRect(window_, nullptr, FALSE);
}

// ------------------------------------------------------------------ input
LRESULT CALLBACK Setup::proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<Setup*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Setup*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self && self->window_ == window ? self->handle(message, w, l) : DefWindowProcW(window, message, w, l);
}

LRESULT Setup::handle(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
        case WM_PAINT:
            paint();
            ValidateRect(window_, nullptr);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE: close(false); return 0;
        case WM_DPICHANGED: place(); return 0;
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
            const Target released = at(l), pressed = std::exchange(pressed_, {});
            if (released.kind == Kind::None || !released.same(pressed)) return 0;
            focus_ = released;
            press(released);
            return 0;
        }
        case WM_MOUSEWHEEL: scrollBy(GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1); return 0;
        case WM_KEYDOWN: key(w); return 0;
        case WM_TIMER: lookAgain(); return 0;
    }
    return DefWindowProcW(window_, message, w, l);
}

Setup::Target Setup::at(LPARAM position) const {
    const float x = float(GET_X_LPARAM(position)) / scale_, y = float(GET_Y_LPARAM(position)) / scale_;
    for (auto& t : targets_)
        if (t.area.contains(x, y)) return t;
    return {};
}

void Setup::scrollBy(int step) {
    scroll_ = std::clamp(scroll_ + step, 0, std::max(0, int(rows().size()) - visibleRows()));
    InvalidateRect(window_, nullptr, FALSE);
}

// Rows, then the buttons, and around again.
void Setup::moveFocus(int step) {
    std::vector<Target> all;
    const int n = int(rows().size());
    for (int i = 0; i < n; ++i) all.push_back({Kind::Row, i, {}});
    if (page_ != Page::Output) all.push_back({Kind::Back, 0, {}});
    all.push_back({Kind::Next, 0, {}});
    const auto now = std::ranges::find_if(all, [&](auto& t) { return t.same(focus_); });
    const int count = int(all.size());
    focus_ = all[size_t(now == all.end() ? (step > 0 ? 0 : count - 1) : (int(now - all.begin()) + step + count) % count)];
    if (focus_.kind != Kind::Row) return;
    if (focus_.index < scroll_) scroll_ = focus_.index;
    if (focus_.index >= scroll_ + visibleRows()) scroll_ = focus_.index - visibleRows() + 1;
}

void Setup::key(WPARAM code) {
    showFocus_ = true;
    switch (code) {
        case VK_ESCAPE: return close(false);
        case VK_TAB: moveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); break;
        case VK_DOWN:
        case VK_RIGHT: moveFocus(1); break;
        case VK_UP:
        case VK_LEFT: moveFocus(-1); break;
        case VK_SPACE: return press(focus_);
        case VK_RETURN: return press(focus_.kind == Kind::Back ? focus_ : Target{Kind::Next, 0, {}});
    }
    InvalidateRect(window_, nullptr, FALSE);
}

// ------------------------------------------------------------------ drawing
void Setup::paint() {
    if (!canvas_ || !canvas_->begin(window_, scale_)) return;
    targets_.clear();
    const Theme theme = Theme::current();
    canvas_->fill({0, 0, kWidth, kHeader + list_ + kFooter + 1}, theme.back);

    const wchar_t *titles[] = {L"Where do you listen?", L"Which apps do you use?", L"How should it run?"},
                  *notes[] = {L"Pick one, and only that is guarded. Unplug it, and all are.",
                              L"Pick yours, and only those are guarded.", L"You can change all of this later, from the icon by the clock."};
    canvas_->icon(mark_, {kPad, 22, 44, 44});
    const float x = kPad + 44 + 14;
    canvas_->text({x, 21, kWidth - x - kPad - 60, 26}, titles[int(page_)], Font::Title, theme.text);
    canvas_->text({x, 47, kWidth - x - kPad, 20}, notes[int(page_)], Font::Small, theme.quiet);
    canvas_->text({kWidth - kPad - 60, 21, 60, 26}, std::format(L"{} of {}", int(page_) + 1, kPages), Font::Small, theme.quiet, Align::Right);

    const auto all = rows();
    const float h = rowHeight();
    const int shown = visibleRows(), n = int(all.size());
    scroll_ = std::clamp(scroll_, 0, std::max(0, n - shown));
    for (int i = 0; i < std::min(shown, n); ++i) {
        const int index = scroll_ + i;
        const Rect area{kPad - 8, kHeader + h * float(i), kWidth - 2 * kPad + 16, h};
        targets_.push_back({Kind::Row, index, area});
        drawRow(theme, all[size_t(index)], area, hover_.same(targets_.back()));
    }
    if (n > shown) {
        const float part = list_ * float(shown) / float(n);
        canvas_->fill({kWidth - 8, kHeader + (list_ - part) * float(scroll_) / float(n - shown), 3, part}, theme.quiet, 1.5f);
    }

    const float y = kHeader + list_;
    canvas_->fill({0, y, kWidth, kFooter + 1}, theme.raised);
    canvas_->fill({0, y, kWidth, 1}, theme.line);
    const Rect next{kWidth - kPad - 132, y + 15, 132, 34}, back{kPad, y + 15, 88, 34};
    if (page_ != Page::Output) {
        targets_.push_back({Kind::Back, 0, back});
        drawButton(*canvas_, theme, back, L"Back", hover_.kind == Kind::Back);
    }
    targets_.push_back({Kind::Next, 0, next});
    drawButton(*canvas_, theme, next, page_ != Page::Options ? L"Next" : protecting_ ? L"Start guarding" : L"Save", hover_.kind == Kind::Next, true);

    if (showFocus_)
        for (auto& t : targets_)
            if (t.same(focus_)) canvas_->stroke(t.kind == Kind::Row ? t.area.grown(-2) : t.area.grown(2), theme.text, 7, 2);
    canvas_->end();
}

void Setup::drawRow(const Theme& theme, const Row& row, Rect r, bool hovered) {
    if (hovered) canvas_->fill(r.grown(-2), theme.raised, 7);
    if (row.mark == Mark::Switch) {
        const Rect toggle{r.right() - 8 - 44, r.y + (r.h - 24) / 2, 44, 24};
        canvas_->text({r.x + 8, r.y + 11, toggle.x - r.x - 18, 22}, row.label, Font::Strong, theme.text);
        canvas_->text({r.x + 8, r.y + 32, toggle.x - r.x - 18, 18}, row.note, Font::Small, theme.quiet);
        return drawSwitch(*canvas_, theme, toggle, row.on);
    }
    const Rect mark{r.x + 10, r.y + (r.h - 20) / 2, 20, 20};
    const float round = row.mark == Mark::Radio ? 10.f : 5.f;
    if (row.on) canvas_->fill(mark, theme.guard, round);
    else canvas_->stroke(mark, theme.quiet, round, 1.5f);
    if (row.on && row.mark == Mark::Check) canvas_->tick(mark, theme.onGuard);
    if (row.on && row.mark == Mark::Radio) canvas_->fill(mark.grown(-6), theme.onGuard, 4);
    float x = mark.right() + 14;
    if (row.app) {
        const Rect icon{x, r.y + (r.h - 24) / 2, 24, 24};
        if (const HICON h = programs_.icon(row.app->exe, row.app->path, int(std::lround(24 * scale_)))) {
            canvas_->icon(h, icon);
        } else {
            canvas_->fill(icon, theme.track, 5);
            canvas_->text(icon, std::wstring_view(row.label).substr(0, 1), Font::Strong, theme.quiet, Align::Center);
        }
        x = icon.right() + 12;
    }
    const float noteW = row.note.empty() ? 0 : canvas_->textWidth(row.note, Font::Small) + 1;
    canvas_->text({x, r.y, r.right() - 10 - noteW - 10 - x, r.h}, row.label, Font::Body, theme.text);
    if (noteW > 0) canvas_->text({r.right() - 10 - noteW, r.y, noteW, r.h}, row.note, Font::Small, theme.quiet);
}

}  // namespace ae
