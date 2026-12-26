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
constexpr double kAdaptUp = 8;            // dB/s while turned down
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
    return std::max(triggerThreshold_ - kReleaseBelow, baseline_ + t_.jumpDb - kReleaseBelow);
}

double Detector::evidence(double levelDb) const { return 1 + (levelDb - threshold()) / 3; }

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
    if (now - fastAt_ > 35) fastScore_ = 0;
    fastAt_ = now;
    fastScore_ += evidence(levelDb);
    if (fastScore_ >= t_.sustain) trigger(now, Source::Fast, levelDb);
}

void Detector::feedExact(double now, double blockDb, double meanDb) {
    if (!exactTrusted_) return;
    const auto [lowDb, highDb] = gainRange(now);
    const double surely = blockDb - highDb;  // at least this loud
    const double maybe = blockDb - lowDb;    // at most this loud

    if (listening(now)) {
        if (surely >= threshold()) {
            exactScore_ += evidence(surely);
            if (exactScore_ >= t_.sustain) trigger(now, Source::Exact, surely);
        } else {
            exactScore_ = std::max(0.0, exactScore_ - 2);
            const double mean = meanDb - highDb;
            if (state_ == State::Idle && lowDb == highDb && mean > kGateDb) learn(mean, 10, kLearnUp, kLearnDown);
        }
        return;
    }
    if (state_ == State::Idle) return;  // looking away after a user change

    if (!confirmed_ && surely >= triggerThreshold_ - 2) confirm(now);
    if (surely >= releaseThreshold()) {
        lastLoud_ = lastNotQuiet_ = now;
        current_.levelDb = std::max(current_.levelDb, surely);
        // Even turned down it is louder than the app normally is: go straight to silent.
        if (confirmed_ && state_ == State::Ducked && surely + ampToDb(t_.duckGain) > baseline_ + 6) {
            state_ = State::Muted;
            current_.muted = true;
            setGain(now, t_.muteGain);
        }
    } else if (maybe >= releaseThreshold()) {
        lastNotQuiet_ = now;  // cannot tell yet: the block may predate the last change
    }
    // Loud but not extreme: slowly accept it as the app's new normal.
    if (lowDb == highDb && surely < t_.ceilDb && surely > kGateDb && surely > baseline_)
        learn(surely, 10, kAdaptUp, 0);
}

void Detector::feedMeter(double now, double peakDb) {
    const double dt = std::clamp(now - meterAt_, 0.0, 250.0);
    meterAt_ = now;
    if (exactTrusted_) return;

    if (listening(now)) {
        const double level = peakDb - kReleaseBelow;
        if (meterOnly_ && level >= threshold()) {
            exactScore_ += evidence(level);
            if (exactScore_ >= t_.sustain) trigger(now, Source::Meter, level);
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
    if (peakDb >= std::max(triggerThreshold_ + 2, meterPeak_ - 3)) lastLoud_ = lastNotQuiet_ = now;
    current_.levelDb = std::max(current_.levelDb, peakDb - kReleaseBelow);
}

// ---------------------------------------------------------------- state machine

void Detector::trigger(double now, Source source, double levelDb) {
    fastScore_ = exactScore_ = 0;
    if (!catching_) {
        current_ = {now, 0, false, kSilenceDb};
        catching_ = true;
    }
    if (state_ == State::Idle) heldSince_ = now;
    current_.levelDb = std::max(current_.levelDb, levelDb);
    triggerThreshold_ = threshold();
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
    if (state_ == State::Ducked || state_ == State::Muted) {
        if (!confirmed_ && exactTrusted_ && now - duckedAt_ >= kVerifyMs) {
            fastBlockedUntil_ = now + 2000 * std::pow(2.0, std::min(falseAlarms_++, 4));
            beginRelease(now, kFalseRampMs);
        } else if (now - lastNotQuiet_ >= std::min(t_.holdMs * std::pow(2.0, std::min(strikes_, 8)), t_.maxHoldMs)) {
            beginRelease(now, t_.rampMs);
        } else if (!exactTrusted_ && now - duckedAt_ >= trialMs_) {
            trialAt_ = now;  // the meter cannot tell loud from blasting: try letting go
            beginRelease(now, t_.rampMs);
        } else if (state_ == State::Ducked && confirmed_ && now - lastLoud_ < 100 &&
                   now - duckedAt_ >= (strikes_ > 0 ? t_.muteAfterMs / 2 : t_.muteAfterMs)) {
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
