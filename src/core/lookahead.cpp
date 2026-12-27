// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/lookahead.h"

#include <algorithm>
#include <cmath>

namespace ae {
namespace {
constexpr double kImpossible = 8;        // times full scale: no app plays that
constexpr double kSilenceAfterMs = 100;  // more than a volume change needs to come through
constexpr double kExactLagMs = 38;       // the detector expects these levels as late as Windows' taps are
constexpr double kAttackMs = 0.45;
constexpr double kLimitRecoverDb = 2;    // per packet
}  // namespace

LookAhead::LookAhead(const Detector& detector, double rate, double calibrationDb, double volume)
    : detector_(detector),
      line_(size_t(rate * kAheadMs / 1000) * 2, 0.f),
      scale_(dbToAmp(calibrationDb)),
      levelDbOffset_(calibrationDb - ampToDb(volume)),
      attack_(1 - std::exp(-1000 / (rate * kAttackMs))) {
    detector_.setExactTrusted(true);
    detector_.setMeterOnly(false);
    meter_.configure(rate, 2);
}

bool LookAhead::process(double now, float* stereo, size_t frames) {
    const size_t samples = frames * 2;
    const bool possible = std::all_of(stereo, stereo + samples, [&](float x) { return std::fabs(x) * scale_ <= kImpossible; });
    if (!possible) silentUntil_ = now + kSilenceAfterMs;  // also for NaN
    if (now < silentUntil_) std::fill_n(stereo, samples, 0.f);

    const BlockLevel level = meter_.process(stereo, frames);
    const double db = powerToDb(level.weighted) + levelDbOffset_;
    detector_.feedFast(now, db);
    detector_.update(now);
    const double held = detector_.gain();

    // Turning down takes the detector up to three packets if a blast is not
    // extreme. Until then, and whatever it decides, this much is the most.
    limit_ = std::min(1.0, limit_ * dbToAmp(kLimitRecoverDb));
    if (const double over = db - detector_.threshold(); over > 0) limit_ = std::min(limit_, dbToAmp(-over));

    late_.push_back({now, level.weighted * held * held, level.mean * held * held, level.crestDb});
    for (; !late_.empty() && now - late_.front().at >= kExactLagMs; late_.pop_front())
        detector_.feedExact(now, powerToDb(late_.front().weighted) + levelDbOffset_, powerToDb(late_.front().mean) + levelDbOffset_,
                            late_.front().crestDb);

    const double meanDb = powerToDb(level.mean) + levelDbOffset_;
    levelDb_ = detector_.active() ? ampToDb(level.peak) + levelDbOffset_ : std::max(meanDb, levelDb_ - 0.6);

    // What is about to be heard went in a few milliseconds ago, so there is time
    // to reach the new volume before a blast gets there.
    const double goal = std::min(held, limit_);
    const double most = 1 / scale_;
    for (size_t i = 0; i < samples; i += 2) {
        gain_ += (goal - gain_) * attack_;
        for (size_t c = 0; c < 2; ++c) {
            const double heard = line_[next_ + c] * gain_;
            line_[next_ + c] = stereo[i + c];
            stereo[i + c] = float(std::clamp(heard, -most, most));
        }
        next_ = (next_ + 2) % line_.size();
    }
    return possible;
}

}  // namespace ae
