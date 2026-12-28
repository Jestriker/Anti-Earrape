// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/canvas.h"
#include "app/programs.h"
#include "app/style.h"
#include "engine/outputs.h"

namespace ae {

struct SetupAnswers {
    std::wstring output;           // empty: all outputs
    std::set<std::wstring> focus;  // empty: every app
    bool startsWithWindows = true, update = true, delay = false;
};

// The three questions of the first start. They can be asked again later, and
// the tray menu has all of them too.
class Setup {
public:
    // `look` finds the apps that are there right now. `finished` gets nothing if
    // the window was closed without an answer.
    Setup(Programs& programs, std::function<std::vector<SoundApp>()> look, std::function<void(const SetupAnswers*)> finished);
    ~Setup();
    void open(SetupAnswers answers, std::vector<Output> outputs, std::vector<SoundApp> apps, bool protecting);
    void show();  // brings it back to the front
    bool isOpen() const { return window_ != nullptr; }
    bool owns(HWND window) const { return window_ && window == window_; }

private:
    enum class Page { Output, Apps, Options };
    enum class Mark { Radio, Check, Switch };
    enum class Kind { None, Row, Back, Next };
    struct Row {
        Mark mark = Mark::Radio;
        bool on = false;
        std::wstring label, note;
        const SoundApp* app = nullptr;
    };
    struct Target {
        Kind kind = Kind::None;
        int index = 0;
        Rect area;
        bool same(const Target& o) const { return kind == o.kind && index == o.index; }
    };

    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void place();
    void close(bool done);
    void turn(int step);
    void arrange();
    void lookAgain();
    std::vector<Row> rows() const;
    float rowHeight() const;
    int visibleRows() const;
    void press(const Target&);
    void key(WPARAM);
    void moveFocus(int step);
    void scrollBy(int step);
    Target at(LPARAM position) const;
    void paint();
    void drawRow(const Theme&, const Row&, Rect, bool hovered);

    Programs& programs_;
    std::function<std::vector<SoundApp>()> look_;
    std::function<void(const SetupAnswers*)> finished_;
    HWND window_ = nullptr;
    std::unique_ptr<Canvas> canvas_;
    SetupAnswers answers_;
    std::vector<Output> outputs_;
    std::vector<SoundApp> apps_;
    Page page_ = Page::Output;
    int scroll_ = 0;
    float scale_ = 1, list_ = 0;  // height of the list: less on a small screen
    bool protecting_ = true;
    std::vector<Target> targets_;
    Target focus_, hover_, pressed_;
    bool showFocus_ = false;
    HICON mark_ = nullptr;
};

}  // namespace ae
