// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/detector.h"
#include "core/policy.h"
#include "engine/settings.h"

namespace ae {

struct CatchEvent {
    std::wstring exe, path;
    double durationMs = 0;
    bool muted = false;
};

struct AppView {
    std::wstring exe, path;  // path is an NT device path, may be empty
    Mode mode = Mode::Auto;
    Profile profile = Profile::Game;
    State state = State::Idle;
    bool playing = false;
    double levelDb = -200;      // current loudness before our gain
    double thresholdDb = 0;
};

struct EngineOptions {
    std::wstring journalPath;
    std::function<void(const CatchEvent&)> onCatch;  // called on the engine thread
    std::function<void(bool lowered)> onLowered;     // any app currently turned down
    std::function<void(bool failing)> onSaveFailing; // the journal cannot be written; on its own thread

    // For tests: manage only these processes, and treat their inaudible signal
    // as if it were this much louder.
    std::vector<unsigned long> onlyPids;
    double calibrationDb = 0;
    bool disableTaps = false;
    bool disableCapture = false;
    unsigned long deafPid = 0;  // the tap of this process delivers nothing
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();  // gives every volume back
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void start(EngineOptions options, EngineSettings settings);
    void stop();

    void apply(EngineSettings settings);
    void restoreAll();
    void setViewing(bool viewing);  // refresh view() often enough for live meters
    std::vector<AppView> view() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Gives back volumes recorded in the journal, for use after the engine died.
// Entries whose app is not running stay in the journal.
void recoverVolumes(const std::wstring& journalPath);

}  // namespace ae
