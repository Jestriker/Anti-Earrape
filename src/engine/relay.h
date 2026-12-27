// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <mmdeviceapi.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/detector.h"
#include "core/levels.h"
#include "engine/win.h"

namespace ae {

class Inbox;
enum class RelayFault { None, Deaf, Hangs, Breaks };  // for tests

// Delay mode for one app. While the engine holds the app at a whisper, this
// reads the app's own sound back, has LookAhead take the blasts out, and plays
// the rest on the same output, about 50 ms late. It has its own thread, and
// never waits for the engine's.
class Relay {
public:
    struct Options {
        DWORD pid = 0;
        std::wstring exe;
        ComPtr<IMMDevice> device;
        DWORD rate = 48000;
        double calibrationDb = 0;
        std::shared_ptr<Inbox> engine;  // woken when there is news
        std::shared_ptr<std::atomic<RelayFault>> fault;
    };
    enum class Phase { Opening, Ready, Playing, Failed };
    struct Status {
        Phase phase = Phase::Opening;
        double progressAt = 0;     // when the thread last came by
        double impossibleMs = 0;   // for how long it has been hearing what cannot be the app
        double peakDb = kSilenceDb;  // the loudest it heard from the app since the last status()
        State state = State::Idle;
        double levelDb = kSilenceDb, thresholdDb = 0;
        std::vector<Catch> catches;
        Memory memory;             // what the detector has learned so far
        double heardMs = 0;
        std::optional<Catch> missed;
    };

    explicit Relay(Options options);
    ~Relay();  // stops it. A thread that hangs is left behind.
    Relay(const Relay&) = delete;
    Relay& operator=(const Relay&) = delete;

    // The app now sits at this fraction of the volume the user has it at: undo
    // that and play it.
    void play(const Detector& detector, double fraction, double userVolume);
    void setTuning(const Tuning& tuning);
    void teach(Answer answer, bool sure);
    void setMemory(const Memory& memory);
    Status status();
    // How loud it is in the output, as the mixer's own meter shows it.
    double playedDb() const;

    // Silent as soon as this returns, unless the thread hangs. Gives the
    // detector back if it was playing.
    std::optional<Detector> stop();

    // Waits for threads that are still closing their streams.
    static void waitForAll(DWORD ms);

private:
    struct Core;
    std::shared_ptr<Core> core_;
};

}  // namespace ae
