// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/logic.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <tuple>

namespace ae {

AfterExit afterExit(unsigned long exitCode, double ranMs, int restarts, bool shuttingDown) {
    if (exitCode == 0) return AfterExit::Nothing;
    const bool crashed = exitCode >= 0xC0000000;  // ended by Windows, not by the user
    if (!crashed || shuttingDown) return AfterExit::Restore;
    const bool looping = restarts >= 3 && ranMs < 10 * 60 * 1000.0;
    return looping ? AfterExit::Restore : AfterExit::Restart;
}

EngineSettings settingsAfterRestart(EngineSettings settings, int restarts) {
    if (restarts > 0) settings.delay = false;
    return settings;
}

bool startupApproved(const std::vector<uint8_t>& blob) { return blob.empty() || (blob[0] & 1) == 0; }

std::vector<AppView> groupByProgram(std::vector<AppView> apps) {
    std::map<std::wstring, AppView> rows;
    for (auto& app : apps) {
        const auto [at, isNew] = rows.try_emplace(app.exe, app);
        if (isNew) continue;
        AppView& row = at->second;
        // Show the process that matters most: a lowered one, then the loudest.
        const bool better = std::tuple(int(app.state != State::Idle), app.playing, app.levelDb) >
                            std::tuple(int(row.state != State::Idle), row.playing, row.levelDb);
        const bool playing = row.playing || app.playing, delayed = row.delayed || app.delayed;
        if (better) row = std::move(app);
        row.playing = playing;
        row.delayed = delayed;
    }
    std::vector<AppView> out;
    for (auto& [exe, row] : rows) out.push_back(std::move(row));
    std::stable_sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.playing > b.playing; });
    return out;
}

std::wstring rowNote(const AppView& row, double duckPercent, int caught) {
    if (row.state == State::Muted) return L"Silenced";
    if (row.state == State::Ducked) return std::format(L"Held at {:.3g} %", duckPercent);
    std::wstring note = row.delayed ? L"Delayed" : L"";
    if (caught > 0) note += std::format(L"{}aught {}", note.empty() ? L"C" : L", c", caught);
    return note;
}

double meterPosition(double db) {
    constexpr double kQuietest = -48;
    return std::clamp(1 - db / kQuietest, 0.0, 1.0);
}

std::wstring agoText(double ms) {
    const auto minutes = static_cast<long long>(ms / 60000);
    if (minutes < 1) return L"just now";
    if (minutes < 60) return std::format(L"{} min ago", minutes);
    if (minutes < 48 * 60) return std::format(L"{} h ago", minutes / 60);
    return std::format(L"{} days ago", minutes / (24 * 60));
}

std::wstring minutesLeftText(double ms) { return std::format(L"{} min", static_cast<long long>(std::ceil(ms / 60000))); }

std::wstring statusText(const Status& s) {
    if (!s.enabled) return L"Protection is off";
    if (s.pauseLeftMs > 0) return L"Paused for " + minutesLeftText(s.pauseLeftMs);
    if (!s.holding.empty()) return (s.silenced ? L"Silencing " : L"Turning down ") + s.holding;
    if (s.playing == 0) return L"Ready. Nothing is playing";
    return s.playing == 1 ? L"Guarding 1 app" : std::format(L"Guarding {} apps", s.playing);
}

}  // namespace ae
