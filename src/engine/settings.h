// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <map>
#include <string>
#include <string_view>

#include "core/policy.h"

namespace ae {

struct EngineSettings {
    bool enabled = true;
    Sensitivity sensitivity = Sensitivity::Balanced;
    double duckPercent = 5;                 // volume kept while lowered
    bool delay = false;                     // beta: play voice apps a little late, without the blasts
    std::map<std::wstring, Mode> modes;     // by lower-case program name

    bool operator==(const EngineSettings&) const = default;
};

// One "key = value" per line. Unknown keys and nonsense values are ignored, so
// a damaged or newer file never stops the app from protecting.
std::string serializeSettings(const EngineSettings& settings);
EngineSettings parseSettings(std::string_view text);

}  // namespace ae
