// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/tray_app.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <format>

#include "app/resource.h"
#include "app/startup.h"
#include "app/version.h"
#include "engine/file.h"

namespace ae {

namespace {
constexpr UINT kTrayMessage = WM_APP + 1, kCaughtMessage = WM_APP + 2, kLoweredMessage = WM_APP + 3,
               kSaveMessage = WM_APP + 4, kUpdateMessage = WM_APP + 5;
constexpr UINT_PTR kIconTimer = 1, kPauseTimer = 2, kRetryTimer = 3, kGuardTimer = 4, kLearnedTimer = 5, kLookTimer = 6, kQuietTimer = 7,
                   kProvenTimer = 8, kSuccessorTimer = 9;
constexpr UINT kMinute = 60000, kHour = 60 * kMinute;
constexpr size_t kMostHistory = 200 * 1024;
// What the history file says about a loud moment.
constexpr const char *kCaught = "caught", *kLetThrough = "let through", *kSaidMissed = "told: missed", *kSaidWrong = "told: wrong";
constexpr wchar_t kWebsite[] = L"https://github.com/Jestriker/Anti-Earrape";

enum : UINT {
    kOpen = 1, kProtection, kPauseShort, kPauseLong, kRelaxed, kBalanced, kStrict, kDelay, kStartup, kRestore, kAbout, kExit,
    kMissed, kWrong, kForget, kSetUp, kUpdate, kCheck,
    kAllOutputs = 500, kFirstOutput,  // then one id per output
    kFirstApp = 1000,                 // then ten ids per app
};
UINT taskbarCreated = 0;

// Menus underline the letter after an "&".
std::wstring literal(std::wstring text) {
    for (size_t i = 0; (i = text.find(L'&', i)) != text.npos; i += 2) text.insert(i, 1, L'&');
    return text;
}

// Lets the tray menu follow the dark theme. Windows has no documented call for
// it; these two exist since 1903 and are looked up, so nothing breaks without.
void allowDarkMenus() {
    const HMODULE theme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!theme) return;
    const auto setMode = reinterpret_cast<int(WINAPI*)(int)>(reinterpret_cast<void*>(GetProcAddress(theme, MAKEINTRESOURCEA(135))));
    const auto flush = reinterpret_cast<void(WINAPI*)()>(reinterpret_cast<void*>(GetProcAddress(theme, MAKEINTRESOURCEA(136))));
    if (!setMode || !flush) return;
    setMode(1);
    flush();
}
}  // namespace

HWND TrayApp::findRunning(const Launch& launch) { return FindWindowW(launch.instanceName().c_str(), nullptr); }

