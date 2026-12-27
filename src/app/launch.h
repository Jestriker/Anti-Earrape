// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <string>

#include "engine/win.h"

namespace ae {

// The command line.
struct Launch {
    bool startup = false;     // --startup: started by Windows, stay in the tray
    bool quit = false;        // --quit: close the running copy
    HANDLE guarded = nullptr; // --guard <handle>: be the guard of that process
    int restarts = 0;         // --restarts <n>: times the guard brought it back

    // For tests: own data folder (and own instance), one process only, and
    // treat its quiet signal as this much louder.
    std::wstring data;
    DWORD only = 0;
    double calibrationDb = 0;

    static Launch parse();
    bool testing() const { return !data.empty(); }
    std::wstring testArguments() const;

    std::wstring folder() const;        // where settings and the journal live
    std::wstring journalPath() const { return folder() + L"\\volumes.journal"; }
    std::wstring settingsPath() const { return folder() + L"\\settings.ini"; }
    std::wstring instanceName() const;  // same for all copies that share a folder
};

// Held while the app runs. Whoever has it may touch other apps' volumes.
class Instance {
public:
    explicit Instance(const Launch& launch);
    ~Instance();
    bool take(DWORD waitMs);
    void release();

private:
    Handle mutex_;
    bool held_ = false;
};

// Starts this program again without giving it anything but the one handle.
// Returns the new process, or nothing.
Handle startSelf(const std::wstring& arguments, HANDLE inherit = nullptr);

// The guard: a second, sleeping copy of this program. If the app is killed or
// crashes while something is turned down, it gives the volumes back at once.
Handle startGuard(const Launch& launch);
int runGuard(const Launch& launch);

}  // namespace ae
