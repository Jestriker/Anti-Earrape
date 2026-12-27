// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <array>
#include <cmath>
#include <cstddef>

namespace ae {

inline constexpr double kSilenceDb = -200.0;

// 10*log10 for powers, 20*log10 for amplitudes, both bounded at kSilenceDb.
double powerToDb(double power);
double ampToDb(double amplitude);
double dbToAmp(double db);
double dbToPower(double db);

// Loudness of one block of audio. Powers are normalised so that a full-scale
// square wave in every channel of a stereo stream is 1.0 (0 dB).
struct BlockLevel {
    double weighted = 0;  // K-weighted power, sensitive to an onset late in the block
    double mean = 0;      // K-weighted power averaged over the whole block
    double raw = 0;       // unweighted counterpart of `weighted`
    float peak = 0;       // largest absolute sample
    double crestDb = 12;  // how far the peak is above the average: talking 6 to 11, a squashed blast 1 to 5
};

// Measures blocks of interleaved float audio. Keeps filter state between blocks.
class LevelMeter {
public:
    static constexpr int kMaxChannels = 8;

    void configure(double sampleRate, int channels);
    BlockLevel process(const float* interleaved, size_t frames);
    void reset();

private:
    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    };
    struct State {
        double s1 = 0, s2 = 0, h1 = 0, h2 = 0;
    };
    static constexpr int kMaxSlices = 64;

    Biquad shelf_, highpass_;
    std::array<State, kMaxChannels> state_{};
    int channels_ = 2;
    size_t sliceFrames_ = 120;  // 2.5 ms
};

// Watches the finished mix of one output device and reports how much power the
// latest pass gained over the loudest of the recent background passes.
class MixWatch {
public:
    struct Rise {
        double weighted = 0;
        double raw = 0;
    };
    Rise push(const BlockLevel& level);
    void reset();

private:
    static constexpr int kHistory = 14;  // passes kept
    static constexpr int kSkip = 4;      // newest passes not counted as background
    std::array<double, kHistory> weighted_{};
    std::array<double, kHistory> raw_{};
    int next_ = 0;
};

}  // namespace ae