TrayApp::TrayApp(const Launch& launch) : launch_(launch), pulse_(launch) {
    pulse_.setHolding(false);  // a copy that crashed may have left it on
    const auto file = readFile(launch_.settingsPath());
    if (file) {
        const EngineSettings saved = parseSettings(*file);
        settings_ = settingsAfterRestart(saved, launch_.restarts);
        delayDropped_ = settings_.delay != saved.delay;
        if (delayDropped_) writeFileAtomic(launch_.settingsPath(), serializeSettings(settings_));
    }

    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    const auto name = launch_.instanceName();
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = name.c_str();
    RegisterClassExW(&wc);
    CreateWindowExW(0, name.c_str(), L"Anti-Earrape", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
    ChangeWindowMessageFilterEx(window_, taskbarCreated, MSGFLT_ALLOW, nullptr);

    // Sound first, looks later.
    keepGuard();
    EngineOptions options;
    options.journalPath = launch_.journalPath();
    if (launch_.only) options.onlyPids = {launch_.only};
    options.calibrationDb = launch_.calibrationDb;
    if (const auto learned = readFile(launch_.learnedPath())) options.learned = parseMemories(*learned);
    learnedText_ = serializeMemories(options.learned);
    options.onCatch = [this](const CatchEvent& e) { report(e, kCaught); };
    options.onLetThrough = [this](const CatchEvent& e) { report(e, kLetThrough); };
    options.onTaught = [this](Answer answer, const std::wstring& exe, const std::wstring& path) {
        report({.exe = exe, .path = path}, answer == Answer::Missed ? kSaidMissed : kSaidWrong);
    };
    options.onLowered = [this](bool lowered) { PostMessageW(window_, kLoweredMessage, lowered, 0); };
    options.onSaveFailing = [this](bool failing) { PostMessageW(window_, kSaveMessage, failing, 0); };
    options.onHolding = [this](bool holding) { pulse_.setHolding(holding); };
    options.onBeat = [this] { pulse_.beat(); };
    engine_.start(std::move(options), settings_);

    if (!file) {  // first start
        if (!launch_.testing()) setStartsWithWindows(true);
        writeFileAtomic(launch_.settingsPath(), serializeSettings(settings_));
    } else if (!launch_.testing()) {
        refreshStartupPath();
    }
    if (keepInStartMenu(launch_.startMenuPath(), settings_.inStartMenu) && !std::exchange(settings_.inStartMenu, true))
        writeFileAtomic(launch_.settingsPath(), serializeSettings(settings_));

    allowDarkMenus();
    const int ids[] = {IDI_APP, IDI_ACTIVE, IDI_OFF};
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    for (int i = 0; i < 3; ++i)
        icons_[i] = static_cast<HICON>(LoadImageW(wc.hInstance, MAKEINTRESOURCEW(ids[i]), IMAGE_ICON, size, size, 0));
    if (!addIcon()) SetTimer(window_, kRetryTimer, 3000, nullptr);  // the taskbar is not up yet

    panel_ = std::make_unique<Panel>(window_, programs_, PanelActions{
        .read = [this] { return model(); },
        .setProtection = [this](bool on) { setProtection(on); },
        .setMode = [this](const std::wstring& exe, Mode mode) { setMode(exe, mode); },
        .setSensitivity = [this](Sensitivity s) { setSensitivity(s); },
        .setDelay = [this](bool on) { setDelay(on); },
        .setStartup = [this](bool on) { setStartup(on); },
        .restore = [this] { engine_.restoreAll(); },
        .teach = [this](Answer answer) { engine_.teach(answer); },
        .setUp = [this] { openSetup(); },
        .about = [this] { command(kAbout); },
        .update = [this] { updateNow(); },
    });
    SetTimer(window_, kLearnedTimer, kMinute, nullptr);
    SetTimer(window_, kProvenTimer, UINT(kProvenMs), nullptr);
    updater_ = std::make_unique<Updater>(launch_.updates, launch_.updateFolder(), window_, kUpdateMessage);
    SetTimer(window_, kLookTimer, launch_.testing() ? 1000 : kMinute / 2, nullptr);  // the network may not be up yet
    if (launch_.startup) return;
    settings_.setUp ? openPanel() : openSetup();
}

TrayApp::~TrayApp() {
    engine_.stop();
    saveLearned();
    setup_.reset();
    panel_.reset();
    NOTIFYICONDATAW icon{sizeof icon};
    icon.hWnd = window_;
    icon.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    for (const HICON h : icons_) DestroyIcon(h);
    if (window_) DestroyWindow(std::exchange(window_, nullptr));
}

int TrayApp::run() {
    for (;;) {
        const HANDLE guard = guard_.get();
        const DWORD count = guard ? 1 : 0;
        if (MsgWaitForMultipleObjectsEx(count, &guard, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 && count) {
            keepGuard();
            continue;
        }
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) return 0;
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (panel_->isOpen() != viewing_) engine_.setViewing(viewing_ = !viewing_);
        }
    }
}

// Starts the guard, again if something ended it.
void TrayApp::keepGuard() {
    const ULONGLONG now = GetTickCount64();
    guard_.reset();
    KillTimer(window_, kGuardTimer);
    if (!guardAt_ || now - guardAt_ > 1000) {
        guardAt_ = now;
        guard_ = startGuard(launch_);
    }
    if (!guard_) SetTimer(window_, kGuardTimer, 5000, nullptr);  // something keeps ending it: do not insist
}

