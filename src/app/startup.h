// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <string>

namespace ae {

// "Start with Windows", kept in the user's Run key. What the registry says is
// the truth, so Task Manager and Windows Settings can switch it too.
bool startsWithWindows();
void setStartsWithWindows(bool on);
void refreshStartupPath();  // the exe may have been moved since

// Keeps `link` in the Start menu pointing to this exe, so that Windows search
// finds the app. If it `wasThere` before and is gone, the user removed it, and it
// stays away. False if it could not be written.
bool keepInStartMenu(const std::wstring& link, bool wasThere);

}  // namespace ae
