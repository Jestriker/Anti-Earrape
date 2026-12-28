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
constexpr double kLeastJump = 5, kLeastShapedJump = 4;  // whatever the user says
constexpr double kLeastCrest = 1.5, kMostCrest = 7;
constexpr double kLeastShapedMs = 200, kSoonerMs = 125, kLaterMs = 40;  // per dB that the user moved the stop
constexpr size_t kShapeLooks = 15, kFewestLooks = 10;  // blocks needed to see a shape
constexpr struct { size_t looks; double withinDb; } kFlat[] = {{25, 1.2}, {40, 3}};
constexpr double kFlatPart = 0.93;
constexpr double kCleanCrest = 0.8;       // this far from squashed is surely not
constexpr double kMildDb = 3, kMildMs = 250;  // hardly past the threshold, and clean: a loud laugh
constexpr double kHeldMemoryMs = 20000;
constexpr double kMostlyBlast = 0.35;     // this much of it is enough
// Hardly any blast goes on for so long without a break, but music does. The
// further it is above normal, the longer it takes to believe that.
constexpr double kMusicMs = 12000, kMostMusicMs = 120000, kMusicDb = 10, kMusicDoublesDb = 3, kBrickCrest = 3.5;
constexpr double kBreakMs = 300, kBreakDb = 2;  // averaging time, and dB above normal, that make a break
constexpr double kMostCeilLift = 2.5;     // the user can move the ceiling by this much
constexpr double kAcceptAbove = 4;        // dB from what was accepted to the new threshold
constexpr double kNotableDb = 5;          // above normal, worth remembering in case the user complains
constexpr double kRecallCatchMs = 600000, kGuessMs = 10000;
constexpr double kStepDb = 2, kMostStepDb = 6, kMostSooner = 6, kMostLater = 8, kClearlyDb = 1.5, kMostGuessed = 3;
constexpr double kToldPart = 0.3;         // the user's word is remembered for longer than a guess
constexpr double kAdaptUp = 8;            // dB/s while turned down,
constexpr double kAdaptUpTold = 1;        // or this if the user missed a catch before,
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

Detector::Detector(const Tuning& tuning) : t_(tuning), normal_(tuning.initialBaselineDb), recentDb_(tuning.initialBaselineDb) {
    gains_.push_back({-1e9, 1.0});
}

void Detector::setTuning(const Tuning& tuning) {
    t_ = tuning;
    normal_ = memory_.normalDb(t_.initialBaselineDb);
}

void Detector::setMemory(const Memory& memory) {
    memory_ = memory;
    normal_ = memory_.normalDb(t_.initialBaselineDb);
    if (t_.learns) recentDb_ = normal_;
}

void Detector::setExactTrusted(bool trusted) {
    if (trusted == exactTrusted_) return;
    if (learns()) recentDb_ = baseline();
    exactTrusted_ = trusted;
}

double Detector::recent() const { return std::clamp(recentDb_, t_.floorDb - t_.jumpDb - 2, t_.ceilDb - t_.jumpDb + 10); }

double Detector::baseline() const {
    return learns() ? std::clamp(normal_, t_.knownFloorDb - t_.knownJumpDb - 2, t_.ceilDb - t_.jumpDb + 10) : recent();
}

double Detector::jump() const { return t_.jumpDb + (learns() ? (t_.knownJumpDb - t_.jumpDb) * memory_.sure() : 0) + memory_.biasDb; }

double Detector::floor() const {
    return t_.floorDb + (learns() ? (t_.knownFloorDb - t_.floorDb) * memory_.sure() : 0) + std::min(memory_.biasDb, 0.0);
}

double Detector::ceiling() const { return t_.ceilDb + std::clamp(memory_.biasDb, 0.0, kMostCeilLift); }

double Detector::threshold() const {
    return std::clamp(baseline() + std::max(jump(), kLeastJump), floor(), ceiling());
}

double Detector::shapedThreshold() const {
    if (!learns()) return threshold();
    const double shaped = t_.jumpDb + (t_.shapedJumpDb - t_.jumpDb) * memory_.sure() + memory_.biasDb;
    return std::min(std::max(baseline() + std::max(shaped, kLeastShapedJump), floor()), threshold());
}

double Detector::shapedMs() const {
    if (!t_.learns) return kLeastShapedMs;
    return std::max(t_.shapedMs + (memory_.biasDb < 0 ? kSoonerMs : kLaterMs) * memory_.biasDb, kLeastShapedMs);
}

double Detector::crestLimit() const { return std::clamp(t_.crestDb + memory_.crestDb, kLeastCrest, kMostCrest); }

