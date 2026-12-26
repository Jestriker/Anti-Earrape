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

namespace ae {

struct EngineSettings {
    bool enabled = true;
    Sensitivity sensitivity = Sensitivity::Balanced;
    double duckPercent = 5;                 // volume kept while lowered
    std::map<std::wstring, Mode> modes;     // by lower-case program name

    bool operator==(const EngineSettings&) const = default;
};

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

    // For tests: manage one process only, and treat its inaudible signal as if
    // it were this much louder.
    unsigned long onlyPid = 0;
    double calibrationDb = 0;
    bool disableTaps = false;
    bool disableCapture = false;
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
