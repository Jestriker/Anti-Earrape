// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/programs.h"

#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <format>
#include <vector>

#include "core/policy.h"
#include "engine/win.h"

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

bool isAppToChoose(const std::wstring& exe) {
    constexpr const wchar_t* kNot[] = {L"anti-earrape.exe", L"systemsettings.exe", L"explorer.exe", L"powershell.exe", L"pwsh.exe", L"cmd.exe",
                                       L"conhost.exe", L"windowsterminal.exe", L"rundll32.exe", L"svchost.exe", L"audiodg.exe", L"nvcontainer.exe",
                                       L"nvidia overlay.exe", L"shellexperiencehost.exe", L"searchhost.exe", L"mstsc.exe"};
    return std::ranges::find(kNot, exe) == std::end(kNot);
}

std::vector<SoundApp> appsThatPlayed() {
    constexpr wchar_t kList[] = L"Software\\Microsoft\\Internet Explorer\\LowRegistry\\Audio\\PolicyConfig\\PropertyStore";
    struct Found {
        SoundApp app;
        ULONGLONG at = 0;
    };
    std::vector<Found> found;
    HKEY list = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kList, 0, KEY_READ, &list) != ERROR_SUCCESS) return {};
    wchar_t temp[MAX_PATH + 1];
    const std::wstring temporary(temp, GetTempPathW(MAX_PATH + 1, temp));
    for (DWORD i = 0; i < 2000; ++i) {
        wchar_t key[256];
        DWORD length = 256;
        FILETIME written{};
        if (RegEnumKeyExW(list, i, key, &length, nullptr, nullptr, nullptr, &written) != ERROR_SUCCESS) break;
        wchar_t id[2048];
        DWORD bytes = sizeof id;
        if (RegGetValueW(list, key, nullptr, RRF_RT_REG_SZ, nullptr, id, &bytes) != ERROR_SUCCESS) continue;
        const std::wstring_view text(id);
        const auto bar = text.find(L'|'), end = text.find(L"%b", bar == text.npos ? 0 : bar);
        if (bar == text.npos || end == text.npos) continue;
        SoundApp app;
        app.path = text.substr(bar + 1, end - bar - 1);
        app.exe = normalizeExe(app.path);
        if (!isAppToChoose(app.exe)) continue;
        const std::wstring file = drivePath(app.path);
        if (file.empty() || GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (_wcsnicmp(file.c_str(), temporary.c_str(), temporary.size()) == 0) continue;
        // A program without an icon is a helper of another one. Store apps keep theirs elsewhere.
        if (file.find(L"\\WindowsApps\\") == file.npos && !ExtractIconExW(file.c_str(), -1, nullptr, nullptr, 0)) continue;
        const ULONGLONG at = ULONGLONG(written.dwHighDateTime) << 32 | written.dwLowDateTime;
        const auto same = std::ranges::find(found, app.exe, [](const Found& f) { return f.app.exe; });
        if (same == found.end()) found.push_back({std::move(app), at});
        else if (at > same->at) *same = {std::move(app), at};
    }
    RegCloseKey(list);
    std::ranges::stable_sort(found, [](auto& a, auto& b) { return a.at > b.at; });
    std::vector<SoundApp> out;
    for (auto& f : found) out.push_back(std::move(f.app));
    return out;
}

std::vector<SoundApp> runningApps(const std::function<bool(const std::wstring& exe)>& wanted, DWORD only) {
    std::vector<SoundApp> out;
    const Handle list(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{sizeof e};
    for (BOOL ok = list && Process32FirstW(list.get(), &e); ok; ok = Process32NextW(list.get(), &e)) {
        if (only && e.th32ProcessID != only) continue;
        SoundApp app{normalizeExe(e.szExeFile), {}};
        if (!wanted(app.exe) || std::ranges::find(out, app.exe, &SoundApp::exe) != out.end()) continue;
        app.path = programOf(e.th32ProcessID);
        if (!app.path.empty()) out.push_back(std::move(app));  // or it is another user's
    }
    return out;
}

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