double Detector::releaseThreshold() const {
    // What the app got used to counts as normal, but nothing above the ceiling does.
    if (forItsShape_) return std::min(triggerThreshold_ - kReleaseBelow / 2 + std::max(0.0, baseline() - baselineThen_), ceiling());
    return std::max(triggerThreshold_ - kReleaseBelow, std::min(baseline() + jump() - kReleaseBelow, ceiling()));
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

void Detector::follow(double levelDb, double dtMs, double upPerSecond, double downPerSecond) {
    const double from = recent(), diff = levelDb - from;
    recentDb_ = from + (diff > 0 ? std::min(diff, upPerSecond * dtMs / 1000) : std::max(diff, -downPerSecond * dtMs / 1000));
}

void Detector::hear(double levelDb, double ms) {
    memory_.hear(levelDb, ms);
    heardMs_ += ms;
    normal_ = memory_.normalDb(t_.initialBaselineDb);
}

// ---------------------------------------------------------------- the shape of the sound

void Detector::look(double now, double levelDb, double crestDb) {
    if (now - lookedAt_ > 300) looks_.clear();
    lookedAt_ = now;
    looks_.push_back({dbToPower(levelDb), crestDb});
    if (looks_.size() > std::rbegin(kFlat)->looks) looks_.pop_front();
}

Detector::Shape Detector::lately() const {
    double power = 0, crest = 0;
    size_t n = 0;
    for (auto it = looks_.rbegin(); it != looks_.rend() && n < kShapeLooks; ++it, ++n) {
        power += it->power;
        crest += it->power * it->crestDb;
    }
    if (power <= 0) return {kSilenceDb, 12};
    return {powerToDb(power / double(n)), crest / power};
}

// Amplified until it is a brick, sound has hardly any peaks left. Screams,
// tones and hiss have some, but their loudness never changes.
bool Detector::blastShaped() const {
    if (!learns() || looks_.size() < kFewestLooks) return false;
    if (lately().crestDb <= crestLimit()) return true;
    for (const auto& [n, withinDb] : kFlat) {
        if (looks_.size() < n) continue;
        const auto from = looks_.end() - std::ptrdiff_t(n);
        double power = 0;
        for (auto it = from; it != looks_.end(); ++it) power += it->power / double(n);
        const double low = power * dbToPower(-withinDb), high = power * dbToPower(withinDb);
        const auto even = std::count_if(from, looks_.end(), [&](auto& l) { return l.power > low && l.power < high; });
        if (double(even) >= kFlatPart * double(n)) return true;
    }
    return false;
}

// Keeps what was loud but let through, in case the user says it was a blast.
void Detector::remember(double now) {
    while (!moments_.empty() && now - moments_.front().startMs > kRecallMs) moments_.pop_front();
    if (looks_.size() < kFewestLooks) return;
    const Shape s = lately();
    const double over = s.levelDb - baseline();
    if (over < kNotableDb) return;
    const Catch moment{now, 0, false, s.levelDb, over, s.crestDb};
    if (moments_.empty() || now - moments_.back().startMs > 1000) moments_.push_back(moment);
    else if (s.levelDb > moments_.back().levelDb) moments_.back() = moment;
}

std::optional<Catch> Detector::letThrough(double now, double withinMs) const {
    const Catch* most = nullptr;
    for (auto& m : moments_)
        if (now - m.startMs <= withinMs && (!most || m.overDb > most->overDb)) most = &m;
    return most ? std::optional(*most) : std::nullopt;
}

void Detector::teach(double now, Answer answer, bool sure) {
    if (answer == Answer::Missed) {
        const auto missed = letThrough(now, sure ? kRecallMs : kGuessMs);
        if (!sure) {
            if (missed && memory_.biasDb > -kMostGuessed) memory_.biasDb = std::max(memory_.biasDb - kStepDb / 2, -kMostGuessed);
            return;
        }
        const double least = std::max(-kMostSooner, memory_.biasDb - kMostStepDb);
        memory_.biasDb = std::max(memory_.biasDb - kStepDb, least);
        if (missed) {
            // The next one like it has to be clearly past the stop.
            memory_.forgetAbove(missed->levelDb - 3);
            normal_ = memory_.normalDb(t_.initialBaselineDb);
            recentDb_ = std::min(recentDb_, missed->levelDb - missed->overDb);
            if (missed->crestDb > crestLimit() && missed->crestDb < kMostCrest) memory_.crestDb = missed->crestDb + 0.3 - t_.crestDb;
            const auto stopped = [&] {
                return missed->levelDb - kClearlyDb >= (missed->crestDb <= crestLimit() ? shapedThreshold() : threshold());
            };
            while (!stopped() && memory_.biasDb > least) memory_.biasDb = std::max(memory_.biasDb - 0.5, least);
        }
        moments_.clear();
        return;
    }
    if (!catching_ && now - lastCatchAt_ > kRecallCatchMs) return;
    const Catch& wrong = catching_ ? current_ : lastCatch_;
    if (sure) memory_.biasDb = std::min(memory_.biasDb + kStepDb, kMostLater);
    else if (memory_.biasDb < kMostGuessed) memory_.biasDb = std::min(memory_.biasDb + kStepDb / 2, kMostGuessed);
    if (const double more = wrong.levelDb + kClearlyDb - shapedThreshold(); sure && more > 0) {
        // For now this is normal. That fades, so if it was an exception it stays one.
        if (learns()) memory_.accept(normal_ + more, kToldPart);
        normal_ = memory_.normalDb(t_.initialBaselineDb);
        recentDb_ = recent() + more;
    }
    lastCatchAt_ = -1e9;
    release(now);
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
    if (fastScore_ >= enough) trigger(now, Source::Fast, levelDb, threshold());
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
        if (averageDb >= threshold() - kGoesOnDb) trigger(now, Source::Fast, averageDb, threshold());
        return;
    }
    if (averageDb >= releaseThreshold()) return;
    hitsAt_ = now;
    if (blockDb >= releaseThreshold() && averageDb < releaseThreshold() - kOnlyHitsDb) choppy_ = true;
}

