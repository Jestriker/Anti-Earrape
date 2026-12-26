// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/programs.h"

#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <format>
#include <vector>

namespace ae {

namespace {
// \Device\HarddiskVolume3\Games\x.exe -> C:\Games\x.exe
std::wstring drivePath(const std::wstring& devicePath) {
    wchar_t device[MAX_PATH];
    for (wchar_t drive[] = L"A:"; drive[0] <= L'Z'; ++drive[0]) {
        if (!QueryDosDeviceW(drive, device, MAX_PATH)) continue;
        const std::wstring prefix = std::wstring(device) + L"\\";
        if (devicePath.starts_with(prefix)) return std::wstring(drive) + L"\\" + devicePath.substr(prefix.size());
    }
    return {};
}

std::wstring description(const std::wstring& file) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data())) return {};
    struct { WORD language, codePage; } *translation = nullptr;
    UINT bytes = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translation), &bytes) || bytes < 4)
        return {};
    wchar_t* text = nullptr;
    const auto query = std::format(L"\\StringFileInfo\\{:04x}{:04x}\\FileDescription", translation->language, translation->codePage);
    if (!VerQueryValueW(data.data(), query.c_str(), reinterpret_cast<void**>(&text), &bytes) || !bytes) return {};
    std::wstring out(text, wcsnlen(text, bytes));
    while (!out.empty() && iswspace(out.back())) out.pop_back();
    return out;
}
}  // namespace

Programs::~Programs() { dropIcons(); }

const std::wstring& Programs::name(const std::wstring& exe, const std::wstring& devicePath) {
    Entry& e = entries_[exe];
    if (!e.name.empty()) return e.name;
    e.name = description(drivePath(devicePath));
    // Unreal games all carry the same placeholder here.
    if (e.name.empty() || e.name.size() > 40 || e.name == L"BootstrapPackagedGame") {
        e.name = exe.ends_with(L".exe") ? exe.substr(0, exe.size() - 4) : exe;
        if (!e.name.empty()) e.name[0] = wchar_t(towupper(e.name[0]));
        if (e.name.empty()) e.name = L"Unknown app";
    }
    return e.name;
}

HICON Programs::icon(const std::wstring& exe, const std::wstring& devicePath, int size) {
    Entry& e = entries_[exe];
    if (e.iconSize == size) return e.icon;
    if (e.icon) DestroyIcon(e.icon);
    e.icon = nullptr;
    e.iconSize = size;
    const auto file = drivePath(devicePath);
    if (!file.empty() && SHDefExtractIconW(file.c_str(), 0, 0, &e.icon, nullptr, UINT(size)) != S_OK) e.icon = nullptr;
    return e.icon;
}

void Programs::dropIcons() {
    for (auto& [exe, e] : entries_) {
        if (e.icon) DestroyIcon(e.icon);
        e.icon = nullptr;
        e.iconSize = 0;
    }
}

}  // namespace ae
