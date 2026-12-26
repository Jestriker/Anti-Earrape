// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/launch.h"

#include <shellapi.h>
#include <shlobj.h>

#include <format>
#include <functional>
#include <vector>

#include "app/logic.h"
#include "engine/audio_engine.h"

namespace ae {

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
    }
    LocalFree(arguments);
    return l;
}

std::wstring Launch::testArguments() const {
    return testing() ? std::format(L" --data \"{}\" --only {} --calibrate {}", data, only, calibrationDb) : L"";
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

bool startSelf(const std::wstring& arguments, HANDLE inherit) {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    std::wstring command = L"\"" + path + L"\"" + arguments;

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<BYTE> storage(bytes);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes)) return false;
    if (inherit) UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherit, sizeof inherit, nullptr, nullptr);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, inherit != nullptr, EXTENDED_STARTUPINFO_PRESENT,
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void startGuard(const Launch& launch) {
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
                         SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0))
        return;
    startSelf(std::format(L" --guard {} --restarts {}{}", reinterpret_cast<uintptr_t>(self), launch.restarts, launch.testArguments()), self);
    CloseHandle(self);
}

int runGuard(const Launch& launch) {
    const double start = nowMs();
    if (WaitForSingleObject(launch.guarded, INFINITE) != WAIT_OBJECT_0) return 1;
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
    if (next == AfterExit::Restart) {
        const int restarts = ran > 10 * 60 * 1000.0 ? 1 : launch.restarts + 1;
        startSelf(std::format(L" --startup --restarts {}{}", restarts, launch.testArguments()));
    }
    return 0;
}

}  // namespace ae
