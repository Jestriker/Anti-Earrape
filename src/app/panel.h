// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/canvas.h"
#include "app/logic.h"
#include "app/programs.h"
#include "app/style.h"

namespace ae {

struct PanelModel {
    Status status;
    std::wstring lastCatch;  // one ready-made sentence, or empty
    Sensitivity sensitivity = Sensitivity::Balanced;
    double duckPercent = 5;
    bool delay = false, delayDropped = false;  // delay mode, and whether a crash switched it off
    bool startsWithWindows = false;
    std::wstring taught;      // what came of the last answer, or empty
    std::wstring newVersion;  // one that can be installed, or empty
    std::vector<AppView> rows;
    std::map<std::wstring, int> catches;  // by program, since the app started
};

struct PanelActions {
    std::function<PanelModel()> read;
    std::function<void(bool)> setProtection;
    std::function<void(const std::wstring& exe, Mode)> setMode;
    std::function<void(Sensitivity)> setSensitivity;
    std::function<void(bool)> setDelay;
    std::function<void(bool)> setStartup;
    std::function<void()> restore;
    std::function<void(Answer)> teach;
    std::function<void()> setUp;
    std::function<void()> about;
    std::function<void()> update;
};

// Adds "Automatic, Voice, Game, Media, Leave alone" to a menu.
void appendModeItems(HMENU menu, UINT firstId, Mode current, Profile automatic);
constexpr int kModeCount = 5;

// The small window above the tray icon. It exists only while it is open.
class Panel {
public:
    Panel(HWND owner, Programs& programs, PanelActions actions);
    ~Panel();
    void open(RECT anchor);  // near this screen rectangle
    void close();
    bool isOpen() const { return window_ != nullptr; }
    bool closedJustNow() const { return GetTickCount64() - closedAt_ < 300; }
    void refresh();

private:
    enum class Kind { None, Protection, Mode, Missed, Wrong, Sensitivity, Delay, Startup, Restore, SetUp, About };
    struct Target {
        Kind kind = Kind::None;
        std::wstring exe;
        int index = 0;
        Rect area;
        bool same(const Target& o) const { return kind == o.kind && exe == o.exe && index == o.index; }
    };

    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void place();
    float height() const;
    void paint();
    void drawHeader(const Theme&);
    void drawRow(const Theme&, const AppView&, float y);
    void drawFooter(const Theme&, float y);
    void add(Kind, Rect, const std::wstring& exe = {}, int index = 0);
    bool hovered(Kind kind, const std::wstring& exe = {}, int index = 0) const;
    Target at(LPARAM position) const;
    void press(const Target&);
    void chooseMode(const Target&);
    void moveFocus(int step);
    void key(WPARAM);
    int visibleRows() const;

    HWND owner_, window_ = nullptr;
    Programs& programs_;
    PanelActions actions_;
    std::unique_ptr<Canvas> canvas_;
    PanelModel model_;
    std::vector<Target> targets_;
    Target focus_, hover_, pressed_;
    bool showFocus_ = false, inMenu_ = false;
    int scroll_ = 0, mostRows_ = 6;
    float scale_ = 1;
    RECT anchor_{};
    HICON marks_[3]{};
    ULONGLONG closedAt_ = 0;
};

}  // namespace ae
