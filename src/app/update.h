// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <windows.h>

#include <memory>
#include <optional>
#include <string>

#include "app/logic.h"

namespace ae {

// Fetches new versions from the project's GitHub releases. It asks for nothing
// but the newest version number, the list of checksums and the program itself,
// and says nothing about this PC or its user.
class Updater {
public:
    enum class State {
        Idle,
        Checking,
        Newest,   // there is nothing newer
        Ready,    // downloaded and checked, install() puts it in place
        Failed,   // no connection, or something was not as it should be
    };
    // `folder` is where downloads go. `window` gets `message` when a check is over.
    Updater(std::wstring releases, std::wstring folder, HWND window, UINT message);
    void check();  // on its own thread, unless one is running
    State state() const;
    std::optional<Version> newer() const;  // known to exist, whether or not it could be fetched
    // Replaces this program's file. The caller then starts it.
    bool install();
    std::string installed() const;  // the version install() put in place

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;  // a check that is still waiting for an answer keeps it alive
};

// The version that was replaced stays next to the program until the new one has
// run for this long. If it crashes or does not even start before that, the old
// one is put back, and the bad one is not installed again.
inline constexpr double kProvenMs = 60000;
void forgetReplaced();
bool putReplacedBack(const std::wstring& folder, const std::string& badVersion);

}  // namespace ae