LRESULT CALLBACK TrayApp::proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TrayApp*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self && self->window_ == window ? self->handle(message, w, l) : DefWindowProcW(window, message, w, l);
}

LRESULT TrayApp::handle(UINT message, WPARAM w, LPARAM l) {
    if (message == taskbarCreated) {  // Explorer was (re)started
        if (addIcon()) KillTimer(window_, kRetryTimer);
        return 0;
    }
    switch (message) {
        case kTrayMessage:
            switch (LOWORD(l)) {
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    if (!panel_->closedJustNow()) openPanel();
                    break;
                case WM_CONTEXTMENU: showMenu({GET_X_LPARAM(w), GET_Y_LPARAM(w)}); break;
            }
            return 0;
        case kCaughtMessage: takeEvents(); return 0;
        case kUpdateMessage: updateChecked(); return 0;
        case kLoweredMessage:
            lowered_ = w != 0;
            if (lowered_) showActiveUntil_ = GetTickCount64() + 2000;  // long enough to notice
            updateIcon();
            return 0;
        case kSaveMessage:
            saveFailing_ = w != 0;
            updateIcon();
            return 0;
        case WM_TIMER:
            if (w == kGuardTimer) keepGuard();
            if (w == kRetryTimer && addIcon()) KillTimer(window_, kRetryTimer);
            if (w == kIconTimer) updateIcon();
            if (w == kPauseTimer && !paused()) applySettings(false);
            if (w == kLearnedTimer) saveLearned();
            if (w == kLookTimer) lookForUpdate();
            if (w == kQuietTimer) updateWhenQuiet();
            if (w == kProvenTimer) {
                KillTimer(window_, kProvenTimer);
                forgetReplaced();
            }
            if (w == kSuccessorTimer && WaitForSingleObject(successor_.get(), 0) == WAIT_OBJECT_0) {
                // It ended before it could take over from this copy.
                KillTimer(window_, kSuccessorTimer);
                successor_.reset();
                putReplacedBack(launch_.updateFolder(), updater_->installed());
            }
            return 0;
        case WM_CLOSE: PostQuitMessage(0); return 0;
        case WM_ENDSESSION:
            // Windows ends the process right after this returns.
            if (w) {
                engine_.stop();
                saveLearned();
            }
            return 0;
        case WM_COMMAND: command(LOWORD(w)); return 0;
    }
    return DefWindowProcW(window_, message, w, l);
}

// ------------------------------------------------------------------ tray icon
bool TrayApp::addIcon() {
    NOTIFYICONDATAW icon{sizeof icon};
    icon.hWnd = window_;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    icon.uCallbackMessage = kTrayMessage;
    icon.hIcon = icons_[protecting() ? 0 : 2];
    wcscpy_s(icon.szTip, L"Anti-Earrape");
    if (!Shell_NotifyIconW(NIM_ADD, &icon)) return false;
    icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &icon);
    updateIcon();
    return true;
}

void TrayApp::updateIcon() {
    const ULONGLONG now = GetTickCount64();
    const bool active = protecting() && (lowered_ || now < showActiveUntil_);
    if (active && !lowered_) SetTimer(window_, kIconTimer, UINT(showActiveUntil_ - now + 20), nullptr);
    else KillTimer(window_, kIconTimer);

    std::wstring tip = launch_.testing() ? L"Anti-Earrape (test copy)" : L"Anti-Earrape";
    if (!settings_.enabled) tip += L"\nProtection is off";
    else if (paused()) tip += L"\nPaused";
    if (saveFailing_) tip += L"\nCannot save volumes to disk";
    if (!lastName_.empty()) tip += std::format(L"\nLast caught {} at {}", lastName_, lastTime_);
    NOTIFYICONDATAW icon{sizeof icon};
    icon.hWnd = window_;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    icon.hIcon = icons_[!protecting() ? 2 : active ? 1 : 0];
    wcsncpy_s(icon.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &icon);
}

