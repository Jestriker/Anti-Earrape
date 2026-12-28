// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/policy.h"

#include <algorithm>
#include <iterator>

namespace ae {
namespace {
// Program names without ".exe". A star stands for any ending; it is only used
// where no other program is likely to start the same way (Signalis is a game).
constexpr std::wstring_view kVoice[] = {
    L"discord*", L"vesktop", L"legcord", L"armcord", L"webcord", L"ts3client*", L"teamspeak*", L"mumble", L"ventrilo",
    L"guilded", L"element", L"element-desktop", L"skype", L"skypeapp", L"zoom", L"ms-teams*", L"teams", L"slack", L"telegram",
    L"whatsapp*", L"signal", L"viber", L"curseforge voice", L"revolt", L"revolt-desktop", L"stoat", L"stoat-desktop",
    L"jitsi*", L"webex*", L"ciscocollabhost"};
constexpr std::wstring_view kMedia[] = {
    L"chrome", L"chromium", L"msedge*", L"firefox", L"opera", L"brave", L"vivaldi", L"arc", L"zen", L"librewolf", L"waterfox",
    L"thorium", L"iexplore", L"spotify*", L"vlc", L"mpc-*", L"mpv", L"mpvnet", L"foobar2000", L"aimp", L"winamp", L"musicbee",
    L"itunes", L"applemusic", L"tidal", L"tidalplayer", L"deezer", L"wmplayer", L"microsoft.media.player", L"potplayer*",
    L"plex", L"plexhtpc", L"plex media player", L"plexamp", L"obs64", L"obs32", L"streamlabs*", L"kodi", L"stremio*"};

template <size_t N>
bool listed(std::wstring_view exe, const std::wstring_view (&names)[N]) {
    if (exe.ends_with(L".exe")) exe.remove_suffix(4);
    return std::any_of(std::begin(names), std::end(names),
                       [&](auto n) { return n.ends_with(L'*') ? exe.starts_with(n.substr(0, n.size() - 1)) : exe == n; });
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
    if (listed(exe, kVoice)) return Profile::Voice;
    if (listed(exe, kMedia)) return Profile::Media;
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
            t.learns = false;
            break;
        case Profile::Media:
            t.jumpDb = 14; t.floorDb = -8; t.ceilDb = -4; t.sustain = 8; t.steepDb = 2.5; t.mostPerPass = 5;
            t.initialBaselineDb = -18;
            t.learns = false;
            break;
    }
    if (sensitivity == Sensitivity::Relaxed) { t.jumpDb += 3; t.knownJumpDb += 3; t.shapedJumpDb += 3; t.shapedMs += 250; t.floorDb += 3; t.knownFloorDb += 3; t.ceilDb += 2; }
    if (sensitivity == Sensitivity::Strict) { t.jumpDb -= 3; t.knownJumpDb -= 3; t.shapedJumpDb -= 2; t.shapedMs -= 200; t.floorDb -= 4; t.knownFloorDb -= 4; t.ceilDb -= 3; }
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
