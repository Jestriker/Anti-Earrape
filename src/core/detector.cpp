// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/detector.h"

#include <algorithm>
#include <cmath>

#include "core/levels.h"

namespace ae {
namespace {
// An app sample block that arrives now was mixed somewhere in this window.
// Measured lag is about 40 ms; the window leaves room for other machines.
constexpr double kLagMinMs = 5, kLagMaxMs = 80;
constexpr double kVerifyMs = 95;          // fast decisions must be confirmed by then
constexpr double kGateDb = -55;           // quieter than this says nothing about "normal"
constexpr double kLearnUp = 6, kLearnDown = 0.67;  // dB/s, settles near the 90th percentile
constexpr double kAdaptUp = 8;            // dB/s while turned down,
constexpr double kAdaptSlower = 4;        // less within this many dB of the ceiling
constexpr double kForgetMs = 100;         // evidence fades this fast between loud passes
constexpr double kFalseAlarmMemoryMs = 60000;
constexpr double kEnergyMs = 150;         // averaging time that tells a blast from drum hits
constexpr double kPatienceMs = 30000;
constexpr int kMaxPatience = 4;
constexpr int kFastPatience = 1;          // the fast path sees a new sound for five passes only
constexpr double kGoesOnDb = 1.5;         // average this close below the trigger level: not just hits
constexpr double kOnlyHitsDb = 1;         // average this far below the release level: just hits
constexpr double kSettleMs = 25;          // until the output surely carries a new volume
constexpr double kReleaseBelow = 4;       // dB below the trigger level
constexpr double kStrikeWindowMs = 10000;
constexpr double kMeterCrestDb = 10;      // held speech peak minus its loudness
constexpr double kRampStartDb = -40;
constexpr double kFalseRampMs = 60;
constexpr double kYieldMs = 1500;
constexpr double kMaxTrialMs = 30000, kMinTrialMs = 4000;
}  // namespace

Detector::Detector(const Tuning& tuning) : t_(tuning), baseline_(tuning.initialBaselineDb) {
    gains_.push_back({-1e9, 1.0});
}

void Detector::setTuning(const Tuning& tuning) {
    t_ = tuning;
    learn(baseline_, 0, 0, 0);
}

double Detector::threshold() const {
    return std::clamp(baseline_ + t_.jumpDb, t_.floorDb, t_.ceilDb);
}

double Detector::releaseThreshold() const {
    // What the app got used to counts as normal, but nothing above the ceiling does.
    return std::max(triggerThreshold_ - kReleaseBelow, std::min(baseline_ + t_.jumpDb - kReleaseBelow, t_.ceilDb));
}

// Normal sound tops the threshold briefly and by a little, a blast by a lot.
double Detector::evidence(double levelDb) const {
    const double over = (levelDb - threshold()) / t_.steepDb;
    return std::min(1 + over * over, t_.mostPerPass);
}

// Sound that has proven to be loud only in short hits has to be loud for longer:
// one more pass (10 ms) each time.
double Detector::needed() const { return t_.sustain + patience_ * t_.mostPerPass; }

bool Detector::listening(double now) const {
    return (state_ == State::Idle || state_ == State::Releasing) && now >= ignoreUntil_;
}

void Detector::learn(double levelDb, double dtMs, double upPerSecond, double downPerSecond) {
    const double diff = levelDb - baseline_;
    baseline_ += diff > 0 ? std::min(diff, upPerSecond * dtMs / 1000) : std::max(diff, -downPerSecond * dtMs / 1000);
    baseline_ = std::clamp(baseline_, t_.floorDb - t_.jumpDb - 2, t_.ceilDb - t_.jumpDb + 10);
}

void Detector::setGain(double now, double gain) {
    if (gain == gain_) return;
    gain_ = gain;
    gains_.push_back({now, gain});
    while (gains_.size() > 2 && gains_[1].first < now - 500) gains_.pop_front();
}

Detector::GainRange Detector::gainRange(double now) const {
    const double from = now - kLagMaxMs, to = now - kLagMinMs;
    double low = 1e9, high = 0;
    for (size_t i = 0; i < gains_.size(); ++i) {
        const double end = i + 1 < gains_.size() ? gains_[i + 1].first : 1e18;
        if (gains_[i].first > to || end < from) continue;
        low = std::min(low, gains_[i].second);
        high = std::max(high, gains_[i].second);
    }
    if (high == 0) low = high = gains_.front().second;
    return {ampToDb(low), ampToDb(high)};
}

// ---------------------------------------------------------------- inputs

void Detector::feedFast(double now, double levelDb) {
    if (!listening(now) || now < fastBlockedUntil_) return;
    if (levelDb < threshold()) return;
    fastScore_ *= std::exp(-std::max(0.0, now - fastAt_ - 15) / kForgetMs);
    fastAt_ = now;
    fastScore_ += evidence(levelDb);
    const double enough = exactTrusted_ ? needed() : std::min(needed(), t_.sustain + kFastPatience * t_.mostPerPass);
    if (fastScore_ >= enough) trigger(now, Source::Fast, levelDb);
    else if (patience_ > 0 && fastScore_ >= t_.sustain) choppyAt_ = now;
}

void Detector::feedOutput(double now, double blockDb, double meanDb) {
    if (!wantsOutput() || now < ignoreUntil_ || now - gains_.back().first < kSettleMs) return;
    double dt = std::max(10.0, now - energyAt_);
    energyAt_ = now;
    if (dt > 30) {
        // Unheard passes were quiet ones, except when it is turned down: then
        // something else was too loud to tell.
        if (state_ == State::Idle) energy_ *= std::exp(-(dt - 10) / kEnergyMs);
        dt = 10;
    }
    energy_ += (dbToPower(meanDb) - energy_) * (1 - std::exp(-dt / kEnergyMs));
    const double averageDb = powerToDb(energy_);
    if (state_ == State::Idle) {
        // It got the benefit of the doubt before, and this time it goes on.
        if (averageDb >= threshold() - kGoesOnDb) trigger(now, Source::Fast, averageDb);
        return;
    }
    if (averageDb >= releaseThreshold()) return;
    hitsAt_ = now;
    if (blockDb >= releaseThreshold() && averageDb < releaseThreshold() - kOnlyHitsDb) choppy_ = true;
}

void Detector::feedExact(double now, double blockDb, double meanDb) {
    if (!exactTrusted_) return;
    const auto [lowDb, highDb] = gainRange(now);
    const double surely = blockDb - highDb;  // at least this loud
    const double maybe = blockDb - lowDb;    // at most this loud

    if (listening(now)) {
        if (surely >= threshold()) {
            exactScore_ += evidence(surely);
            if (exactScore_ >= needed()) trigger(now, Source::Exact, surely);
            else if (patience_ > 0 && exactScore_ >= t_.sustain) choppyAt_ = now;
        } else {
            exactScore_ *= std::exp(-10 / kForgetMs);
            const double mean = meanDb - highDb;
            if (state_ == State::Idle && lowDb == highDb && mean > kGateDb) learn(mean, 10, kLearnUp, kLearnDown);
        }
        return;
    }
    if (state_ == State::Idle) return;  // looking away after a user change

    if (!confirmed_ && surely >= triggerThreshold_ - 2) confirm(now);
    // A blast is loud nearly all the time, music and speech only at the hits.
    energy_ += (dbToPower(meanDb - highDb) - energy_) * (1 - std::exp(-10 / kEnergyMs));
    const bool steady = powerToDb(energy_) >= releaseThreshold();
    if (surely >= releaseThreshold() && !steady) choppy_ = true;
    if (surely >= releaseThreshold() && steady) {
        lastLoud_ = lastNotQuiet_ = now;
        current_.levelDb = std::max(current_.levelDb, surely);
        // Even turned down it is louder than the app normally is: go straight to silent.
        if (confirmed_ && state_ == State::Ducked && surely + ampToDb(t_.duckGain) > baseline_ + 6) {
            state_ = State::Muted;
            current_.muted = true;
            setGain(now, t_.muteGain);
        }
    } else if (maybe >= releaseThreshold() && steady) {
        lastNotQuiet_ = now;  // cannot tell yet: the block may predate the last change
    }
    // Loud but not extreme: slowly accept it as the app's new normal.
    if (lowDb == highDb && surely < t_.ceilDb && surely > kGateDb && surely > baseline_)
        learn(surely, 10, kAdaptUp * std::min(1.0, (t_.ceilDb - surely) / kAdaptSlower), 0);
}

void Detector::feedMeter(double now, double peakDb) {
    const double dt = std::clamp(now - meterAt_, 0.0, 250.0);
    meterAt_ = now;
    if (exactTrusted_) return;

    if (listening(now)) {
        const double level = peakDb - kReleaseBelow;
        if (meterOnly_ && level >= threshold()) {
            exactScore_ += evidence(level);
            if (exactScore_ >= needed()) trigger(now, Source::Meter, level);
            return;
        }
        exactScore_ = 0;
        const double typical = peakDb - kMeterCrestDb;
        if (state_ == State::Idle && typical > kGateDb && typical < threshold())
            learn(typical, dt, kLearnUp, kLearnDown);
        return;
    }
    if (state_ == State::Idle) return;

    if (now - duckedAt_ < 150) meterPeak_ = std::max(meterPeak_, peakDb);
    // The meter holds each hit for 129 ms, so it cannot see the gaps in between.
    if (now - hitsAt_ < 50) return;
    if (peakDb >= std::max(triggerThreshold_ + 2, meterPeak_ - 3)) lastLoud_ = lastNotQuiet_ = now;
    current_.levelDb = std::max(current_.levelDb, peakDb - kReleaseBelow);
}

// ---------------------------------------------------------------- state machine

// Without the app's own samples nothing is learned while it is turned down. So
// if it is still loud when it is let go for a test, but bearable, that is it.
bool Detector::acceptAfterTrial(double now, double levelDb) {
    if (exactTrusted_ || now - trialAt_ >= kYieldMs || levelDb >= t_.ceilDb) return false;
    learn(levelDb - t_.jumpDb + kReleaseBelow, 1000, 1000, 0);
    return true;
}

void Detector::trigger(double now, Source source, double levelDb) {
    fastScore_ = exactScore_ = 0;
    if (acceptAfterTrial(now, levelDb)) return;
    if (!catching_) {
        current_ = {now, 0, false, kSilenceDb};
        catching_ = true;
    }
    if (state_ == State::Idle) heldSince_ = now;
    current_.levelDb = std::max(current_.levelDb, levelDb);
    triggerThreshold_ = threshold();
    energy_ = dbToPower(levelDb);
    energyAt_ = now;
    hitsAt_ = -1e9;
    choppy_ = false;
    state_ = State::Ducked;
    duckedAt_ = lastLoud_ = lastNotQuiet_ = now;
    meterPeak_ = kSilenceDb;
    confirmed_ = false;
    if (now - trialAt_ < kYieldMs) trialMs_ = std::min(trialMs_ * 2, kMaxTrialMs);
    else if (now - trialAt_ > kStrikeWindowMs) trialMs_ = kMinTrialMs;
    if (source != Source::Fast || !exactTrusted_) confirm(now);
    setGain(now, std::min(gain_, t_.duckGain));
}

void Detector::confirm(double now) {
    confirmed_ = true;
    falseAlarms_ = 0;
    strikes_ = now - lastCatchEnd_ < kStrikeWindowMs ? strikes_ + 1 : 0;
}

void Detector::update(double now) {
    if (patience_ > 0 && now - choppyAt_ > kPatienceMs) patience_ = 0;
    if (state_ == State::Ducked || state_ == State::Muted) {
        if (!confirmed_ && exactTrusted_ && now - duckedAt_ >= kVerifyMs) {
            if (now - falseAlarmAt_ > kFalseAlarmMemoryMs) falseAlarms_ = 0;
            falseAlarmAt_ = now;
            fastBlockedUntil_ = now + 2000 * std::pow(2.0, std::min(falseAlarms_++, 4));
            beginRelease(now, kFalseRampMs);
        } else if (now - lastNotQuiet_ >= std::min(t_.holdMs * std::pow(2.0, std::min(strikes_, 8)), t_.maxHoldMs)) {
            beginRelease(now, t_.rampMs);
        } else if (!exactTrusted_ && now - duckedAt_ >= trialMs_) {
            trialAt_ = now;  // the meter cannot tell loud from blasting: try letting go
            beginRelease(now, t_.rampMs);
        } else if (state_ == State::Ducked && confirmed_ && now - lastLoud_ < 100 && now - hitsAt_ >= 50 &&
                   // Without its own samples it can only be judged until it is silent.
                   now - duckedAt_ >= (strikes_ > 0 && exactTrusted_ ? t_.muteAfterMs / 2 : t_.muteAfterMs)) {
            state_ = State::Muted;
            current_.muted = true;
            setGain(now, t_.muteGain);
        }
    }
    if (state_ == State::Releasing) {
        const double k = rampLength_ > 0 ? (now - rampStart_) / rampLength_ : 1;
        if (k >= 1) finish(now);
        else setGain(now, std::max(gain_, dbToAmp(rampFromDb_ * (1 - k))));
    }
}

void Detector::beginRelease(double now, double rampMs) {
    if (confirmed_) lastCatchEnd_ = now;
    if (choppy_) {
        patience_ = std::min(patience_ + 1, kMaxPatience);
        choppyAt_ = now;
        strikes_ = 0;
    }
    current_.durationMs = now - current_.startMs;
    state_ = State::Releasing;
    rampStart_ = now;
    rampLength_ = rampMs;
    rampFromDb_ = std::max(ampToDb(gain_), kRampStartDb);
}

void Detector::finish(double now) {
    state_ = State::Idle;
    setGain(now, 1);
    fastScore_ = exactScore_ = 0;
    if (catching_ && confirmed_) finished_ = current_;
    catching_ = false;
    confirmed_ = false;
}

void Detector::release(double now) {
    if (state_ == State::Ducked || state_ == State::Muted) beginRelease(now, 0);
    if (state_ == State::Releasing) finish(now);
}

void Detector::yield(double now) {
    release(now);
    ignoreUntil_ = now + kYieldMs;
}

std::optional<Catch> Detector::takeCatch() {
    auto c = finished_;
    finished_.reset();
    return c;
}

}  // namespace ae
