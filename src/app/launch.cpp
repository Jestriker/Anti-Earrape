// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/launch.h"

#include <shellapi.h>
#include <shlobj.h>

#include <format>
#include <functional>
#include <vector>

#include "app/logic.h"
#include "app/update.h"
#include "app/version.h"
#include "engine/audio_engine.h"

namespace ae {

namespace {
constexpr DWORD kBeatWaitMs = 1000;  // the app sends several in that time
constexpr int kBeatsMissed = 5;      // not one long wait: waking from sleep takes a moment
}  // namespace

Launch Launch::parse() {
    Launch l;
    int n = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; arguments && i < n; ++i) {
        const std::wstring_view a = arguments[i];
        const wchar_t* next = i + 1 < n ? arguments[i + 1] : L"";
        if (a == L"--startup") l.startup = true;
        else if (a == L"--quit") l.quit = true;
        else if (a == L"--guard") l.guarded = reinterpret_cast<HANDLE>(_wcstoui64(next, nullptr, 10)), ++i;
        else if (a == L"--restarts") l.restarts = _wtoi(next), ++i;
        else if (a == L"--data") l.data = next, ++i;
        else if (a == L"--only") l.only = wcstoul(next, nullptr, 10), ++i;
        else if (a == L"--calibrate") l.calibrationDb = _wtof(next), ++i;
        else if (a == L"--updates") l.updates = next, ++i;
    }
    // Only a test may look anywhere else.
    if (!l.testing()) l.updates = L"https://github.com/Jestriker/Anti-Earrape/releases";
    LocalFree(arguments);
    return l;
}

std::wstring Launch::testArguments() const {
    if (!testing()) return L"";
    return std::format(L" --data \"{}\" --only {} --calibrate {}", data, only, calibrationDb) + (updates.empty() ? L"" : L" --updates " + updates);
}

std::wstring Launch::folder() const {
    std::wstring path = data;
    if (path.empty()) {
        PWSTR local = nullptr;
        SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
        path = takeString(local) + L"\\Anti-Earrape";
    }
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}

std::wstring Launch::startMenuPath() const {
    std::wstring path = data;
    if (path.empty()) {
        PWSTR programs = nullptr;
        SHGetKnownFolderPath(FOLDERID_Programs, KF_FLAG_CREATE, nullptr, &programs);
        path = takeString(programs);
        if (path.empty()) return {};
    }
    return path + L"\\Anti-Earrape.lnk";
}

std::wstring Launch::instanceName() const {
    return testing() ? std::format(L"Anti-Earrape-{:x}", std::hash<std::wstring>{}(data)) : L"Anti-Earrape";
}

Instance::Instance(const Launch& launch) : mutex_(CreateMutexW(nullptr, FALSE, (L"Local\\" + launch.instanceName()).c_str())) {}
Instance::~Instance() { release(); }
bool Instance::take(DWORD waitMs) {
    if (held_) return true;
    const DWORD result = WaitForSingleObject(mutex_.get(), waitMs);
    return held_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;  // abandoned: the owner died
}
void Instance::release() {
    if (std::exchange(held_, false)) ReleaseMutex(mutex_.get());
}

Pulse::Pulse(const Launch& launch)
    : holding_(CreateEventW(nullptr, TRUE, FALSE, (L"Local\\" + launch.instanceName() + L"-holding").c_str())),
      beats_(CreateEventW(nullptr, FALSE, FALSE, (L"Local\\" + launch.instanceName() + L"-beat").c_str())) {}
void Pulse::setHolding(bool on) {
    if (!holding_) return;
    if (on) beat();
    on ? SetEvent(holding_.get()) : ResetEvent(holding_.get());
}
void Pulse::beat() {
    if (beats_) SetEvent(beats_.get());
}

Handle startSelf(const std::wstring& arguments, HANDLE inherit) {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    std::wstring command = L"\"" + path + L"\"" + arguments;

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<BYTE> storage(bytes);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes)) return {};
    if (inherit) UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherit, sizeof inherit, nullptr, nullptr);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, inherit != nullptr, EXTENDED_STARTUPINFO_PRESENT,
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) return {};
    CloseHandle(pi.hThread);
    return Handle(pi.hProcess);
}

Handle startGuard(const Launch& launch) {
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
                         SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, TRUE, 0))
        return {};
    const Handle own(self);
    return startSelf(std::format(L" --guard {} --restarts {}{}", reinterpret_cast<uintptr_t>(self), launch.restarts, launch.testArguments()), self);
}

// Sleeps until the app is gone. Wakes up in between only while it holds an app
// at a whisper, and ends it if it stopped reporting in.
static bool outlive(HANDLE app, const Pulse& pulse) {
    if (!pulse.holding() || !pulse.beats()) return WaitForSingleObject(app, INFINITE) == WAIT_OBJECT_0;
    const HANDLE idle[] = {app, pulse.holding()}, held[] = {app, pulse.beats()};
    for (;;) {
        DWORD woke = WaitForMultipleObjects(2, idle, FALSE, INFINITE);
        for (int missed = 0; woke == WAIT_OBJECT_0 + 1 || woke == WAIT_TIMEOUT;) {
            woke = WaitForMultipleObjects(2, held, FALSE, kBeatWaitMs);
            missed = woke == WAIT_TIMEOUT ? missed + 1 : 0;
            if (missed && WaitForSingleObject(pulse.holding(), 0) != WAIT_OBJECT_0) break;  // it is over
            if (missed >= kBeatsMissed) TerminateProcess(app, kFrozen), missed = 0;
        }
        if (woke == WAIT_OBJECT_0) return true;
        if (woke == WAIT_FAILED) return false;
    }
}

int runGuard(const Launch& launch) {
    const double start = nowMs();
    if (!outlive(launch.guarded, Pulse(launch))) return 1;
    DWORD code = 1;
    GetExitCodeProcess(launch.guarded, &code);
    const double ran = nowMs() - start;
    const AfterExit next = afterExit(code, ran, launch.restarts, GetSystemMetrics(SM_SHUTTINGDOWN) != 0);
    if (next == AfterExit::Nothing) return 0;
    {
        Instance instance(launch);
        if (!instance.take(0)) return 0;  // a new copy is already running and restores by itself
        recoverVolumes(launch.journalPath());
    }
    const bool newOne = code >= 0xC0000000 && ran < kProvenMs && launch.restarts >= 1;
    if (newOne && next != AfterExit::Nothing && !GetSystemMetrics(SM_SHUTTINGDOWN) && putReplacedBack(launch.updateFolder(), AE_VERSION)) {
        startSelf(L" --startup" + launch.testArguments());
        return 0;
    }
    if (next == AfterExit::Restart) {
        const int restarts = ran > 10 * 60 * 1000.0 ? 1 : launch.restarts + 1;
        startSelf(std::format(L" --startup --restarts {}{}", restarts, launch.testArguments()));
    }
    return 0;
}

}  // namespace ae
