// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <deque>
#include <optional>

#include "core/memory.h"
#include "core/policy.h"

namespace ae {

enum class State { Idle, Ducked, Muted, Releasing };

struct Catch {
    double startMs = 0;
    double durationMs = 0;
    bool muted = false;
    double levelDb = -200;
    double overDb = 0;    // above what is normal for the app
    double crestDb = 12;  // see BlockLevel
};

// What the user can tell it. It moves the point at which this app is stopped.
enum class Answer { Missed, Wrong };

// Decides, for one app, how far to turn it down. No clocks, no audio API:
// the caller passes the time in and applies gain() to the user's volume.
class Detector {
public:
    explicit Detector(const Tuning& tuning = {});

    void setTuning(const Tuning& tuning);

    // Loudness this app added to the output in the pass that just finished,
    // with the app's volume already divided out. Only needed for loud passes.
    void feedFast(double now, double levelDb);

    // One block of the app's own audio. Arrives late and is measured after the
    // app's current gain, so the detector works out which gain it was made with.
    void feedExact(double now, double blockDb, double meanDb, double crestDb = 12);

    // The app's peak meter, measured before its volume.
    void feedMeter(double now, double peakDb);

    // A whole pass of the output, volume divided out, when this app clearly made
    // nearly all of it. Stands in for feedExact() while wantsOutput().
    void feedOutput(double now, double blockDb, double meanDb);
    bool wantsOutput() const {
        return !exactTrusted_ && !meterOnly_ && (state_ == State::Ducked || (state_ == State::Idle && patience_ > 0));
    }

    // Whether feedExact() data can be relied on. Without it the meter decides.
    void setExactTrusted(bool trusted);
    bool exactTrusted() const { return exactTrusted_; }

    // Whether the meter is the only source at all (no output capture either).
    void setMeterOnly(bool meterOnly) { meterOnly_ = meterOnly; }

    void update(double now);

    // Gives the volume back immediately.
    void release(double now);
    // The user changed the volume: stop controlling it and look away briefly.
    void yield(double now);

    double gain() const { return gain_; }
    State state() const { return state_; }
    bool active() const { return state_ != State::Idle; }
    double threshold() const;
    double shapedThreshold() const;  // the same for sound with the shape of a blast
    double baseline() const;           // normal loudness
    std::optional<Catch> takeCatch();

    // What it has learned, to be kept until the next start.
    const Memory& memory() const { return memory_; }
    void setMemory(const Memory& memory);
    double heardMs() const { return heardMs_; }  // how much of that is its own

    // The loudest thing lately that was let through, if it was clearly louder
    // than normal.
    static constexpr double kRecallMs = 60000;
    std::optional<Catch> letThrough(double now, double withinMs = kRecallMs) const;
    // `sure` if the user said so, not if it is only a guess from what they did.
    void teach(double now, Answer answer, bool sure = true);

private:
    enum class Source { Fast, Exact, Meter };
    struct GainRange {
        double lowDb;
        double highDb;
    };

    void trigger(double now, Source source, double levelDb, double stopDb);
    bool acceptAfterTrial(double now, double levelDb);
    void confirm(double now);
    void beginRelease(double now, double rampMs);
    void finish(double now);
    void setGain(double now, double gain);
    GainRange gainRange(double now) const;
    void follow(double levelDb, double dtMs, double upPerSecond, double downPerSecond);
    void hear(double levelDb, double ms);
    struct Shape {
        double levelDb, crestDb;
    };
    void look(double now, double levelDb, double crestDb);
    Shape lately() const;
    bool blastShaped() const;
    void remember(double now);
    void judgeHeld(double now, double levelDb, double crestDb, bool blast);
    double crestLimit() const;
    double ceiling() const;
    double floor() const;
    double jump() const;
    double shapedMs() const;
    double recent() const;
    bool learns() const { return t_.learns && exactTrusted_; }
    double releaseThreshold() const;
    double evidence(double levelDb) const;
    double needed() const;
    bool listening(double now) const;

    Tuning t_;
    State state_ = State::Idle;
    double gain_ = 1;
    Memory memory_;
    double normal_;             // what the memory says
    double recentDb_;           // follows the sound within seconds: for all that is not learned
    double heardMs_ = 0;
    bool exactTrusted_ = false;
    bool meterOnly_ = false;

    double fastScore_ = 0, fastAt_ = -1e9;
    double exactScore_ = 0;
    double meterAt_ = -1e9;
    double ignoreUntil_ = -1e9;
    double fastBlockedUntil_ = -1e9;
    int falseAlarms_ = 0;
    double falseAlarmAt_ = -1e9;

    struct Look {
        double power, crestDb;
    };
    std::deque<Look> looks_;    // the last blocks of the app's own sound
    double lookedAt_ = -1e9;
    double shapedMs_ = 0;       // how long it has been loud and shaped like a blast
    std::deque<Catch> moments_; // the loudest of each second that got through
    Catch lastCatch_;
    double lastCatchAt_ = -1e9;
    // Loud sound that was held down lately, and how much of it had the shape of a blast.
    double heldMs_ = 0, heldBlastMs_ = 0, heldPower_ = 0, heldCrest_ = 0, heldAt_ = -1e9;
    double loudSince_ = 0, loudness_ = 0, loudnessAt_ = -1e9;  // without a break, and the average that tells

    bool confirmed_ = false;
    bool forItsShape_ = false;  // caught at the lower threshold
    double baselineThen_ = 0;
    double duckedAt_ = 0;
    double triggerThreshold_ = 0;
    double lastLoud_ = -1e9;
    double lastNotQuiet_ = -1e9;
    double energy_ = 0;          // average power while turned down
    double energyAt_ = -1e9;     // only kept by feedOutput()
    double hitsAt_ = -1e9;       // when the output last showed that it is loud only now and then
    bool choppy_ = false;        // this catch turned out to be loud only now and then
    double choppyAt_ = -1e9;
    int patience_ = 0;           // how often that happened lately
    double meterPeak_ = -200;
    double trialMs_ = 4000, trialAt_ = -1e9;
    double heldSince_ = 0;
    int strikes_ = 0;
    double lastCatchEnd_ = -1e9;

    double rampStart_ = 0, rampFromDb_ = 0, rampLength_ = 0;

    std::deque<std::pair<double, double>> gains_;  // time, gain
    Catch current_;
    bool catching_ = false;
    std::optional<Catch> finished_;
};

}  // namespace ae