void TrayApp::openPanel() {
    NOTIFYICONIDENTIFIER id{sizeof id};
    id.hWnd = window_;
    id.uID = 1;
    RECT anchor{};
    if (FAILED(Shell_NotifyIconGetRect(&id, &anchor))) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        anchor = {work.right - 1, work.bottom - 1, work.right, work.bottom};
    }
    startup_ = readStartup();
    readOutputs();
    engine_.setViewing(viewing_ = true);
    panel_->open(anchor);
}

// Everything the panel can do is also in this ordinary menu, which screen
// readers and keyboards handle natively.
void TrayApp::showMenu(POINT at) {
    startup_ = readStartup();
    readOutputs();
    const HMENU menu = CreatePopupMenu(), apps = CreatePopupMenu(), sensitivity = CreatePopupMenu(), outputs = CreatePopupMenu();
    const auto check = [](bool on) { return UINT(MF_STRING | (on ? MF_CHECKED : 0)); };

    menuApps_.clear();
    for (auto& row : rows()) {
        const HMENU modes = CreatePopupMenu();
        appendModeItems(modes, kFirstApp + UINT(menuApps_.size()) * 10, row.mode, resolve(Mode::Auto, row.exe));
        AppendMenuW(apps, MF_POPUP, reinterpret_cast<UINT_PTR>(modes), literal(programs_.name(row.exe, row.path)).c_str());
        menuApps_.push_back(row.exe);
        if (menuApps_.size() == 100) break;
    }
    if (menuApps_.empty()) AppendMenuW(apps, MF_STRING | MF_GRAYED, 0, L"No app has played sound yet");
    AppendMenuW(outputs, MF_STRING, kAllOutputs, L"All outputs");
    UINT current = kAllOutputs;
    for (size_t i = 0; i < std::min(outputs_.size(), size_t(100)); ++i) {
        AppendMenuW(outputs, MF_STRING, kFirstOutput + UINT(i), literal(outputs_[i].name).c_str());
        if (outputs_[i].id == settings_.output) current = kFirstOutput + UINT(i);
    }
    CheckMenuRadioItem(outputs, kAllOutputs, kFirstOutput + 100, current, MF_BYCOMMAND);
    AppendMenuW(sensitivity, MF_STRING, kRelaxed, L"Relaxed");
    AppendMenuW(sensitivity, MF_STRING, kBalanced, L"Balanced");
    AppendMenuW(sensitivity, MF_STRING, kStrict, L"Strict");
    CheckMenuRadioItem(sensitivity, kRelaxed, kStrict, kRelaxed + UINT(settings_.sensitivity), MF_BYCOMMAND);

    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, statusText(model().status).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kOpen, L"Open");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check(protecting()), kProtection, L"Protection");
    AppendMenuW(menu, MF_STRING, kPauseShort, L"Pause for 10 minutes");
    AppendMenuW(menu, MF_STRING, kPauseLong, L"Pause for 1 hour");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMissed, L"Missed an earrape");
    AppendMenuW(menu, MF_STRING, kWrong, L"That was no earrape");
    AppendMenuW(menu, MF_STRING, kForget, L"Forget what it learned");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(apps), L"Apps");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(outputs), L"Output");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sensitivity), L"Sensitivity");
    AppendMenuW(menu, check(settings_.delay), kDelay, L"Delay voice chat (beta)");
    AppendMenuW(menu, check(startup_), kStartup, L"Start with Windows");
    AppendMenuW(menu, check(settings_.update), kUpdate, L"Update by itself");
    AppendMenuW(menu, MF_STRING, kSetUp, L"Set up");
    AppendMenuW(menu, MF_STRING, kRestore, L"Restore all volumes now");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const auto newer = updater_->newer();
    AppendMenuW(menu, MF_STRING, kCheck, newer ? (L"Get version " + versionText(*newer)).c_str() : L"Check for a new version");
    AppendMenuW(menu, MF_STRING, kAbout, L"About version " AE_VERSION_W);
    AppendMenuW(menu, MF_STRING, kExit, L"Exit");
    SetMenuDefaultItem(menu, kOpen, FALSE);

    SetForegroundWindow(window_);  // or the menu would not close on an outside click
    const UINT chosen = UINT(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, window_, nullptr));
    PostMessageW(window_, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (chosen) command(chosen);
}

