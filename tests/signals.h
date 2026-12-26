#pragma once
// Synthetic audio for the tests. Mono, 48 kHz, full scale = 1.0.
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace sig {
struct Signal : std::vector<float> { using std::vector<float>::vector; };
inline constexpr int kRate = 48000;
inline constexpr double kPi = 3.14159265358979323846;
inline size_t ms(double v) { return size_t(v * kRate / 1000); }

inline Signal silence(double lengthMs) { return Signal(ms(lengthMs), 0.f); }
inline Signal sine(double hz, double amp, double lengthMs) {
    Signal s(ms(lengthMs));
    for (size_t i = 0; i < s.size(); ++i) s[i] = float(amp * std::sin(2 * kPi * hz * i / kRate));
    return s;
}
inline Signal square(double hz, double amp, double lengthMs) {
    Signal s = sine(hz, 1, lengthMs);
    for (float& x : s) x = float(x >= 0 ? amp : -amp);
    return s;
}
inline float peakOf(const Signal& s) { float p = 0; for (float x : s) p = std::max(p, std::fabs(x)); return p; }
inline Signal normalized(Signal s, double peak) { const float p = peakOf(s); if (p <= 0) return s; for (float& x : s) x = float(x * peak / p); return s; }

// Voiced speech: pulse train through three formants, syllables at about 4 Hz,
// varying loudness per word, and pauses.
inline Signal speech(double lengthMs, double peak, unsigned seed = 1) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(0, 1);
    Signal s(ms(lengthMs));
    struct Res { double a1, a2, g, y1 = 0, y2 = 0; } r[3];
    double phase = 0, f0 = 120, env = 0, target = 0, left = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (left <= 0) {
            const bool pause = u(rng) < 0.25;
            left = kRate * (pause ? 0.12 + 0.35 * u(rng) : 0.10 + 0.16 * u(rng));
            target = pause ? 0 : 0.25 + 0.75 * u(rng);
            f0 = 95 + 90 * u(rng);
            const double f[3] = {300 + 500 * u(rng), 900 + 1300 * u(rng), 2300 + 700 * u(rng)};
            const double bw[3] = {80, 110, 160};
            for (int k = 0; k < 3; ++k) {
                const double rr = std::exp(-kPi * bw[k] / kRate);
                r[k].a1 = 2 * rr * std::cos(2 * kPi * f[k] / kRate);
                r[k].a2 = -rr * rr;
                r[k].g = 1 - rr;
            }
        }
        left -= 1;
        env += (target - env) * 0.0012;
        phase += f0 / kRate;
        double x = 0.02 * (u(rng) - 0.5);
        if (phase >= 1) { phase -= 1; x += 1; }
        double y = 0;
        for (int k = 0; k < 3; ++k) {
            const double o = r[k].g * x + r[k].a1 * r[k].y1 + r[k].a2 * r[k].y2;
            r[k].y2 = r[k].y1; r[k].y1 = o; y += o * (k == 0 ? 1 : k == 1 ? 0.6 : 0.35);
        }
        s[i] = float(y * env);
    }
    return normalized(std::move(s), peak);
}

// Dense, heavily limited music: chords, bass and drums pushed into a limiter.
inline Signal loudMusic(double lengthMs, double drive, unsigned seed = 2) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(-1, 1);
    Signal s(ms(lengthMs));
    const double chord[4] = {220, 277.2, 329.6, 440};
    for (size_t i = 0; i < s.size(); ++i) {
        const double t = double(i) / kRate, beat = std::fmod(t, 0.5), hat = std::fmod(t, 0.25);
        double x = 0;
        for (double f : chord) x += 0.12 * (std::fmod(f * t, 1.0) * 2 - 1);
        x += 0.35 * std::sin(2 * kPi * 55 * t);
        x += 0.9 * std::exp(-beat * 18) * std::sin(2 * kPi * (50 + 90 * std::exp(-beat * 40)) * t);
        x += 0.25 * std::exp(-hat * 60) * u(rng);
        s[i] = float(0.98 * std::tanh(drive * x));
    }
    return s;
}

inline Signal gunshot(double peak, unsigned seed = 3) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(-1, 1);
    Signal s(ms(350));
    for (size_t i = 0; i < s.size(); ++i) {
        const double t = double(i) / kRate;
        s[i] = float(u(rng) * (std::exp(-t * 90) + 0.15 * std::exp(-t * 14)));
    }
    return normalized(std::move(s), peak);
}

// What people mean by "earrape": anything, amplified until it is a brick.
inline Signal blast(double lengthMs, double peak = 1.0, unsigned seed = 4) {
    Signal s = speech(lengthMs, 1.0, seed);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(-1, 1);
    for (size_t i = 0; i < s.size(); ++i) {
        const double t = double(i) / kRate;
        const double x = 40 * s[i] + 3 * std::sin(2 * kPi * 180 * t) + 0.5 * u(rng);
        s[i] = float(peak * std::clamp(x, -1.0, 1.0));
    }
    return s;
}
inline Signal& operator+=(Signal& a, const Signal& b) { a.insert(a.end(), b.begin(), b.end()); return a; }
inline Signal operator+(Signal a, const Signal& b) { a += b; return a; }
}  // namespace sig
