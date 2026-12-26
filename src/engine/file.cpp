// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/file.h"

#include "engine/win.h"

namespace ae {

std::optional<std::string> readFile(const std::wstring& path) {
    Handle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER size{};
    if (!f || !GetFileSizeEx(f.get(), &size) || size.QuadPart > 4 * 1024 * 1024) return std::nullopt;
    std::string s(size_t(size.QuadPart), '\0');
    DWORD got = 0;
    if (!ReadFile(f.get(), s.data(), DWORD(s.size()), &got, nullptr)) return std::nullopt;
    s.resize(got);
    return s;
}

bool writeFileAtomic(const std::wstring& path, std::string_view content) {
    const std::wstring temp = path + L".tmp";
    {
        Handle f(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD put = 0;
        if (!f || !WriteFile(f.get(), content.data(), DWORD(content.size()), &put, nullptr) || put != content.size() ||
            !FlushFileBuffers(f.get()))
            return false;
    }
    for (int attempt = 0; attempt < 5; ++attempt) {  // a virus scanner may hold it for a moment
        if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        Sleep(10);
    }
    return false;
}

}  // namespace ae
