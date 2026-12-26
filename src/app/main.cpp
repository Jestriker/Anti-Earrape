// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include <windows.h>

#include <objbase.h>

#include <exception>

#include "app/launch.h"
#include "app/tray_app.h"

using namespace ae;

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
    for (int tries = 0; !instance.take(tries ? 250 : 0); ++tries) {
        if (const HWND running = TrayApp::findRunning(launch)) {
            if (launch.startup) return 0;
            DWORD pid = 0;
            GetWindowThreadProcessId(running, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(running, TrayApp::showMessage(), 0, 0);
            return 0;
        }
        if (tries == 20) return 1;  // someone holds the lock but shows no window
    }
    startGuard(launch);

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