void TrayApp::command(UINT id) {
    if (id >= kAllOutputs && id < kFirstApp) {
        if (id == kAllOutputs) setOutput(L"");
        else if (id - kFirstOutput < outputs_.size()) setOutput(outputs_[id - kFirstOutput].id);
        return;
    }
    if (id >= kFirstApp) {
        const size_t app = (id - kFirstApp) / 10;
        if (app < menuApps_.size()) setMode(std::wstring(menuApps_[app]), Mode((id - kFirstApp) % 10));
        return;
    }
    switch (id) {
        case kOpen: openPanel(); break;
        case kProtection: setProtection(!protecting()); break;
        case kPauseShort: pause(10); break;
        case kPauseLong: pause(60); break;
        case kRelaxed:
        case kBalanced:
        case kStrict: setSensitivity(Sensitivity(id - kRelaxed)); break;
        case kDelay: setDelay(!settings_.delay); break;
        case kStartup: setStartup(!startup_); break;
        case kRestore: engine_.restoreAll(); break;
        case kMissed: engine_.teach(Answer::Missed); break;
        case kWrong: engine_.teach(Answer::Wrong); break;
        case kForget:
            engine_.forgetLearned();
            saveLearned();
            break;
        case kSetUp: openSetup(); break;
        case kUpdate: setUpdate(!settings_.update); break;
        case kCheck: updateNow(); break;
        case kAbout: ShellExecuteW(nullptr, L"open", kWebsite, nullptr, nullptr, SW_SHOWNORMAL); break;
        case kExit: PostQuitMessage(0); break;
    }
}

// ------------------------------------------------------------------ settings
void TrayApp::applySettings(bool save) {
    EngineSettings now = settings_;
    now.enabled = protecting();
    engine_.apply(now);
    if (save) writeFileAtomic(launch_.settingsPath(), serializeSettings(settings_));
    if (!paused()) KillTimer(window_, kPauseTimer);
    updateIcon();
}

void TrayApp::setProtection(bool on) {
    pausedUntil_ = 0;
    settings_.enabled = on;
    applySettings();
}

void TrayApp::pause(int minutes) {
    settings_.enabled = true;
    pausedUntil_ = GetTickCount64() + ULONGLONG(minutes) * 60000;
    SetTimer(window_, kPauseTimer, 1000, nullptr);
    applySettings();
}

void TrayApp::setMode(const std::wstring& exe, Mode mode) {
    settings_.setMode(exe, mode);
    applySettings();
}

void TrayApp::setUpdate(bool on) {
    settings_.update = on;
    settings_.setUp = true;  // that answers the question
    applySettings();
    if (on) lookForUpdate();
}

void TrayApp::setSensitivity(Sensitivity s) {
    settings_.sensitivity = s;
    applySettings();
}

void TrayApp::setDelay(bool on) {
    settings_.delay = on;
    delayDropped_ = false;
    applySettings();
}

void TrayApp::setOutput(const std::wstring& id) {
    settings_.output = id;
    applySettings();
    readOutputs();
}

void TrayApp::readOutputs() {
    outputs_ = connectedOutputs();
    const bool chosen = std::ranges::any_of(outputs_, [&](auto& o) { return o.id == settings_.output; });
    const bool elsewhere = chosen && outputs_.front().standard && outputs_.front().id != settings_.output;
    unguarded_ = elsewhere ? outputs_.front().name : L"";
}