void Detector::feedExact(double now, double blockDb, double meanDb, double crestDb) {
    if (!exactTrusted_) return;
    const auto [lowDb, highDb] = gainRange(now);
    const double surely = blockDb - highDb;  // at least this loud
    const double maybe = blockDb - lowDb;    // at most this loud
    const double mean = meanDb - highDb;
    const bool known = lowDb == highDb;
    if (known) look(now, mean, crestDb);
    const bool blast = blastShaped();
    if (known) {
        if (now - loudnessAt_ > kBreakMs) loudSince_ = now;  // nobody knows what was in between
        const double pause = std::clamp(now - loudnessAt_, 10.0, 5000.0);
        loudness_ += (dbToPower(mean) - loudness_) * (1 - std::exp(-pause / kBreakMs));
        loudnessAt_ = now;
        if (powerToDb(loudness_) < baseline() + kBreakDb) loudSince_ = now;
    }

    if (listening(now)) {
        shapedMs_ = blast && known && lately().levelDb >= shapedThreshold() ? shapedMs_ + 10 : 0;
        if (shapedMs_ >= shapedMs()) {
            trigger(now, Source::Exact, lately().levelDb, shapedThreshold());
            return;
        }
        if (state_ == State::Idle) remember(now);
        if (surely >= threshold()) {
            exactScore_ += evidence(surely);
            if (exactScore_ >= needed()) trigger(now, Source::Exact, surely, threshold());
            else if (patience_ > 0 && exactScore_ >= t_.sustain) choppyAt_ = now;
            return;
        }
        exactScore_ *= std::exp(-10 / kForgetMs);
        if (state_ != State::Idle || !known || mean <= kGateDb) return;
        if (!learns()) return follow(mean, 10, kLearnUp, kLearnDown);
        // Whatever sounds like a blast never becomes normal.
        if (!blast || mean < shapedThreshold() - kReleaseBelow / 2) hear(mean, 10);
        return;
    }
    if (state_ == State::Idle) return;  // looking away after a user change

    if (!confirmed_ && surely >= triggerThreshold_ - 2) confirm(now);
    // A blast is loud nearly all the time, music and speech only at the hits.
    energy_ += (dbToPower(mean) - energy_) * (1 - std::exp(-10 / kEnergyMs));
    const bool steady = blast || powerToDb(energy_) >= releaseThreshold();
    const bool loud = surely >= releaseThreshold();
    if (loud) choppy_ = !blast && (choppy_ || !steady);
    if (loud && known && learns()) {
        judgeHeld(now, mean, crestDb, blast);
        if (state_ == State::Releasing) return;  // it was fine after all
    }
    if (loud && steady) {
        lastLoud_ = lastNotQuiet_ = now;
        current_.levelDb = std::max(current_.levelDb, surely);
        // Even turned down it is louder than the app normally is: go straight to silent.
        if (confirmed_ && state_ == State::Ducked && surely + ampToDb(t_.duckGain) > baseline() + 6) {
            state_ = State::Muted;
            current_.muted = true;
            setGain(now, t_.muteGain);
        }
    } else if (maybe >= releaseThreshold() && steady) {
        lastNotQuiet_ = now;  // cannot tell yet: the block may predate the last change
    }
    // Loud but not extreme: in games and players it slowly becomes normal.
    if (!learns() && known && surely < t_.ceilDb && surely > kGateDb && surely > baseline())
        follow(surely, 10, (memory_.biasDb < 0 ? kAdaptUpTold : kAdaptUp) * std::min(1.0, (t_.ceilDb - surely) / kAdaptSlower), 0);
}

