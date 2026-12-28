// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "app/logic.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <map>
#include <tuple>

#include "engine/win.h"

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

std::optional<Version> parseVersion(std::string_view text) {
    Version v;
    const char *at = text.data(), *const end = at + text.size();
    for (int* part : {&v.major, &v.minor, &v.patch}) {
        if (part != &v.major && (at == end || *at++ != '.')) return std::nullopt;
        if (at == end || *at < '0' || *at > '9') return std::nullopt;
        const auto [rest, error] = std::from_chars(at, end, *part);
        if (error != std::errc{}) return std::nullopt;
        at = rest;
    }
    return at == end ? std::optional(v) : std::nullopt;
}

std::wstring versionText(const Version& v) { return std::format(L"{}.{}.{}", v.major, v.minor, v.patch); }

std::optional<Version> releaseVersion(std::string_view address, std::string_view releases) {
    if (!address.starts_with(releases)) return std::nullopt;
    address.remove_prefix(releases.size());
    if (!address.starts_with("/tag/v")) return std::nullopt;
    return parseVersion(address.substr(6));
}

std::string checksumOf(std::string_view list, std::string_view file) {
    while (!list.empty()) {
        const auto end = list.find('\n');
        std::string_view line = list.substr(0, end);
        list = end == list.npos ? std::string_view{} : list.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        // "<64 digits> *name" or "<64 digits>  name"
        if (line.size() < 67 || line[64] != ' ' || (line[65] != '*' && line[65] != ' ') || line.substr(66) != file) continue;
        std::string sum(line.substr(0, 64));
        for (char& c : sum) {
            if (c >= 'A' && c <= 'F') c = char(c - 'A' + 'a');
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return {};
        }
        return sum;
    }
    return {};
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

bool worthListing(const std::wstring& exe, const EngineSettings& settings) {
    if (settings.focus.contains(exe) || settings.modes.contains(exe)) return true;
    for (const auto helper : {L"helper", L"setup", L"install", L"update", L"crash", L"autostart"})
        if (exe.find(helper) != exe.npos) return false;
    return classify(exe) == Profile::Voice;
}

std::vector<AppView> withRunning(std::vector<AppView> rows, const std::vector<SoundApp>& running, const EngineSettings& settings) {
    for (auto& app : running) {
        if (std::ranges::find(rows, app.exe, &AppView::exe) != rows.end()) continue;
        const Mode mode = settings.modeOf(app.exe);
        rows.push_back({.exe = app.exe, .path = app.path, .mode = mode, .profile = resolve(mode, app.exe), .unheard = true});
    }
    return rows;
}

bool addNew(std::vector<SoundApp>& apps, const std::vector<SoundApp>& more) {
    const size_t before = apps.size();
    for (auto& app : more)
        if (std::ranges::find(apps, app.exe, &SoundApp::exe) == apps.end()) apps.push_back(app);
    return apps.size() != before;
}

std::wstring rowNote(const AppView& row, double duckPercent, int caught) {
    if (row.state == State::Muted) return L"Silenced";
    if (row.state == State::Ducked) return std::format(L"Held at {:.3g} %", duckPercent);
    std::wstring note = row.delayed ? L"Delayed" : row.unheard ? L"Nothing heard yet" : L"";
    if (caught > 0) note += std::format(L"{}aught {}", note.empty() ? L"C" : L", c", caught);
    return note;
}

double meterPosition(double db) {
    constexpr double kQuietest = -48;
    return std::clamp(1 - db / kQuietest, 0.0, 1.0);
}

std::wstring taughtText(Answer answer, const std::wstring& program) {
    if (answer == Answer::Missed)
        return program.empty() ? L"Nothing loud was playing in the last minute." : std::format(L"Got it. {} will be stopped sooner.", program);
    return program.empty() ? L"Nothing was turned down in the last 10 minutes." : std::format(L"Got it. {} gets more room.", program);
}

std::string historyLine(const std::string& time, const CatchEvent& e, const std::string& what) {
    if (e.durationMs <= 0 && e.overDb <= 0) return std::format("{}  {:<20} {}\n", time, toUtf8(e.exe), what);  // something the user said
    std::string line = std::format("{}  {:<20} {:<12} {:+5.1f} dB over normal, {:.1f} dB, peaks {:.1f} dB", time, toUtf8(e.exe), what, e.overDb,
                                   e.levelDb, e.crestDb);
    if (e.durationMs > 0) line += std::format(", {:.1f} s{}", e.durationMs / 1000, e.muted ? ", silenced" : "");
    return line + "\n";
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