// A test copy never becomes the one that starts with Windows.
bool TrayApp::readStartup() const { return launch_.testing() ? startup_ : startsWithWindows(); }

void TrayApp::setStartup(bool on) {
    startup_ = on;
    if (launch_.testing()) return;
    setStartsWithWindows(on);
    startup_ = startsWithWindows();
}

// ------------------------------------------------------------------ setup
void TrayApp::openSetup() {
    if (!setup_) setup_ = std::make_unique<Setup>(programs_, [this] {
        std::vector<SoundApp> apps;
        for (auto& row : rows())
            if (!row.path.empty() && isAppToChoose(row.exe)) apps.push_back({row.exe, row.path});
        return apps;
    }, [this](const SetupAnswers* answers) { finishSetup(answers); });
    if (setup_->isOpen()) return setup_->show();
    setup_->open({.output = settings_.output, .focus = settings_.focus, .startsWithWindows = readStartup(),
                  .update = settings_.update, .delay = settings_.delay},
                 connectedOutputs(), appsThatPlayed(), protecting());
}

void TrayApp::finishSetup(const SetupAnswers* answers) {
    settings_.setUp = true;  // not answering is an answer too: do not ask again by itself
    if (!answers) {
        applySettings();
        return lookForUpdate();
    }
    settings_.output = answers->output;
    settings_.focus = answers->focus;
    for (auto& exe : settings_.focus)  // an earlier "leave alone" would win
        if (settings_.modeOf(exe) == Mode::Off) settings_.modes.erase(exe);
    settings_.update = answers->update;
    if (answers->startsWithWindows != readStartup()) setStartup(answers->startsWithWindows);
    if (answers->delay != settings_.delay) setDelay(answers->delay);
    applySettings();
    lookForUpdate();
    openPanel();
}

// ------------------------------------------------------------------ updates
void TrayApp::lookForUpdate() {
    SetTimer(window_, kLookTimer, 24 * kHour, nullptr);
    if (settings_.update && settings_.setUp) updater_->check();  // not before the user was asked
}

void TrayApp::updateChecked() {
    const auto state = updater_->state();
    if (state == Updater::State::Failed) SetTimer(window_, kLookTimer, kHour, nullptr);
    if (std::exchange(askedForUpdate_, false)) {
        if (state == Updater::State::Newest) return notify(L"Version " AE_VERSION_W L" is the newest.");
        if (state == Updater::State::Failed && !updater_->newer()) return notify(L"GitHub did not answer. Try again later.");
        return updateNow();
    }
    if (state == Updater::State::Ready && settings_.update) {
        SetTimer(window_, kQuietTimer, launch_.testing() ? 1000 : kMinute / 2, nullptr);
        updateWhenQuiet();
    }
}

// Restarting gives the sound of a call a short gap, so wait for silence.
void TrayApp::updateWhenQuiet() {
    if (!settings_.update) {  // switched off in the meantime
        KillTimer(window_, kQuietTimer);
        return;
    }
    if (lowered_ || (setup_ && setup_->isOpen()) || panel_->isOpen()) return;
    if (std::ranges::any_of(engine_.view(), [](const AppView& app) { return app.playing; })) return;
    KillTimer(window_, kQuietTimer);
    installUpdate();
}

bool TrayApp::installUpdate() {
    if (!updater_->install()) return false;
    // It asks this copy to close as soon as it is ready.
    successor_ = startSelf(L" --startup" + launch_.testArguments());
    if (successor_) SetTimer(window_, kSuccessorTimer, 500, nullptr);
    else putReplacedBack(launch_.updateFolder(), updater_->installed());
    return bool(successor_);
}

