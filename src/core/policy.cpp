// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/policy.h"

#include <algorithm>
#include <iterator>

namespace ae {
namespace {
constexpr std::wstring_view kVoice[] = {
    L"discord", L"vesktop", L"legcord", L"armcord", L"webcord", L"ts3client", L"teamspeak", L"mumble",
    L"ventrilo", L"guilded", L"element", L"skype", L"zoom", L"ms-teams", L"teams", L"slack", L"telegram",
    L"whatsapp", L"signal", L"viber", L"curseforge voice", L"revolt", L"stoat", L"jitsi", L"webex"};
constexpr std::wstring_view kMedia[] = {
    L"chrome", L"msedge", L"firefox", L"opera", L"brave", L"vivaldi", L"arc", L"zen", L"librewolf", L"waterfox",
    L"thorium", L"iexplore", L"spotify", L"vlc", L"mpc-", L"mpv", L"foobar2000", L"aimp", L"winamp", L"musicbee",
    L"itunes", L"applemusic", L"tidal", L"deezer", L"wmplayer", L"microsoft.media.player", L"potplayer", L"plex",
    L"obs64", L"streamlabs", L"kodi", L"stremio"};

template <size_t N>
bool startsWithAny(std::wstring_view exe, const std::wstring_view (&names)[N]) {
    return std::any_of(std::begin(names), std::end(names), [&](auto n) { return exe.starts_with(n); });
}
}  // namespace

std::wstring normalizeExe(std::wstring_view path) {
    if (const auto cut = path.find_last_of(L"\\/"); cut != path.npos) path.remove_prefix(cut + 1);
    std::wstring exe(path);
    for (wchar_t& c : exe)
        if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
    return exe;
}

Profile classify(std::wstring_view path) {
    const std::wstring exe = normalizeExe(path);
    if (startsWithAny(exe, kVoice)) return Profile::Voice;
    if (startsWithAny(exe, kMedia)) return Profile::Media;
    return Profile::Game;
}

Profile resolve(Mode mode, std::wstring_view exe) {
    switch (mode) {
        case Mode::Voice: return Profile::Voice;
        case Mode::Game: return Profile::Game;
        case Mode::Media: return Profile::Media;
        default: return classify(exe);
    }
}

Tuning makeTuning(Profile profile, Sensitivity sensitivity) {
    Tuning t;
    switch (profile) {
        case Profile::Voice: break;  // the defaults
        case Profile::Game:
            t.jumpDb = 14; t.floorDb = -8; t.ceilDb = -4; t.sustain = 8; t.steepDb = 2.5; t.mostPerPass = 5;
            t.initialBaselineDb = -20;
            break;
        case Profile::Media:
            t.jumpDb = 14; t.floorDb = -8; t.ceilDb = -4; t.sustain = 8; t.steepDb = 2.5; t.mostPerPass = 5;
            t.initialBaselineDb = -18;
            break;
    }
    if (sensitivity == Sensitivity::Relaxed) { t.jumpDb += 3; t.floorDb += 3; t.ceilDb += 2; }
    if (sensitivity == Sensitivity::Strict) { t.jumpDb -= 3; t.floorDb -= 4; t.ceilDb -= 3; }
    return t;
}

const char* modeName(Mode mode) {
    switch (mode) {
        case Mode::Voice: return "voice";
        case Mode::Game: return "game";
        case Mode::Media: return "media";
        case Mode::Off: return "off";
        default: return "auto";
    }
}
Mode parseMode(std::string_view name) {
    for (Mode m : {Mode::Voice, Mode::Game, Mode::Media, Mode::Off})
        if (name == modeName(m)) return m;
    return Mode::Auto;
}
const char* sensitivityName(Sensitivity sensitivity) {
    switch (sensitivity) {
        case Sensitivity::Relaxed: return "relaxed";
        case Sensitivity::Strict: return "strict";
        default: return "balanced";
    }
}
Sensitivity parseSensitivity(std::string_view name) {
    for (Sensitivity s : {Sensitivity::Relaxed, Sensitivity::Strict})
        if (name == sensitivityName(s)) return s;
    return Sensitivity::Balanced;
}

}  // namespace ae
