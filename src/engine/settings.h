// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <map>
#include <set>
#include <string>
#include <string_view>

#include "core/policy.h"

namespace ae {

struct EngineSettings {
    bool enabled = true;
    Sensitivity sensitivity = Sensitivity::Balanced;
    double duckPercent = 5;                 // volume kept while lowered
    bool delay = false;                     // beta: play voice apps a little late, without the blasts
    bool update = true;                     // install new versions by itself
    bool setUp = false;                     // the first-start questions were answered
    bool inStartMenu = false;               // an entry was made there; if it is gone, the user removed it
    std::wstring output;                    // only guard this output, all if empty or not there
    std::map<std::wstring, Mode> modes;     // by lower-case program name
    std::set<std::wstring> focus;           // only guard these programs, all if empty

    Mode modeOf(const std::wstring& exe) const;
    // Also takes a program into the ones to guard, if there is such a choice.
    void setMode(const std::wstring& exe, Mode mode);

    bool operator==(const EngineSettings&) const = default;
};

// One "key = value" per line. Unknown keys and nonsense values are ignored, so
// a damaged or newer file never stops the app from protecting.
std::string serializeSettings(const EngineSettings& settings);
EngineSettings parseSettings(std::string_view text);

}  // namespace ae
