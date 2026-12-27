// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/settings.h"

#include <charconv>
#include <format>

#include "engine/win.h"

namespace ae {

namespace {
constexpr std::string_view kModePrefix = "mode.";

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}
}  // namespace

std::string serializeSettings(const EngineSettings& s) {
    std::string out = std::format("enabled = {}\nsensitivity = {}\nduck = {}\n", s.enabled ? 1 : 0,
                                  sensitivityName(s.sensitivity), s.duckPercent);
    if (s.delay) out += "delay = 1\n";
    for (auto& [exe, mode] : s.modes)
        if (mode != Mode::Auto) out += std::format("{}{} = {}\n", kModePrefix, toUtf8(exe), modeName(mode));
    return out;
}

EngineSettings parseSettings(std::string_view text) {
    EngineSettings s;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        const auto equals = line.rfind('=');  // file names may contain one too
        if (equals == line.npos) continue;
        const auto key = trim(line.substr(0, equals)), value = trim(line.substr(equals + 1));
        if (key == "enabled") {
            s.enabled = value != "0";
        } else if (key == "sensitivity") {
            s.sensitivity = parseSensitivity(value);
        } else if (key == "duck") {
            double percent = 0;
            const auto [rest, error] = std::from_chars(value.data(), value.data() + value.size(), percent);
            if (error == std::errc{} && percent >= 1 && percent <= 50) s.duckPercent = percent;
        } else if (key == "delay") {
            s.delay = value == "1";  // nothing else switches it on
        } else if (key.starts_with(kModePrefix) && key.size() > kModePrefix.size()) {
            const Mode mode = parseMode(value);
            if (mode != Mode::Auto) s.modes[normalizeExe(toWide(key.substr(kModePrefix.size())))] = mode;
        }
    }
    return s;
}

}  // namespace ae
