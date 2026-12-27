// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
// Decisions and wording of the tray app that need no window to be tested.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_engine.h"

namespace ae {

// What the guard process does once the app it watches is gone.
enum class AfterExit { Nothing, Restore, Restart };
AfterExit afterExit(unsigned long exitCode, double ranMs, int restarts, bool shuttingDown);
// What the guard ends a frozen app with, so that it counts as a crash.
inline constexpr unsigned long kFrozen = 0xC0000194;

// The settings to carry on with after the guard brought the app back: without
// delay mode, in case that was the reason.
EngineSettings settingsAfterRestart(EngineSettings settings, int restarts);

// Task Manager's "Startup apps" page stores its own switch as a small blob.
bool startupApproved(const std::vector<uint8_t>& blob);

// One row per program (Discord runs several processes), playing ones first.
std::vector<AppView> groupByProgram(std::vector<AppView> apps);

// The words next to an app's name.
std::wstring rowNote(const AppView& row, double duckPercent, int caught);

// Position on the level bar, 0 to 1.
double meterPosition(double db);

std::wstring agoText(double ms);
std::wstring minutesLeftText(double ms);

struct Status {
    bool enabled = true;
    double pauseLeftMs = 0;
    int playing = 0;            // watched programs that are playing
    std::wstring holding;       // program being turned down right now
    bool silenced = false;
};
std::wstring statusText(const Status& status);

}  // namespace ae
