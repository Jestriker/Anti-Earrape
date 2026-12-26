// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace ae {

// One app volume that must survive a crash. Written to disk before the app is
// ever turned down, then updated on each state change.
struct JournalEntry {
    std::string id;       // Windows session identifier, UTF-8
    float original = 1;   // the user's volume
    float applied = 1;    // the volume we last set
    bool lowered = false; // we may have left the app below `original`
};

struct Journal {
    bool clean = true;  // the last run gave every volume back before exiting
    std::vector<JournalEntry> entries;
};

std::string serialize(const Journal& journal);
// Returns false, leaving `out` empty, when the text is damaged.
bool parse(std::string_view text, Journal& out);

// Two session identifiers for the same app on the same device. Ignores the
// volume number in "\Device\HarddiskVolumeN", which can change between boots.
bool sameSession(std::string_view a, std::string_view b);

// Given what the journal says and the volume the app has now, was it left
// turned down by us? A volume the user has picked since then returns false.
bool shouldRestore(const JournalEntry& entry, bool cleanShutdown, float current,
                   float duckGain, float muteGain);

}  // namespace ae
