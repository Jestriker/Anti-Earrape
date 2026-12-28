// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/startup.h"

#include <windows.h>
#include <shlobj.h>

#include <string>
#include <vector>

#include "app/logic.h"
#include "engine/win.h"

namespace ae {

namespace {
constexpr wchar_t kName[] = L"Anti-Earrape";
constexpr wchar_t kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kApproved[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

std::wstring thisExe() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    return path;
}
std::wstring command() { return L"\"" + thisExe() + L"\" --startup"; }

std::wstring registered() {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRun, kName, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRun, kName, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}
}  // namespace

bool startsWithWindows() {
    if (registered().empty()) return false;
    std::vector<uint8_t> blob(64);
    DWORD bytes = DWORD(blob.size());
    if (RegGetValueW(HKEY_CURRENT_USER, kApproved, kName, RRF_RT_REG_BINARY, nullptr, blob.data(), &bytes) != ERROR_SUCCESS) bytes = 0;
    blob.resize(bytes);
    return startupApproved(blob);
}

void setStartsWithWindows(bool on) {
    if (!on) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRun, kName);
        return;
    }
    const auto value = command();
    RegSetKeyValueW(HKEY_CURRENT_USER, kRun, kName, REG_SZ, value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kApproved, kName);  // forget an earlier "disabled" from Task Manager
}

void refreshStartupPath() {
    const auto value = registered();
    if (value.empty() || value == command()) return;
    const auto now = command();
    RegSetKeyValueW(HKEY_CURRENT_USER, kRun, kName, REG_SZ, now.c_str(), DWORD((now.size() + 1) * sizeof(wchar_t)));
}

bool keepInStartMenu(const std::wstring& link, bool wasThere) {
    if (link.empty()) return false;
    const bool exists = GetFileAttributesW(link.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (wasThere && !exists) return true;
    ComPtr<IShellLinkW> entry;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&entry))) || FAILED(entry.As(&file))) return false;
    const std::wstring exe = thisExe();
    if (exists && SUCCEEDED(file->Load(link.c_str(), STGM_READ))) {
        wchar_t target[MAX_PATH] = {};
        if (SUCCEEDED(entry->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) && _wcsicmp(target, exe.c_str()) == 0) return true;
    }
    return SUCCEEDED(entry->SetPath(exe.c_str())) && SUCCEEDED(entry->SetDescription(L"Turns down sudden loud blasts in voice chat")) &&
           SUCCEEDED(file->Save(link.c_str(), TRUE));
}

}  // namespace ae
