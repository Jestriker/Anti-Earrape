// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <cstddef>
#include <deque>
#include <vector>

#include "core/detector.h"
#include "core/levels.h"

namespace ae {

// Delay mode: an app's own sound goes in, and comes out a little later with the
// blasts already turned down. No clocks, no audio API.
//
// Whatever goes in, nothing louder than the app's stop comes out. That also
// holds if the app's volume is not what the caller thinks it is.
class LookAhead {
public:
    static constexpr double kAheadMs = 5;

    // Carries on with what `detector` knows about the app. The sound that goes
    // in is as loud as the user has the app, but like everywhere else it is
    // judged as if that `volume` was at 100 %. `calibrationDb` is for tests:
    // treat the signal as this much louder than it is.
    LookAhead(const Detector& detector, double rate, double calibrationDb = 0, double volume = 1);

    // One packet of interleaved stereo, replaced by what may be heard. False if
    // the packet cannot be the app's sound: that and what follows is silenced.
    bool process(double now, float* stereo, size_t frames);
    // Call when nothing arrives, so that a held app is let go in time.
    void idle(double now) { detector_.update(now); }

    Detector& detector() { return detector_; }
    double levelDb() const { return levelDb_; }  // for display, before any turning down

private:
    struct Late {
        double at, weighted, mean, crestDb;
    };
    Detector detector_;
    LevelMeter meter_;
    std::vector<float> line_;  // what is held back
    size_t next_ = 0;
    std::deque<Late> late_;
    double scale_, levelDbOffset_, attack_;
    double limit_ = 1;
    double gain_ = 1;
    double silentUntil_ = -1e9;
    double levelDb_ = kSilenceDb;
};

}  // namespace ae