// Somebody who is simply louder than the others, or music, must not stay down.
void Detector::judgeHeld(double now, double levelDb, double crestDb, bool blast) {
    const double pause = now - heldAt_;
    heldAt_ = now;
    if (pause > 100) {
        const double fade = std::exp(-pause / kHeldMemoryMs);
        heldMs_ *= fade, heldBlastMs_ *= fade, heldPower_ *= fade, heldCrest_ *= fade;
    }
    heldMs_ += 10;
    heldBlastMs_ += blast ? 10 : 0;
    heldPower_ += 10 * dbToPower(levelDb);
    heldCrest_ += 10 * dbToPower(levelDb) * crestDb;
    if (looks_.size() >= kFewestLooks) current_.crestDb = std::min(current_.crestDb, lately().crestDb);
    else current_.crestDb = std::min(current_.crestDb, crestDb);
    const double heldDb = powerToDb(heldPower_ / heldMs_), crest = heldCrest_ / heldPower_;
    if (heldDb >= ceiling()) return;
    const bool clean = heldBlastMs_ < kMostlyBlast * heldMs_ && crest >= crestLimit() + kCleanCrest;
    if (clean && heldMs_ < t_.acceptMs && now - duckedAt_ >= kMildMs && current_.levelDb < threshold() + kMildDb) {
        choppy_ = true;  // next time it has to be loud for longer
        beginRelease(now, t_.rampMs);
        return;
    }
    const double over = std::max(0.0, heldDb - baseline() - kMusicDb) + (crest > kBrickCrest ? 0 : kMusicDoublesDb);
    const bool music = now - loudSince_ >= std::min(kMusicMs * std::pow(2.0, over / kMusicDoublesDb), kMostMusicMs);
    if (!music && (!clean || heldMs_ < t_.acceptMs)) return;
    memory_.accept(heldDb + kAcceptAbove - (clean ? threshold() : shapedThreshold()) + baseline());
    normal_ = memory_.normalDb(t_.initialBaselineDb);
    heldMs_ = heldBlastMs_ = heldPower_ = heldCrest_ = 0;
    choppy_ = false;
    beginRelease(now, t_.rampMs);
}

void Detector::feedMeter(double now, double peakDb) {
    const double dt = std::clamp(now - meterAt_, 0.0, 250.0);
    meterAt_ = now;
    if (exactTrusted_) return;

    if (listening(now)) {
        const double level = peakDb - kReleaseBelow;
        if (meterOnly_ && level >= threshold()) {
            exactScore_ += evidence(level);
            if (exactScore_ >= needed()) trigger(now, Source::Meter, level, threshold());
            return;
        }
        exactScore_ = 0;
        const double typical = peakDb - kMeterCrestDb;
        if (state_ == State::Idle && typical > kGateDb && typical < threshold()) {
            follow(typical, dt, kLearnUp, kLearnDown);
        }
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
    follow(levelDb - t_.jumpDb + kReleaseBelow, 1000, 1000, 0);
    return true;
}

void Detector::trigger(double now, Source source, double levelDb, double stopDb) {
    fastScore_ = exactScore_ = shapedMs_ = 0;
    if (acceptAfterTrial(now, levelDb)) return;
    if (!catching_) {
        current_ = {now, 0, false, kSilenceDb};
        catching_ = true;
        while (!moments_.empty() && now - moments_.back().startMs < 500) moments_.pop_back();  // that was this one
    }
    if (state_ == State::Idle) heldSince_ = now;
    current_.levelDb = std::max(current_.levelDb, levelDb);
    current_.overDb = std::max(current_.overDb, levelDb - baseline());
    triggerThreshold_ = stopDb;
    forItsShape_ = stopDb < threshold();
    baselineThen_ = baseline();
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
    if (catching_ && confirmed_) {
        finished_ = lastCatch_ = current_;
        lastCatchAt_ = now;
    }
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
