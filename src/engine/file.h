// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace ae {

std::optional<std::string> readFile(const std::wstring& path, size_t most = 4 * 1024 * 1024);
// Adds to the end of a file. Once it is larger than `most`, the older half goes.
void appendFile(const std::wstring& path, std::string_view text, size_t most);
// Replaces the file in one step and waits until it is on the disk, so a power
// cut leaves either the old or the new content, never half of it.
bool writeFileAtomic(const std::wstring& path, std::string_view content);

}  // namespace ae
