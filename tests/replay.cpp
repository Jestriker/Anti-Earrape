// Developer tool: runs 16-bit mono 48 kHz WAV files through the real detector
// and prints when it would act. Usage: replay <voice|game|media> <peak dBFS> <drive> file.wav...
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "core/detector.h"
#include "core/levels.h"
#include "signals.h"

using namespace ae;

int main(int argc, char** argv) {
    if (argc < 5) return std::puts("usage: replay <voice|game|media> <peak dBFS> <drive> file.wav..."), 1;
    const double peak = dbToAmp(std::atof(argv[2])), drive = std::atof(argv[3]);
    for (int f = 4; f < argc; ++f) {
        std::ifstream in(argv[f], std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), {});
        const auto data = bytes.find("data");
        if (data == bytes.npos) { std::printf("%s: not a WAV file\n", argv[f]); continue; }
        sig::Signal s;
        for (size_t i = data + 8; i + 1 < bytes.size(); i += 2)
            s.push_back(int16_t(uint8_t(bytes[i]) | uint8_t(bytes[i + 1]) << 8) / 32768.f);
        s = sig::normalized(std::move(s), 1);
        if (drive > 1) for (float& x : s) x = float(std::tanh(drive * x));
        s = sig::normalized(std::move(s), peak);

        Detector d(makeTuning(resolve(parseMode(argv[1]), L""), Sensitivity::Balanced));
        d.setExactTrusted(true);
        LevelMeter m;
        m.configure(sig::kRate, 1);
        std::deque<BlockLevel> late;
        double loudest = -200, now = 0, down = 0;
        int ducks = 0;
        State last = State::Idle;
        std::vector<float> b(480);
        for (size_t at = 0; at + 480 <= s.size(); at += 480) {
            now += 10;
            for (size_t i = 0; i < 480; ++i) b[i] = float(s[at + i] * d.gain());
            const auto l = m.process(b.data(), 480);
            const double db = powerToDb(l.weighted) - ampToDb(d.gain());
            loudest = std::max(loudest, db);
            if (db >= d.threshold()) d.feedFast(now, db);
            late.push_back(l);
            if (late.size() > 4) { d.feedExact(now, powerToDb(late.front().weighted), powerToDb(late.front().mean), late.front().crestDb); late.pop_front(); }
            d.update(now);
            if (d.active()) down += 10;
            if (d.state() == State::Ducked && last != State::Ducked) { ++ducks; std::printf("  %6.2f s lowered (threshold %.1f dB, block %.1f dB)\n", now / 1000, d.threshold(), db); }
            last = d.state();
        }
        std::printf("%s: %.1f s, loudest block %.1f dB, normal %.1f dB, threshold %.1f dB, lowered %d times for %.2f s\n",
                    argv[f], now / 1000, loudest, d.baseline(), d.threshold(), ducks, down / 1000);
    }
}
