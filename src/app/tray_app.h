// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "app/launch.h"
#include "app/panel.h"
#include "app/programs.h"
#include "engine/audio_engine.h"

namespace ae {

class TrayApp {
public:
    explicit TrayApp(const Launch& launch);
    ~TrayApp();
    int run();

    static HWND findRunning(const Launch& launch);

private:
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);

    void keepGuard();
    bool addIcon();
    void updateIcon();
    void openPanel();
    void showMenu(POINT at);
    void command(UINT id);

    bool paused() const { return pausedUntil_ > GetTickCount64(); }
    bool protecting() const { return settings_.enabled && !paused(); }
    void setProtection(bool on);
    void pause(int minutes);
    void setMode(const std::wstring& exe, Mode mode);
    void setSensitivity(Sensitivity);
    void setStartup(bool on);
    void setDelay(bool on);
    void applySettings(bool save = true);
    void takeCatches();
    PanelModel model();
    std::vector<AppView> rows() const;

    Launch launch_;
    Pulse pulse_;   // before the guard, which listens to it
    Handle guard_;  // the guard process, watched in run()
    ULONGLONG guardAt_ = 0;
    HWND window_ = nullptr;
    EngineSettings settings_;
    AudioEngine engine_;
    Programs programs_;
    std::unique_ptr<Panel> panel_;
    HICON icons_[3]{};
    ULONGLONG pausedUntil_ = 0;
    ULONGLONG showActiveUntil_ = 0;
    bool lowered_ = false;
    bool startup_ = false;
    bool viewing_ = false;
    bool saveFailing_ = false;
    bool delayDropped_ = false;  // switched off after a crash, not by the user

    std::mutex mutex_;                // guards arrived_, filled by the engine thread
    std::vector<CatchEvent> arrived_;
    std::map<std::wstring, int> catches_;
    std::wstring lastName_, lastTime_;
    ULONGLONG lastAt_ = 0;
    std::vector<std::wstring> menuApps_;
};

}  // namespace ae
