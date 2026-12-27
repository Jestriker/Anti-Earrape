// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <string>
#include <vector>

namespace ae {

struct Output {
    std::wstring id, name;
    bool standard = false;  // Windows uses it unless an app is told otherwise
};
// The headphones and speakers that are connected, the standard one first.
// Needs COM on the calling thread.
std::vector<Output> connectedOutputs();

}  // namespace ae
