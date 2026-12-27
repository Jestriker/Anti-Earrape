// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <deque>
#include <optional>

#include "core/policy.h"

namespace ae {

enum class State { Idle, Ducked, Muted, Releasing };

struct Catch {
    double startMs = 0;
    double durationMs = 0;
    bool muted = false;
    double levelDb = -200;
};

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
    void feedExact(double now, double blockDb, double meanDb);

    // The app's peak meter, measured before its volume.
    void feedMeter(double now, double peakDb);

    // A whole pass of the output, volume divided out, when this app clearly made
    // nearly all of it. Stands in for feedExact() while wantsOutput().
    void feedOutput(double now, double blockDb, double meanDb);
    bool wantsOutput() const {
        return !exactTrusted_ && !meterOnly_ && (state_ == State::Ducked || (state_ == State::Idle && patience_ > 0));
    }

    // Whether feedExact() data can be relied on. Without it the meter decides.
    void setExactTrusted(bool trusted) { exactTrusted_ = trusted; }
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
    double baseline() const { return baseline_; }
    std::optional<Catch> takeCatch();

private:
    enum class Source { Fast, Exact, Meter };
    struct GainRange {
        double lowDb;
        double highDb;
    };

    void trigger(double now, Source source, double levelDb);
    bool acceptAfterTrial(double now, double levelDb);
    void confirm(double now);
    void beginRelease(double now, double rampMs);
    void finish(double now);
    void setGain(double now, double gain);
    GainRange gainRange(double now) const;
    void learn(double levelDb, double dtMs, double upPerSecond, double downPerSecond);
    double releaseThreshold() const;
    double evidence(double levelDb) const;
    double needed() const;
    bool listening(double now) const;

    Tuning t_;
    State state_ = State::Idle;
    double gain_ = 1;
    double baseline_;
    bool exactTrusted_ = false;
    bool meterOnly_ = false;

    double fastScore_ = 0, fastAt_ = -1e9;
    double exactScore_ = 0;
    double meterAt_ = -1e9;
    double ignoreUntil_ = -1e9;
    double fastBlockedUntil_ = -1e9;
    int falseAlarms_ = 0;
    double falseAlarmAt_ = -1e9;

    bool confirmed_ = false;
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
