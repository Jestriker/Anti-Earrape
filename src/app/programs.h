// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "app/logic.h"

namespace ae {

// Some programs play sound, but nobody would call them an app they use.
bool isAppToChoose(const std::wstring& exe);

// Programs that have played sound on this PC and are still there, by when they
// last did. Windows keeps this list for its volume mixer.
std::vector<SoundApp> appsThatPlayed();

// The programs running right now that are asked for, or only the one with this process id.
std::vector<SoundApp> runningApps(const std::function<bool(const std::wstring& exe)>& wanted, DWORD only = 0);

// Names and icons of other programs, read from their files. Never opens the
// running processes themselves.
class Programs {
public:
    ~Programs();
    const std::wstring& name(const std::wstring& exe, const std::wstring& devicePath);
    HICON icon(const std::wstring& exe, const std::wstring& devicePath, int size);
    void dropIcons();

private:
    struct Entry {
        std::wstring name;
        HICON icon = nullptr;
        int iconSize = 0;
    };
    std::map<std::wstring, Entry> entries_;
};

}  // namespace ae
