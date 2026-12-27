// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <map>
#include <string>
#include <vector>

namespace ae {

// Programs that have played sound on this PC and are still there, by when they
// last did. Windows keeps this list for its volume mixer.
struct SoundApp {
    std::wstring exe, path;
};
std::vector<SoundApp> appsThatPlayed();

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