// The user wants it now.
void TrayApp::updateNow() {
    switch (updater_->state()) {
        case Updater::State::Ready:
            if (installUpdate()) return;
            break;
        case Updater::State::Failed:
            if (updater_->newer()) break;
            [[fallthrough]];
        default:
            askedForUpdate_ = true;
            updater_->check();
            return;
    }
    // It exists, but could not be put in place here.
    ShellExecuteW(nullptr, L"open", (std::wstring(kWebsite) + L"/releases/latest").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void TrayApp::notify(const std::wstring& text) {
    NOTIFYICONDATAW icon{sizeof icon};
    icon.hWnd = window_;
    icon.uID = 1;
    icon.uFlags = NIF_INFO;
    icon.dwInfoFlags = NIIF_NOSOUND;
    wcscpy_s(icon.szInfoTitle, L"Anti-Earrape");
    wcsncpy_s(icon.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &icon);
}

// ------------------------------------------------------------------ what happened
void TrayApp::saveLearned() {
    std::string now = serializeMemories(engine_.learned());
    if (now != learnedText_ && writeFileAtomic(launch_.learnedPath(), now)) learnedText_ = std::move(now);
}

void TrayApp::report(const CatchEvent& e, const char* what) {
    {
        std::lock_guard lock(mutex_);
        arrived_.push_back({e, what});
    }
    PostMessageW(window_, kCaughtMessage, 0, 0);
}

void TrayApp::takeEvents() {
    std::vector<Event> events;
    {
        std::lock_guard lock(mutex_);
        events.swap(arrived_);
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    const std::string stamp = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    std::string history;
    for (auto& [e, what] : events) {
        if (what == kSaidMissed || what == kSaidWrong) {
            const bool missed = what == kSaidMissed;
            taught_ = taughtText(missed ? Answer::Missed : Answer::Wrong, e.exe.empty() ? L"" : programs_.name(e.exe, e.path));
            taughtUntil_ = GetTickCount64() + 8000;
            if (!panel_->isOpen()) notify(taught_);
            if (e.exe.empty()) continue;
            saveLearned();
        }
        history += historyLine(stamp, e, what);
        if (what != kCaught) continue;
        ++catches_[e.exe];
        lastName_ = programs_.name(e.exe, e.path);
        lastAt_ = GetTickCount64();
        wchar_t time[32];
        GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, nullptr, nullptr, time, 32);
        lastTime_ = time;
    }
    if (!history.empty()) appendFile(launch_.historyPath(), history, kMostHistory);
    updateIcon();
}

std::vector<AppView> TrayApp::rows() {
    if (const ULONGLONG now = GetTickCount64(); now >= lookAt_) {
        running_ = runningApps([this](const std::wstring& exe) { return worthListing(exe, settings_); }, launch_.only);
        lookAt_ = now + 2000;
    }
    return withRunning(groupByProgram(engine_.view()), running_, settings_);
}

PanelModel TrayApp::model() {
    PanelModel m;
    m.rows = rows();
    m.sensitivity = settings_.sensitivity;
    m.duckPercent = settings_.duckPercent;
    m.delay = settings_.delay;
    m.delayDropped = delayDropped_;
    m.startsWithWindows = startup_;
    if (GetTickCount64() < taughtUntil_) m.taught = taught_;
    if (const auto newer = updater_->newer()) m.newVersion = versionText(*newer);
    m.catches = catches_;
    m.status.enabled = settings_.enabled;
    m.status.pauseLeftMs = paused() ? double(pausedUntil_ - GetTickCount64()) : 0;
    for (auto& row : m.rows) {
        if (row.playing && row.mode != Mode::Off) ++m.status.playing;
        if (row.state == State::Muted || (row.state == State::Ducked && m.status.holding.empty())) {
            m.status.holding = programs_.name(row.exe, row.path);
            m.status.silenced = row.state == State::Muted;
        }
    }
    if (saveFailing_) m.lastCatch = L"Cannot save volumes to disk";
    else if (!unguarded_.empty()) m.lastCatch = unguarded_ + L" is not guarded";
    else if (!lastName_.empty()) m.lastCatch = std::format(L"Last caught {}, {}", lastName_, agoText(double(GetTickCount64() - lastAt_)));
    return m;
}

}  // namespace ae
