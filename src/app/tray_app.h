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
#include "app/setup.h"
#include "app/update.h"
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
    void openSetup();
    void finishSetup(const SetupAnswers* answers);

    bool paused() const { return pausedUntil_ > GetTickCount64(); }
    bool protecting() const { return settings_.enabled && !paused(); }
    void setProtection(bool on);
    void pause(int minutes);
    void setMode(const std::wstring& exe, Mode mode);
    void setUpdate(bool on);
    void setOutput(const std::wstring& id);
    bool readStartup() const;
    void setSensitivity(Sensitivity);
    void setStartup(bool on);
    void setDelay(bool on);
    void applySettings(bool save = true);
    void takeEvents();
    void report(const CatchEvent& e, const char* what);  // from the engine thread
    void saveLearned();

    void lookForUpdate();
    void updateChecked();
    void updateWhenQuiet();
    bool installUpdate();
    void updateNow();
    void notify(const std::wstring& text);

    PanelModel model();
    std::vector<AppView> rows();

    Launch launch_;
    Pulse pulse_;   // before the guard, which listens to it
    Handle guard_;  // the guard process, watched in run()
    ULONGLONG guardAt_ = 0;
    HWND window_ = nullptr;
    EngineSettings settings_;
    AudioEngine engine_;
    Programs programs_;
    std::unique_ptr<Panel> panel_;
    std::unique_ptr<Setup> setup_;
    std::unique_ptr<Updater> updater_;
    Handle successor_;  // the new version, until it takes over
    bool askedForUpdate_ = false;
    HICON icons_[3]{};
    ULONGLONG pausedUntil_ = 0;
    ULONGLONG showActiveUntil_ = 0;
    bool lowered_ = false;
    bool startup_ = false;
    bool viewing_ = false;
    bool saveFailing_ = false;
    bool delayDropped_ = false;  // switched off after a crash, not by the user

    struct Event {
        CatchEvent about;
        const char* what;  // one of the constants in the .cpp
    };
    std::mutex mutex_;                // guards arrived_, filled by the engine thread
    std::vector<Event> arrived_;
    std::string learnedText_;         // as it is on disk
    std::wstring taught_;
    ULONGLONG taughtUntil_ = 0;
    std::vector<SoundApp> running_;  // looked for now and then while somebody is looking
    ULONGLONG lookAt_ = 0;
    std::map<std::wstring, int> catches_;
    std::wstring lastName_, lastTime_;
    ULONGLONG lastAt_ = 0;
    std::vector<std::wstring> menuApps_;
    std::vector<Output> outputs_;  // as of when the menu or the panel was opened
    std::wstring unguarded_;       // the output in use, if another one was chosen
    void readOutputs();
};

}  // namespace ae
