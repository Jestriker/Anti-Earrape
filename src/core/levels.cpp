// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "core/levels.h"

#include <algorithm>

namespace ae {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSliceSeconds = 0.0025;
constexpr double kOneDb = 1.2589254117941673;
constexpr double kThreeDb = 1.9952623149688795;
}  // namespace

double powerToDb(double power) {
    return power > 1e-20 ? 10 * std::log10(power) : kSilenceDb;
}
double ampToDb(double amplitude) {
    return amplitude > 1e-10 ? 20 * std::log10(amplitude) : kSilenceDb;
}
double dbToAmp(double db) { return std::pow(10.0, db / 20); }
double dbToPower(double db) { return std::pow(10.0, db / 10); }

// ITU-R BS.1770 K-weighting for any sample rate.
void LevelMeter::configure(double sampleRate, int channels) {
    channels_ = std::max(1, channels);
    sliceFrames_ = std::max<size_t>(1, size_t(sampleRate * kSliceSeconds));
    {
        const double k = std::tan(kPi * 1681.974450955533 / sampleRate), q = 0.7071752369554196;
        const double vh = std::pow(10.0, 3.999843853973347 / 20), vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1 + k / q + k * k;
        shelf_ = {(vh + vb * k / q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
                  2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
    }
    {
        const double k = std::tan(kPi * 38.13547087602444 / sampleRate), q = 0.5003270373238773;
        const double a0 = 1 + k / q + k * k;
        highpass_ = {1, -2, 1, 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
    }
    reset();
}

void LevelMeter::reset() { state_.fill({}); }

BlockLevel LevelMeter::process(const float* in, size_t frames) {
    BlockLevel out;
    if (!in || frames == 0) return out;

    // Split into slices so that the last 2.5, 5 and 10 ms can be told apart.
    const size_t slices = std::clamp<size_t>((frames + sliceFrames_ - 1) / sliceFrames_, 1, kMaxSlices);
    double weighted[kMaxSlices] = {}, raw[kMaxSlices] = {};
    double heard[kMaxChannels] = {};
    size_t count[kMaxSlices] = {};
    const int used = std::min(channels_, kMaxChannels);

    size_t at = 0;
    for (size_t s = 0; s < slices; ++s) {
        const size_t end = frames * (s + 1) / slices;
        count[s] = end - at;
        for (; at < end; ++at) {
            const float* frame = in + at * channels_;
            for (int c = 0; c < used; ++c) {
                double x = frame[c];
                if (!(std::fabs(x) < 1e6)) x = 0;  // also catches NaN
                out.peak = std::max(out.peak, float(std::fabs(x)));
                raw[s] += x * x;
                heard[c] += x * x;
                State& z = state_[c];
                const double y = shelf_.b0 * x + z.s1;
                z.s1 = shelf_.b1 * x - shelf_.a1 * y + z.s2;
                z.s2 = shelf_.b2 * x - shelf_.a2 * y;
                const double w = highpass_.b0 * y + z.h1;
                z.h1 = highpass_.b1 * y - highpass_.a1 * w + z.h2;
                z.h2 = highpass_.b2 * y - highpass_.a2 * w;
                weighted[s] += w * w;
            }
        }
    }

    // A stereo pair at full scale is 1.0, and so is a full set of speakers.
    // Quiet channels hardly add to the divisor, so they cannot hide a loud one.
    double sum = 0, loudest = 0;
    for (int c = 0; c < used; ++c) sum += heard[c], loudest = std::max(loudest, heard[c]);
    const double perChannel = channels_ < 2 ? 1 : loudest > 0 ? std::max(2.0, sum / loudest) : 2;
    double w = 0, r = 0;
    size_t n = 0;
    for (size_t back = 1; back <= slices; ++back) {
        const size_t s = slices - back;
        w += weighted[s];
        r += raw[s];
        n += count[s];
        const double norm = 1 / (perChannel * double(n));
        // A short tail must be a little louder to count, or every pitch pulse would.
        double penalty = 0;
        if (back == slices) penalty = 1;
        else if (back == 1) penalty = kThreeDb;
        else if (back == 2) penalty = kOneDb;
        if (penalty > 0) {
            out.weighted = std::max(out.weighted, w * norm / penalty);
            out.raw = std::max(out.raw, r * norm / penalty);
        }
        if (back == slices) out.mean = w * norm;
    }
    if (loudest > 0) out.crestDb = ampToDb(out.peak) - powerToDb(loudest / double(frames));
    return out;
}

MixWatch::Rise MixWatch::push(const BlockLevel& level) {
    double w = 0, r = 0;
    for (int i = 0; i < kHistory - kSkip; ++i) {
        const int k = (next_ + i) % kHistory;  // oldest first
        w = std::max(w, weighted_[k]);
        r = std::max(r, raw_[k]);
    }
    weighted_[next_] = level.weighted;
    raw_[next_] = level.raw;
    next_ = (next_ + 1) % kHistory;
    return {std::max(0.0, level.weighted - w), std::max(0.0, level.raw - r)};
}

void MixWatch::reset() {
    weighted_.fill(0);
    raw_.fill(0);
    next_ = 0;
}

}  // namespace ae
