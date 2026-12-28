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
#include "core/memory.h"
#include "core/policy.h"
#include "engine/settings.h"

namespace ae {

enum class RelayFault;

struct CatchEvent {
    std::wstring exe, path;
    double durationMs = 0;
    bool muted = false;
    double levelDb = -200, overDb = 0, crestDb = 0;  // see Catch
};
using Memories = std::map<std::wstring, Memory>;  // by lower-case program name

struct AppView {
    std::wstring exe, path;  // path is an NT device path, may be empty
    Mode mode = Mode::Auto;
    Profile profile = Profile::Game;
    State state = State::Idle;
    bool playing = false;
    double levelDb = -200;      // current loudness before our gain
    double thresholdDb = 0;
    bool delayed = false;       // heard through a relay
    bool unheard = false;       // runs, but has not opened any sound yet
};

struct EngineOptions {
    std::wstring journalPath;
    std::function<void(const CatchEvent&)> onCatch;  // called on the engine thread
    std::function<void(const CatchEvent&)> onLetThrough;  // much louder than normal, but not enough
    // What came of teach(). No program: there was nothing to learn from.
    std::function<void(Answer, const std::wstring& exe, const std::wstring& path)> onTaught;
    std::function<void(bool lowered)> onLowered;     // any app currently turned down
    std::function<void(bool failing)> onSaveFailing; // the journal cannot be written; on its own thread
    // Delay mode holds apps at a whisper. If the engine froze then, they would
    // stay silent, so while one is held it reports in several times a second.
    std::function<void(bool holding)> onHolding;
    std::function<void()> onBeat;

    Memories learned;  // what learned() gave last time

    // For tests: manage only these processes, and treat their inaudible signal
    // as if it were this much louder.
    std::vector<unsigned long> onlyPids;
    double calibrationDb = 0;
    bool disableTaps = false;
    bool disableCapture = false;
    std::shared_ptr<std::atomic<unsigned long>> deafPid;  // the tap of this process delivers nothing
    std::shared_ptr<std::atomic<RelayFault>> relayFault;  // what goes wrong in delay mode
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
    // The user says that a blast got through, or that what was turned down was
    // none. The app it was about is the one that fits best.
    void teach(Answer answer);
    void forgetLearned();
    Memories learned() const;  // also after stop()
    void setViewing(bool viewing);  // refresh view() often enough for live meters
    std::vector<AppView> view() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    Memories learned_;  // left behind by stop()
};

// Gives back volumes recorded in the journal, for use after the engine died.
// Entries whose app is not running stay in the journal.
void recoverVolumes(const std::wstring& journalPath);

}  // namespace ae
