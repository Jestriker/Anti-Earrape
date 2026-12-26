// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once

namespace ae {

// "Start with Windows", kept in the user's Run key. What the registry says is
// the truth, so Task Manager and Windows Settings can switch it too.
bool startsWithWindows();
void setStartsWithWindows(bool on);
void refreshStartupPath();  // the exe may have been moved since

}  // namespace ae
