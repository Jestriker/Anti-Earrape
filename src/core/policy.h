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
    double jumpDb = 11;             // how far above its normal loudness counts as a blast
    double floorDb = -16;           // never react below this
    double ceilDb = -5;             // always react above this, whatever is normal for the app
    double sustain = 3;             // evidence needed: a pass at the threshold gives 1 point,
    double steepDb = 2;             // one this much louder 2, twice as much 5, and so on
    double mostPerPass = 3;         // but never more than this
    double initialBaselineDb = -20; // assumed normal loudness of an app not heard yet
    double duckGain = 0.05;
    double muteGain = 0.00001;      // -100 dB: silent, but the app can still be analysed
    double muteAfterMs = 250;
    double holdMs = 150;
    double maxHoldMs = 1500;
    double rampMs = 120;

    // Voices have a shape that blasts do not, so voice apps are also judged by
    // that and by what was learned about them. Mastered music looks like a
    // blast: in games and players only loudness counts.
    bool learns = true;
    double knownFloorDb = -22;      // the floor once it is known how loud the app normally is
    double knownJumpDb = 15;        // and jumpDb: somebody who shouts or laughs is 12 dB louder, a blast 20
    double shapedJumpDb = 10;       // like knownJumpDb, for sound with the shape of a blast
    double shapedMs = 450;          // that goes on for this long: a ping fades away in less
    double crestDb = 5.5;           // peaks no further above the average than this: squashed
    double acceptMs = 3000;         // a clean voice that was held this long is the app's new normal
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
