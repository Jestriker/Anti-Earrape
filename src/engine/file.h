// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace ae {

std::optional<std::string> readFile(const std::wstring& path);
// Replaces the file in one step and waits until it is on the disk, so a power
// cut leaves either the old or the new content, never half of it.
bool writeFileAtomic(const std::wstring& path, std::string_view content);

}  // namespace ae
