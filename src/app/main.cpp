// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include <windows.h>

#include <objbase.h>

#include <exception>

#include "app/launch.h"
#include "app/tray_app.h"

using namespace ae;

namespace {
constexpr double kCloseMs = 4000;  // for a running copy to give volumes back and close

// Only one copy may run, and it is the one started last. A running one is
// asked to close, and ended if it does not.
bool replaceRunningCopy(Instance& instance, const Launch& launch) {
    DWORD asked = 0;
    double askedAt = 0;
    for (const double start = nowMs(); !instance.take(asked ? 100 : 0);) {
        const double now = nowMs();
        if (now - start > 3 * kCloseMs) return false;  // someone holds the lock but shows no window
        const HWND running = TrayApp::findRunning(launch);
        DWORD pid = 0;
        if (running) GetWindowThreadProcessId(running, &pid);
        if (!pid) {
            Sleep(50);  // it is just starting or ending
        } else if (pid != asked) {
            PostMessageW(running, WM_CLOSE, 0, 0);
            asked = pid;
            askedAt = now;
        } else if (now - askedAt > kCloseMs) {
            const Handle frozen(OpenProcess(PROCESS_TERMINATE, FALSE, pid));
            if (frozen) TerminateProcess(frozen.get(), 1);  // whatever it left turned down is restored below, or by its guard
        }
    }
    return true;
}
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const Launch launch = Launch::parse();
    if (launch.guarded) return runGuard(launch);

    // On a crash, end at once instead of waiting for the error reporter: the
    // guard can only give volumes back once this process is gone.
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* e) -> LONG {
        TerminateProcess(GetCurrentProcess(), e->ExceptionRecord->ExceptionCode);
        return EXCEPTION_EXECUTE_HANDLER;
    });
    std::set_terminate([] { TerminateProcess(GetCurrentProcess(), 0xC0000409); });

    Instance instance(launch);
    if (launch.quit) {
        if (const HWND running = TrayApp::findRunning(launch)) PostMessageW(running, WM_CLOSE, 0, 0);
        return instance.take(5000) ? 0 : 1;
    }
    if (!replaceRunningCopy(instance, launch)) return 1;

    // Keep Windows from treating a tray app as unimportant background work.
    PROCESS_POWER_THROTTLING_STATE throttling{PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    int result = 0;
    {
        TrayApp app(launch);
        result = app.run();
    }
    CoUninitialize();
    return result;
}
