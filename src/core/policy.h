// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <string>
#include <string_view>

namespace ae {

enum class Profile { Voice, Game, Media };
enum class Mode { Auto, Voice, Game, Media, Off };
enum class Sensitivity { Relaxed, Balanced, Strict };

// How the detector behaves for one app. Levels are K-weighted dBFS.
struct Tuning {
    double jumpDb = 12;             // how far above its normal loudness counts as a blast
    double floorDb = -16;           // never react below this
    double ceilDb = -9;             // always react above this
    double sustain = 2;             // evidence needed, about one point per 10 ms
    double initialBaselineDb = -24; // assumed normal loudness of an app not heard yet
    double duckGain = 0.05;
    double muteGain = 0.00001;      // -100 dB: silent, but the app can still be analysed
    double muteAfterMs = 250;
    double holdMs = 150;
    double maxHoldMs = 1500;
    double rampMs = 120;
};

// Lower-cases ASCII and strips any directory part.
std::wstring normalizeExe(std::wstring_view path);

Profile classify(std::wstring_view exe);
Profile resolve(Mode mode, std::wstring_view exe);
Tuning makeTuning(Profile profile, Sensitivity sensitivity);

const char* modeName(Mode mode);
Mode parseMode(std::string_view name);
const char* sensitivityName(Sensitivity sensitivity);
Sensitivity parseSensitivity(std::string_view name);

}  // namespace ae
