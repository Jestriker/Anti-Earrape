// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
// Decisions and wording of the tray app that need no window to be tested.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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

// ---------------------------------------------------------------- updates
struct Version {
    int major = 0, minor = 0, patch = 0;
    auto operator<=>(const Version&) const = default;
};
std::optional<Version> parseVersion(std::string_view text);  // "1.2.3"
std::wstring versionText(const Version& version);
// Where "the latest release" leads: <releases>/tag/v1.2.3 and nothing else.
std::optional<Version> releaseVersion(std::string_view address, std::string_view releases);
// The 64 digits that stand for `file` in a list made by sha256sum, or nothing.
std::string checksumOf(std::string_view list, std::string_view file);

// Task Manager's "Startup apps" page stores its own switch as a small blob.
bool startupApproved(const std::vector<uint8_t>& blob);

// One row per program (Discord runs several processes), playing ones first.
std::vector<AppView> groupByProgram(std::vector<AppView> apps);

struct SoundApp {
    std::wstring exe, path;
};
// A program is in the mixer only once it has played something. Voice apps, and
// those the user has made a choice about, are listed as soon as they run.
bool worthListing(const std::wstring& exe, const EngineSettings& settings);
std::vector<AppView> withRunning(std::vector<AppView> rows, const std::vector<SoundApp>& running, const EngineSettings& settings);
// Adds what is not in the list yet to its end. False if there was nothing new.
bool addNew(std::vector<SoundApp>& apps, const std::vector<SoundApp>& more);

// The words next to an app's name.
std::wstring rowNote(const AppView& row, double duckPercent, int caught);

// Position on the level bar, 0 to 1.
double meterPosition(double db);

// What the panel answers after "Missed an earrape" or "That was no earrape".
std::wstring taughtText(Answer answer, const std::wstring& program);

// One line of the history file.
std::string historyLine(const std::string& time, const CatchEvent& e, const std::string& what);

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
