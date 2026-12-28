#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>

#include "app/logic.h"
#include "app/programs.h"
#include "app/startup.h"
#include "check.h"
#include "core/detector.h"
#include "core/journal.h"
#include "core/levels.h"
#include "core/lookahead.h"
#include "core/memory.h"
#include "core/policy.h"
#include "engine/journal_store.h"
#include "engine/settings.h"
#include "engine/win.h"
#include "signals.h"

using namespace ae;
using sig::Signal;

int main(int argc, char** argv) { return runTests(argc > 1 ? argv[1] : nullptr); }

// ---------------------------------------------------------------- levels
static BlockLevel lastBlock(const Signal& mono, int channels, size_t block = 480) {
    LevelMeter m;
    m.configure(sig::kRate, channels);
    std::vector<float> buf(block * channels);
    BlockLevel l;
    for (size_t at = 0; at + block <= mono.size(); at += block) {
        for (size_t i = 0; i < block; ++i)
            for (int c = 0; c < channels; ++c) buf[i * channels + c] = c < 2 ? mono[at + i] : 0.f;
        l = m.process(buf.data(), block);
    }
    return l;
}

TEST("levels: decibel helpers are bounded") {
    CHECK_NEAR(powerToDb(1), 0, 1e-9);
    CHECK_NEAR(ampToDb(0.5), -6.0206, 1e-3);
    CHECK(powerToDb(0) == kSilenceDb);
    CHECK(ampToDb(-1) == kSilenceDb);
    CHECK_NEAR(dbToAmp(-20), 0.1, 1e-9);
}
TEST("levels: full-scale 1 kHz sine is about -3 dB plus the K-weighting shelf") {
    const auto l = lastBlock(sig::sine(1000, 1, 500), 2);
    CHECK_NEAR(powerToDb(l.raw), -3.01, 0.6);
    CHECK_NEAR(powerToDb(l.mean), -3.01 + 0.7, 0.3);
    CHECK_NEAR(l.peak, 1.0, 0.01);
}
TEST("levels: full-scale square wave is 0 dB unweighted") {
    CHECK_NEAR(powerToDb(lastBlock(sig::square(500, 1, 500), 2).raw), 0, 0.05);
}
TEST("levels: deep bass counts less than midrange") {
    const auto bass = lastBlock(sig::sine(25, 1, 1000), 2, 1920);
    const auto mid = lastBlock(sig::sine(1000, 1, 1000), 2, 1920);
    CHECK(powerToDb(bass.mean) < powerToDb(mid.mean) - 4);
}
TEST("levels: mono, stereo and 7.1 give the same loudness for the same front signal") {
    const Signal s = sig::sine(1000, 0.5, 300);
    const double mono = powerToDb(lastBlock(s, 1).mean);
    CHECK_NEAR(powerToDb(lastBlock(s, 2).mean), mono, 0.01);
    CHECK_NEAR(powerToDb(lastBlock(s, 8).mean), mono, 0.01);
}
TEST("levels: sound on every speaker of a 5.1 or 7.1 device is never louder than its peak") {
    for (int channels : {2, 6, 8}) {
        LevelMeter m;
        m.configure(sig::kRate, channels);
        const Signal s = sig::square(500, 0.5, 500);
        std::vector<float> all(s.size() * channels);
        for (size_t i = 0; i < all.size(); ++i) all[i] = s[i / channels];
        BlockLevel l;
        for (size_t at = 0; at + 480 <= s.size(); at += 480) l = m.process(&all[at * channels], 480);
        CHECK_NEAR(powerToDb(l.raw), -6.02, 0.1);
    }
}
TEST("levels: faint sound on the other speakers does not hide a blast in front") {
    const auto front = [](double ambience) {
        LevelMeter m;
        m.configure(sig::kRate, 8);
        const Signal s = sig::sine(1000, 1, 300);
        std::vector<float> all(s.size() * 8);
        for (size_t i = 0; i < all.size(); ++i) all[i] = float(s[i / 8] * (i % 8 < 2 ? 1 : ambience));
        BlockLevel l;
        for (size_t at = 0; at + 480 <= s.size(); at += 480) l = m.process(&all[at * 8], 480);
        return powerToDb(l.weighted);
    };
    for (double ambience : {0.05, 0.09, 0.11, 0.2}) CHECK_NEAR(front(ambience), front(0), 0.6);
}
TEST("levels: a blast that starts 7 ms into a block is still seen as loud") {
    const auto l = lastBlock(sig::silence(500 + 7) + sig::square(1000, 1, 3), 2);
    CHECK(powerToDb(l.weighted) > -4.5);
    CHECK(powerToDb(l.weighted) > powerToDb(l.mean) + 1);
}
TEST("levels: silence, empty blocks and bad samples are harmless") {
    CHECK(powerToDb(lastBlock(sig::silence(100), 2).weighted) == kSilenceDb);
    LevelMeter m;
    m.configure(48000, 2);
    CHECK(m.process(nullptr, 0).weighted == 0);
    std::vector<float> bad(960, std::nanf(""));
    bad[3] = INFINITY;
    m.process(bad.data(), 480);
    std::vector<float> good(960, 0.f);
    CHECK(std::isfinite(m.process(good.data(), 480).weighted));
}
TEST("levels: unusually large blocks are measured in full") {
    CHECK_NEAR(powerToDb(lastBlock(sig::square(500, 1, 1000), 2, 24000).raw), 0, 0.05);
}
TEST("levels: the mix watch reports only what is new") {
    MixWatch w;
    BlockLevel game{0.1, 0.1, 0.1, 0.5f};
    for (int i = 0; i < 30; ++i) w.push(game);
    CHECK_NEAR(w.push(game).weighted, 0, 1e-9);
    BlockLevel both{0.9, 0.9, 0.9, 1.f};
    CHECK_NEAR(w.push(both).weighted, 0.8, 1e-9);
    CHECK_NEAR(w.push(both).weighted, 0.8, 1e-9);  // still new on the next passes
    for (int i = 0; i < 20; ++i) w.push(both);
    CHECK_NEAR(w.push(both).weighted, 0, 1e-9);  // background by now
}

// ---------------------------------------------------------------- policy
TEST("policy: a game is not mistaken for a program whose name it starts with") {
    for (auto game : {L"SIGNALIS.exe", L"Element TD.exe", L"ElementalWar.exe", L"ZenlessZoneZero.exe", L"Zen Pinball.exe", L"ArcRaiders.exe",
                      L"Operator.exe", L"BraveArms.exe", L"TeamsOfRacing.exe", L"ZoomRacer.exe", L"TidalWave.exe", L"Plexus.exe"})
        CHECK(classify(game) == Profile::Game);
}
TEST("policy: the usual programs are recognised under all their names") {
    for (auto voice : {L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"Vesktop.exe", L"ts3client_win64.exe", L"TeamSpeak.exe", L"mumble.exe",
                       L"Zoom.exe", L"ms-teams.exe", L"Teams.exe", L"Signal.exe", L"Element.exe", L"Skype.exe", L"WhatsApp.Root.exe", L"Telegram.exe"})
        CHECK(classify(voice) == Profile::Voice);
    for (auto media : {L"chrome.exe", L"msedge.exe", L"msedgewebview2.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"Arc.exe", L"zen.exe", L"Spotify.exe",
                       L"vlc.exe", L"mpc-hc64.exe", L"mpc-be64.exe", L"mpv.exe", L"foobar2000.exe", L"PotPlayerMini64.exe", L"TIDALPlayer.exe", L"obs64.exe"})
        CHECK(classify(media) == Profile::Media);
}
TEST("policy: programs are sorted into profiles") {
    CHECK(classify(L"Discord.exe") == Profile::Voice);
    CHECK(classify(L"C:\\Program Files\\TeamSpeak 3 Client\\ts3client_win64.exe") == Profile::Voice);
    CHECK(classify(L"TeamSpeak.exe") == Profile::Voice);
    CHECK(classify(L"mumble.exe") == Profile::Voice);
    CHECK(classify(L"chrome.exe") == Profile::Media);
    CHECK(classify(L"Spotify.exe") == Profile::Media);
    CHECK(classify(L"cs2.exe") == Profile::Game);
    CHECK(classify(L"") == Profile::Game);
}
TEST("policy: a chosen mode beats the automatic profile") {
    CHECK(resolve(Mode::Auto, L"discord.exe") == Profile::Voice);
    CHECK(resolve(Mode::Media, L"discord.exe") == Profile::Media);
}
TEST("policy: stricter settings react earlier for every profile") {
    for (auto p : {Profile::Voice, Profile::Game, Profile::Media}) {
        const auto r = makeTuning(p, Sensitivity::Relaxed), b = makeTuning(p, Sensitivity::Balanced), s = makeTuning(p, Sensitivity::Strict);
        CHECK(r.ceilDb > b.ceilDb && b.ceilDb > s.ceilDb);
        CHECK(r.floorDb > b.floorDb && b.floorDb > s.floorDb);
        CHECK(b.floorDb < b.ceilDb && s.floorDb < s.ceilDb && r.floorDb < r.ceilDb);
    }
}
TEST("policy: names survive a round trip and bad names fall back") {
    for (auto m : {Mode::Auto, Mode::Voice, Mode::Game, Mode::Media, Mode::Off}) CHECK(parseMode(modeName(m)) == m);
    for (auto s : {Sensitivity::Relaxed, Sensitivity::Balanced, Sensitivity::Strict}) CHECK(parseSensitivity(sensitivityName(s)) == s);
    CHECK(parseMode("nonsense") == Mode::Auto);
    CHECK(parseSensitivity("") == Sensitivity::Balanced);
}

Signal scaled(Signal s, double gain) {
    for (float& x : s) x = float(x * gain);
    return s;
}

// ---------------------------------------------------------------- detector simulation
// Models what the engine sees: 10 ms passes, the app's gain applied from the
// next pass on, the peak meter's 129 ms hold, and app samples 40 ms late.
struct Sim {
    Detector d;
    LevelMeter mixMeter, appMeter;
    MixWatch watch;
    std::deque<BlockLevel> late;
    std::deque<float> peaks, otherPeaks;
    double now = 0;
    bool exact = true, mix = true;
    float volume = 1;        // set by the user
    double heardMs = 0;      // time the app came out loud (above -14 dB)
    double heardEnergy = 0;
    double lowMs = 0;        // time it was not at full volume
    int ducks = 0, mutes = 0;
    State last = State::Idle;
    std::vector<std::pair<double, State>> changes;

    explicit Sim(Profile p, Sensitivity s = Sensitivity::Balanced) : d(makeTuning(p, s)) {
        mixMeter.configure(sig::kRate, 1);
        appMeter.configure(sig::kRate, 1);
        d.setExactTrusted(true);
    }
    // "hidden" is sound that is not in the mixer's list, such as a Windows chime.
    void play(const Signal& app, const Signal& other = {}, const Signal& hidden = {}) {
        constexpr size_t n = 480;
        float a[n], m[n];
        for (size_t at = 0; at + n <= app.size(); at += n) {
            now += 10;
            const float g = float(d.gain()) * volume;
            float peak = 0, otherPeak = 0;
            for (size_t i = 0; i < n; ++i) {
                a[i] = app[at + i] * g;
                m[i] = a[i] + (at + i < other.size() ? other[at + i] : 0.f);
                peak = std::max(peak, std::fabs(app[at + i]));
                otherPeak = std::max(otherPeak, std::fabs(m[i] - a[i]));
                if (at + i < hidden.size()) m[i] += hidden[at + i];
            }
            // Windows' peak meters hold a peak for 129 ms.
            const auto hold = [](std::deque<float>& last, float p) {
                last.push_back(p);
                if (last.size() > 13) last.pop_front();
                return *std::max_element(last.begin(), last.end());
            };
            const float held = hold(peaks, peak), otherHeld = hold(otherPeaks, otherPeak);
            const auto level = appMeter.process(a, n);
            if (powerToDb(level.mean) - ampToDb(volume) > -14) heardMs += 10;
            heardEnergy += level.mean;
            if (g < volume) lowMs += 10;
            if (mix) {
                const auto whole = mixMeter.process(m, n);
                const auto rise = watch.push(whole);
                const double db = powerToDb(rise.weighted) - ampToDb(g);
                if ((d.state() == State::Idle || d.state() == State::Releasing) && db >= d.threshold() &&
                    ampToDb(held) >= powerToDb(rise.raw) - ampToDb(g) - 1)
                    d.feedFast(now, db);
                const double soundDb = powerToDb(whole.weighted) - ampToDb(g);
                if (d.wantsOutput() && held * g > 2 * otherHeld && ampToDb(held * g) >= powerToDb(whole.raw) - 1 &&
                    (d.active() || soundDb >= d.threshold() - 10))
                    d.feedOutput(now, soundDb, powerToDb(whole.mean) - ampToDb(g));
            }
            late.push_back(level);
            if (late.size() > 4) {
                if (exact) d.feedExact(now, powerToDb(late.front().weighted), powerToDb(late.front().mean), late.front().crestDb);
                late.pop_front();
            }
            if (!exact) d.feedMeter(now, ampToDb(held));
            d.update(now);
            if (d.state() != last) {
                changes.push_back({now, d.state()});
                if (d.state() == State::Ducked) ++ducks;
                if (d.state() == State::Muted) ++mutes;
                last = d.state();
            }
        }
    }
};

TEST("detector: a voice blast is cut on the first pass") {
    Sim s(Profile::Voice);
    s.play(sig::speech(5000, 0.4));
    CHECK(s.ducks == 0);
    s.heardMs = 0;
    s.play(sig::blast(200));
    CHECK(s.ducks == 1);
    CHECK(s.heardMs <= 10);
}
TEST("detector: a long blast is ducked to 5 % and then muted") {
    Sim s(Profile::Voice);
    s.play(sig::speech(3000, 0.4));
    s.play(sig::blast(150));
    CHECK(s.d.state() == State::Ducked);
    CHECK_NEAR(s.d.gain(), 0.05, 1e-9);
    s.play(sig::blast(850));
    CHECK(s.d.state() == State::Muted);
    CHECK(s.d.gain() <= 0.00001);
    s.play(sig::blast(20000));
    CHECK(s.d.state() == State::Muted);  // for as long as it lasts
    CHECK(s.ducks == 1);
}
TEST("detector: the volume is back within half a second of the blast ending") {
    Sim s(Profile::Voice);
    s.play(sig::speech(3000, 0.4));
    s.play(sig::blast(2000));
    s.play(sig::speech(500, 0.4, 9));
    CHECK(s.d.state() == State::Idle);
    CHECK(s.d.gain() == 1.0);
}
TEST("detector: the volume comes back when the app goes silent or stops") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(1000) + sig::silence(500));
    CHECK(s.d.gain() == 1.0);
    Sim stopped(Profile::Voice);
    stopped.play(sig::speech(2000, 0.4) + sig::blast(1000));
    CHECK(stopped.d.active());
    for (int i = 0; i < 60; ++i) stopped.d.update(stopped.now += 10);  // no more data at all
    CHECK(stopped.d.gain() == 1.0);
}
TEST("detector: the release fades instead of jumping") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(1000));
    double prev = s.d.gain(), biggest = 0;
    int steps = 0;
    for (int i = 0; i < 60 && s.d.gain() < 1; ++i) {
        s.play(sig::silence(10));
        if (s.d.gain() != prev) { ++steps; biggest = std::max(biggest, s.d.gain() - prev); }
        CHECK(s.d.gain() >= prev);
        prev = s.d.gain();
    }
    CHECK(s.d.gain() == 1.0);
    CHECK(steps >= 8);
    CHECK(biggest < 0.4);
}
TEST("detector: a blast during the fade is cut again") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(600));
    for (int i = 0; i < 200 && (s.d.state() != State::Releasing || s.d.gain() < 0.3); ++i) s.play(sig::silence(10));
    CHECK(s.d.state() == State::Releasing);
    s.heardMs = 0;
    s.play(sig::blast(300));
    CHECK(s.d.state() == State::Ducked || s.d.state() == State::Muted);
    CHECK(s.heardMs <= 20);
}
TEST("detector: ten minutes of normal voice chat never triggers") {
    for (double peak : {0.1, 0.3, 0.5, 0.7}) {
        Sim s(Profile::Voice);
        for (unsigned i = 0; i < 10; ++i) s.play(sig::speech(15000, peak, 100 + i));
        CHECK(s.ducks == 0);
    }
}
TEST("detector: a louder person joining is not kept down") {
    Sim s(Profile::Voice);
    s.play(sig::speech(8000, 0.08));
    s.play(sig::speech(4000, 0.65, 7));
    int before = s.ducks;
    s.play(sig::speech(20000, 0.65, 8));
    CHECK(s.ducks == before);
    CHECK(s.d.gain() == 1.0);
}
TEST("detector: a tone far above the voices stays down, it is not somebody talking") {
    Sim s(Profile::Voice);
    s.play(sig::speech(5000, 0.08));
    s.lowMs = 0;
    s.play(sig::sine(700, 0.38, 6000));
    CHECK(s.lowMs > 5300);  // it takes a moment to be sure that this is no chime
}
TEST("detector: loud mastered music does not trigger the media profile") {
    Sim s(Profile::Media);
    s.play(sig::silence(500) + sig::loudMusic(30000, 1.2));
    CHECK(s.ducks == 0);
    CHECK_NEAR(s.d.gain(), 1.0, 1e-9);
}
TEST("detector: a distorted video blast is caught in the media profile") {
    Sim s(Profile::Media);
    s.play(sig::speech(4000, 0.5));
    s.heardMs = 0;
    s.play(sig::blast(3000));
    CHECK(s.mutes == 1);
    CHECK(s.heardMs <= 60);
}
TEST("detector: gunshots do not trigger the game profile") {
    Sim s(Profile::Game);
    Signal burst = sig::speech(1000, 0.2);
    for (unsigned i = 0; i < 20; ++i) burst += sig::gunshot(1.0, 50 + i);
    s.play(burst);
    CHECK(s.ducks == 0);
}
TEST("detector: a game shot under a loud voice does not touch the voice app for long") {
    Sim s(Profile::Voice);
    const Signal voice = sig::speech(12000, 0.7, 21);
    Signal game = sig::silence(3000);
    for (unsigned i = 0; i < 20; ++i) game += sig::gunshot(0.9, 70 + i) + sig::silence(60);
    s.play(voice, game);
    CHECK(s.mutes == 0);
    double lowered = 0, from = 0;
    for (auto& [t, st] : s.changes) { if (st == State::Ducked) from = t; if (st == State::Idle) lowered += t - from; }
    CHECK(lowered < 400);
}
TEST("detector: a false alarm is taken back quickly and is not reported") {
    Detector d(makeTuning(Profile::Voice, Sensitivity::Balanced));
    d.setExactTrusted(true);
    double now = 1000;
    d.feedFast(now, -2);
    d.update(now);
    CHECK(d.state() == State::Ducked);
    while (now < 1180) {
        now += 10;
        const double db = now <= 1040 ? -40 : -40 + ampToDb(d.gain());  // ordinary speech, 40 ms late
        d.feedExact(now, db, db);
        d.update(now);
    }
    CHECK(d.gain() == 1.0);
    CHECK(!d.takeCatch());
    d.feedFast(now + 10, -2);  // the fast path is benched for a while
    CHECK(d.state() == State::Idle);
}
TEST("detector: spamming blasts keeps the app down instead of fluttering") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4));
    for (unsigned i = 0; i < 12; ++i) s.play(sig::blast(200, 1, i) + sig::silence(350));
    CHECK(s.ducks <= 4);
    s.play(sig::silence(2000));
    CHECK(s.d.gain() == 1.0);
}
TEST("detector: a blast hidden by loud game audio is still caught from the app's own samples") {
    Sim s(Profile::Voice);
    s.mix = false;
    s.play(sig::speech(3000, 0.4));
    s.heardMs = 0;
    s.play(sig::blast(1000));
    CHECK(s.mutes == 1);
    CHECK(s.heardMs <= 60);
}
TEST("detector: works from the peak meter alone") {
    Sim s(Profile::Voice);
    s.exact = false;
    s.d.setExactTrusted(false);
    s.play(sig::speech(4000, 0.4));
    CHECK(s.ducks == 0);
    s.heardMs = 0;
    s.play(sig::blast(1000));
    CHECK(s.mutes == 1);
    CHECK(s.heardMs <= 10);
    s.play(sig::speech(700, 0.4, 5));
    CHECK(s.d.gain() == 1.0);
}
TEST("detector: meter alone can never hold an app down forever") {
    Detector d(makeTuning(Profile::Voice, Sensitivity::Balanced));
    double now = 0;
    d.feedFast(now, 0);
    d.update(now);
    CHECK(d.active());
    bool released = false;
    while (now < 6000 && !released) { now += 10; d.feedMeter(now, 0); d.update(now); released = d.gain() == 1.0; }
    CHECK(released);
}
TEST("detector: the user's own volume change wins at once") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(500));
    s.d.yield(s.now);
    CHECK(s.d.gain() == 1.0);
    CHECK(s.d.state() == State::Idle);
    s.d.feedFast(s.now + 100, 0);
    CHECK(s.d.state() == State::Idle);
}
TEST("detector: release gives the volume back immediately") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(500));
    s.d.release(s.now);
    CHECK(s.d.gain() == 1.0);
    CHECK(!s.d.active());
}
TEST("detector: a finished catch is reported once with its length") {
    Sim s(Profile::Voice);
    s.play(sig::speech(2000, 0.4) + sig::blast(1000) + sig::silence(600));
    const auto c = s.d.takeCatch();
    CHECK(c.has_value());
    if (c) {
        CHECK(c->muted);
        CHECK(c->durationMs > 900 && c->durationMs < 1500);
        CHECK(c->levelDb > -6);
    }
    CHECK(!s.d.takeCatch());
}
TEST("detector: strict reacts to a level that relaxed lets through") {
    Sim strict(Profile::Voice, Sensitivity::Strict), relaxed(Profile::Voice, Sensitivity::Relaxed);
    const Signal s = sig::speech(3000, 0.4) + sig::sine(900, 0.55, 400);
    strict.play(s);
    relaxed.play(s);
    CHECK(strict.ducks == 1);
    CHECK(relaxed.ducks == 0);
}

TEST("detector: a voice blast that starts midway through a pass is cut on that pass") {
    for (double into : {1.0, 3.0, 5.0, 6.5}) {
        Sim s(Profile::Voice);
        s.play(sig::speech(4000, 0.4));
        s.play(sig::silence(into) + sig::blast(200 - into));
        CHECK(s.ducks == 1);
        CHECK(s.changes.size() >= 1 && s.changes[0].first <= 4010);
    }
}
TEST("detector: someone talking loudly is not turned down") {
    for (double peak : {0.9, 1.0}) {
        Sim s(Profile::Voice);
        for (unsigned i = 0; i < 4; ++i) s.play(sig::speech(15000, peak, 200 + i));
        CHECK(s.ducks == 0);
    }
}
TEST("detector: a soft ping in a silent call is left alone") {
    Sim s(Profile::Voice);
    Signal ping = sig::sine(1000, 0.5, 600);
    for (size_t i = 0; i < ping.size(); ++i) ping[i] *= float(std::exp(-double(i) / sig::kRate / 0.15));
    s.play(sig::silence(3000));
    for (int i = 0; i < 4; ++i) s.play(ping + sig::silence(2000));
    CHECK(s.ducks == 0);
}
TEST("detector: a music bot in a voice app is accepted after a moment") {
    Sim s(Profile::Voice);
    // Music looks like a blast. What gives it away is that it goes on.
    s.play(sig::speech(4000, 0.4) + scaled(sig::loudMusic(30000, 1.0), 0.8));
    s.lowMs = 0;
    s.play(scaled(sig::loudMusic(60000, 1.0), 0.8));
    CHECK(s.lowMs < 1500);
}
TEST("detector: a blast after loud music is silenced, not pumped") {
    for (Profile p : {Profile::Voice, Profile::Game, Profile::Media}) {
        Sim s(p);
        s.play(sig::speech(4000, 0.4) + scaled(sig::loudMusic(20000, 1.2), p == Profile::Voice ? 0.7 : 1.0));
        s.play(sig::silence(2000));
        s.ducks = s.mutes = 0;
        s.heardMs = 0;
        s.play(sig::blast(3000));
        CHECK(s.ducks == 1);
        CHECK(s.mutes == 1);
        CHECK(s.heardMs <= 60);
    }
}
TEST("detector: a painful tone stays down for as long as it lasts") {
    for (Profile p : {Profile::Voice, Profile::Game, Profile::Media}) {
        Sim s(p);
        s.play(sig::speech(4000, 0.4));
        s.heardMs = 0;
        s.play(sig::sine(1000, 0.9, 4000));
        CHECK(s.heardMs <= 130);
    }
}
TEST("detector: stuttering bursts are caught in every profile") {
    for (Profile p : {Profile::Voice, Profile::Game, Profile::Media}) {
        Sim s(p);
        Signal bursts = sig::speech(4000, 0.4);
        for (int i = 0; i < 75; ++i) bursts += sig::square(1000, 1, 10) + sig::silence(30);
        s.play(bursts);
        CHECK(s.mutes >= 1);
    }
}
TEST("detector: a full blast is cut within 30 ms in games and players") {
    for (Profile p : {Profile::Game, Profile::Media}) {
        Sim s(p);
        s.play(sig::speech(4000, 0.4));
        s.heardMs = 0;
        s.play(sig::blast(1000));
        CHECK(s.heardMs <= 30);
        CHECK(s.mutes == 1);
    }
}
TEST("detector: automatic fire does not trigger the game profile") {
    Sim s(Profile::Game);
    Signal fire(sig::ms(4500));
    for (int i = 0; i < 60; ++i) {
        const Signal shot = sig::gunshot(0.9, 90 + unsigned(i));
        const size_t at = sig::ms(66 * i);
        for (size_t k = 0; k < shot.size() && at + k < fire.size(); ++k) fire[at + k] = std::clamp(fire[at + k] + shot[k], -1.f, 1.f);
    }
    s.play(sig::speech(4000, 0.4) + fire);
    CHECK(s.ducks == 0);
}
TEST("detector: with the meter alone, loud but bearable sound is let through after a trial") {
    Sim s(Profile::Voice);
    s.exact = false;
    s.d.setExactTrusted(false);
    s.play(sig::speech(2000, 0.4) + scaled(sig::loudMusic(20000, 1.0), 0.8));
    s.lowMs = 0;
    s.play(scaled(sig::loudMusic(30000, 1.0), 0.8));
    CHECK(s.lowMs < 5000);
    Sim blast(Profile::Voice);
    blast.exact = false;
    blast.d.setExactTrusted(false);
    blast.play(sig::speech(2000, 0.4));
    blast.heardMs = 0;
    blast.play(sig::blast(30000));
    CHECK(blast.heardMs < 200);  // but a real one is only ever tested, not let through
}
TEST("detector: without the app's own samples, full-level music is accepted and a blast in it still caught") {
    Sim s(Profile::Voice);
    s.exact = false;
    s.d.setExactTrusted(false);
    s.play(sig::speech(2000, 0.4) + sig::loudMusic(15000, 1.0));
    s.lowMs = 0;
    s.play(sig::loudMusic(60000, 1.0));
    CHECK(s.lowMs < 3000);
    s.play(sig::silence(200));
    s.heardMs = 0;
    for (double peak : {1.0, 0.8}) {
        const int before = s.ducks;
        s.play(sig::blast(1500, peak));
        CHECK(s.ducks > before);
        s.play(sig::silence(6000));
    }
    CHECK(s.heardMs <= 120);
}
TEST("detector: without the app's own samples, a blast that goes on is only ever tested, at any loudness") {
    using enum Sensitivity;
    const struct { Profile profile; Sensitivity sensitivity; double peak; } cases[] = {
        {Profile::Voice, Balanced, 0.65}, {Profile::Voice, Balanced, 0.6}, {Profile::Voice, Relaxed, 0.8},
        {Profile::Voice, Strict, 0.45},   {Profile::Game, Balanced, 0.75}, {Profile::Media, Strict, 0.55},
        {Profile::Game, Relaxed, 1.0},    {Profile::Voice, Balanced, 1.0}, {Profile::Media, Balanced, 1.0}};
    for (const auto& c : cases) {
        Sim s(c.profile, c.sensitivity);
        s.exact = false;
        s.d.setExactTrusted(false);
        s.play(sig::speech(4000, 0.4));
        s.heardMs = 0;
        s.play(sig::blast(25000, c.peak));
        CHECK(s.ducks > 0);
        CHECK(s.heardMs <= 100);
    }
}
TEST("detector: without the app's own samples, music does not open the door for a pulsed blast") {
    for (const auto& [on, off] : {std::pair{10, 10}, {20, 20}, {30, 10}, {20, 10}, {10, 5}, {40, 10}, {60, 40}}) {
        for (int hits : {0, 6}) {
            Sim s(Profile::Voice);
            s.exact = false;
            s.d.setExactTrusted(false);
            s.play(sig::speech(2000, 0.4) + sig::loudMusic(30000, 1.0));
            // Somebody may also try to wear the detector down with single loud hits first.
            for (int i = 0; i < hits; ++i) s.play(sig::blast(30) + sig::silence(700));
            s.play(sig::speech(3000, 0.4));
            Signal pulses = sig::blast(8000);
            for (size_t i = 0; i < pulses.size(); ++i)
                if (i % sig::ms(on + off) >= sig::ms(on)) pulses[i] = 0;
            const int before = s.mutes;
            s.heardMs = 0;
            s.play(pulses);
            CHECK(s.mutes > before);
            CHECK(s.heardMs <= 250);
        }
    }
}
TEST("detector: without the app's own samples, quieter blasts after very loud music are still cut at once") {
    for (double peak : {0.65, 0.7, 0.75, 0.8, 1.0}) {
        Sim s(Profile::Voice);
        s.exact = false;
        s.d.setExactTrusted(false);
        s.play(sig::speech(2000, 0.4) + sig::loudMusic(12000, 1.6) + sig::speech(3000, 0.4, 5));
        s.heardMs = 0;
        s.play(sig::blast(3000, peak));
        CHECK(s.heardMs <= 60);
    }
}
TEST("detector: without the app's own samples, a blast with gaps after gunshots is not taken for more shots") {
    for (const auto& [on, off] : {std::pair{60, 40}, {100, 100}}) {
        Sim s(Profile::Game, Sensitivity::Relaxed);
        s.exact = false;
        s.d.setExactTrusted(false);
        s.play(sig::speech(2000, 0.4));
        for (int i = 0; i < 12; ++i) s.play(sig::gunshot(1.0) + sig::silence(300));
        s.play(sig::speech(3000, 0.4, 5));
        Signal gaps = sig::blast(3000);
        for (size_t i = 0; i < gaps.size(); ++i)
            if (i % sig::ms(on + off) >= sig::ms(on)) gaps[i] = 0;
        s.heardMs = 0;
        s.play(gaps);
        CHECK(s.heardMs <= 120);
    }
}
TEST("detector: a Windows chime is not blamed on a quiet app") {
    for (double chime : {0.2, 0.3, 0.6}) {
        Sim s(Profile::Voice);
        s.exact = false;
        s.d.setExactTrusted(false);
        s.volume = 0.1f;
        s.play(sig::speech(2000, 0.4) + sig::loudMusic(12000, 1.0) + sig::speech(3000, 0.4, 5));
        CHECK(s.d.wantsOutput());  // it was loud in hits a moment ago
        const int before = s.ducks;
        s.play(sig::speech(1400, 0.4, 6), {}, sig::sine(1000, chime, 400));
        CHECK(s.ducks == before);
    }
}
TEST("detector: with nothing but the meter, tests let next to nothing of a blast through") {
    for (Profile p : {Profile::Voice, Profile::Game, Profile::Media}) {
        Sim s(p);
        s.exact = s.mix = false;
        s.d.setExactTrusted(false);
        s.d.setMeterOnly(true);
        s.play(sig::speech(4000, 0.4));
        s.heardMs = 0;
        for (int i = 0; i < 40; ++i) s.play(sig::blast(1000));
        CHECK(s.ducks > 0);
        CHECK(s.heardMs <= 100);
    }
}
TEST("detector: false alarms far apart do not add up") {
    Detector d(makeTuning(Profile::Voice, Sensitivity::Balanced));
    d.setExactTrusted(true);
    double now = 1000;
    for (int i = 0; i < 8; ++i) {
        now += 3600'000;
        d.feedFast(now, 0);
        CHECK(d.state() == State::Ducked);
        for (int k = 0; k < 300; ++k) {
            now += 10;
            d.feedExact(now, -60, -60);
            d.update(now);
        }
        d.feedFast(now, 0);  // three seconds later it listens again
        CHECK(d.state() == State::Ducked);
        d.release(now);
    }
}

// ---------------------------------------------------------------- learning
// How much of `sound` came through at full volume, in ms.
static double through(Sim& s, const Signal& sound) {
    const double before = s.lowMs;
    s.play(sound);
    return double(sound.size()) * 1000 / sig::kRate - (s.lowMs - before);
}
static Sim call(double peak, double lengthMs = 40000, Sensitivity sensitivity = Sensitivity::Balanced) {
    Sim s(Profile::Voice, sensitivity);
    s.play(sig::speech(lengthMs, peak, 21));
    return s;
}

TEST("learns: every blast in a row is stopped, not just the first") {
    for (double talk : {0.05, 0.1, 0.2, 0.4}) {
        for (double louder : {4.0, 6.0, 10.0}) {
            if (talk * louder > 2.5) continue;
            Sim s = call(talk);
            for (unsigned i = 0; i < 10; ++i) {
                CHECK(through(s, sig::blast(3000, std::min(1.0, talk * louder), 30 + i)) <= 300);
                s.play(sig::speech(4000, talk, 60 + i));
                CHECK(s.d.gain() == 1.0);
            }
        }
    }
}
TEST("learns: nor do quick blasts with hardly a pause wear it down") {
    Sim s = call(0.1);
    for (unsigned i = 0; i < 40; ++i) {
        const double heard = through(s, sig::blast(700, 0.5, 30 + i));
        CHECK(heard <= (i ? 260 : 300));
        s.play(sig::silence(1300));
    }
}
TEST("learns: a blast never becomes normal") {
    Sim s = call(0.1);
    const double before = s.d.baseline();
    for (unsigned i = 0; i < 20; ++i) s.play(sig::blast(4000, 0.4, 30 + i) + sig::speech(5000, 0.1, 60 + i));
    CHECK_NEAR(s.d.baseline(), before, 1.5);
}
TEST("learns: a blast that breaks a long silence is not taken for music") {
    for (double pause : {5e3, 13e3, 130e3, 3600e3}) {
        Sim s = call(0.06);
        const double before = s.d.threshold();
        s.now += pause;  // nothing is measured while an app is silent
        CHECK(through(s, sig::blast(6000, 0.3)) <= 300);
        CHECK_NEAR(s.d.threshold(), before, 0.5);
    }
    Sim fresh(Profile::Voice);  // the clock counts from when Windows started
    fresh.now = 3600e3;
    fresh.d.setMemory(call(0.06).d.memory());
    CHECK(through(fresh, sig::blast(6000, 0.3)) <= 300);
}
TEST("learns: the better it knows an app, the earlier it steps in") {
    Sim fresh(Profile::Voice), known = call(0.06);
    const Signal blast = sig::blast(2000, 0.17);  // about -18 dB
    fresh.play(sig::speech(300, 0.06));
    CHECK(through(fresh, blast) > 1900);
    CHECK(through(known, blast) <= 300);
}
TEST("learns: what it knows survives a restart") {
    Sim before = call(0.06), after(Profile::Voice);
    const auto kept = parseMemories(serializeMemories({{L"discord.exe", before.d.memory()}}));
    after.d.setMemory(kept.at(L"discord.exe"));
    CHECK_NEAR(after.d.threshold(), before.d.threshold(), 0.3);
    CHECK(through(after, sig::blast(2000, 0.17)) <= 300);
}
TEST("learns: hours of talking at any volume are left alone") {
    for (double peak : {0.03, 0.06, 0.12, 0.25, 0.5}) {
        Sim s = call(peak, 1000);
        for (unsigned i = 0; i < 12; ++i) s.play(sig::speech(15000, peak * (i % 3 ? 1 : 0.6), 300 + i));
        CHECK(s.ducks == 0);
    }
}
TEST("learns: a ping while people talk is left alone") {
    for (double peak : {0.1, 0.2}) {
        Sim s = call(peak);
        Signal ping = sig::sine(1000, peak * 1.3, 600);
        for (size_t i = 0; i < ping.size(); ++i) ping[i] *= float(std::exp(-double(i) / sig::kRate / 0.15));
        for (unsigned i = 0; i < 6; ++i) s.play(ping + sig::speech(3000, peak, 80 + i));
        CHECK(s.ducks == 0);
    }
}
TEST("learns: shouting and laughing now and then is left alone") {
    for (double peak : {0.03, 0.06, 0.12}) {
        for (double louder : {2.0, 3.0, 4.0}) {  // up to 12 dB
            Sim s = call(peak);
            for (unsigned i = 0; i < 12; ++i)
                s.play(sig::speech(300 + 70 * i, peak * louder, 500 + i) + sig::speech(4000, peak, 80 + i));
            CHECK(s.ducks == 0);
        }
    }
}
TEST("learns: the sounds a voice app makes itself are left alone, also in a quiet call") {
    const auto chime = [](double hz, double peak) {
        Signal s = sig::sine(hz, peak, 500);
        for (size_t i = 0; i < s.size(); ++i) s[i] *= float(std::exp(-double(i) / sig::kRate / 0.12));
        return s;
    };
    for (double peak : {0.03, 0.06, 0.12}) {
        const double loud = std::min(peak * 2.5, 0.25);  // of a tone that is already far louder than a voice
        Sim s = call(peak);
        for (unsigned i = 0; i < 8; ++i)
            s.play(chime(520, loud) + sig::speech(2500, peak, 80 + i) + chime(660, loud) + chime(880, loud) + sig::speech(2500, peak, 90 + i));
        CHECK(s.ducks == 0);
    }
}
TEST("learns: a blast is still a blast, at once if it is far louder and after a moment if it is squashed") {
    for (double peak : {0.03, 0.06, 0.12}) {
        const double normal = call(peak).d.baseline();
        // Its level is its peak. In a very quiet call the floor comes first.
        const auto over = [&](double db) { return sig::blast(3000, dbToAmp(std::max(normal + db, -19.5))); };
        Sim huge = call(peak), squashed = call(peak);
        CHECK(through(huge, over(20)) <= 60);
        CHECK(through(squashed, over(12.5)) <= 700);
    }
}
TEST("learns: somebody much louder than the others is let through after a few seconds, for good") {
    for (double louder : {3.0, 5.0}) {
        Sim s = call(0.08);
        s.play(sig::speech(20000, 0.08 * louder, 90));
        s.lowMs = 0;
        for (unsigned i = 0; i < 6; ++i) s.play(sig::speech(10000, 0.08 * louder, 91 + i) + sig::speech(4000, 0.08, 99 + i));
        CHECK(s.lowMs == 0);
    }
}
TEST("learns: a music bot is let through within half a minute, a blast over it is not") {
    Sim s = call(0.12);
    const double level = 0.35;
    s.play(scaled(sig::loudMusic(35000, 1.0), level));
    s.lowMs = 0;
    for (unsigned i = 0; i < 3; ++i) s.play(scaled(sig::loudMusic(20000, 1.0, 5 + i), level));
    CHECK(s.lowMs == 0);
    CHECK(through(s, sig::blast(3000, 1.0)) <= 300);
}
TEST("learns: told about a miss, it stops the next one like it") {
    for (double level : {0.065, 0.075}) {
        Sim s = call(0.1);
        const Signal blast = sig::blast(2000, level);
        CHECK(through(s, blast) > 1900);
        s.play(sig::speech(3000, 0.1, 40));
        CHECK(s.d.letThrough(s.now).has_value());
        s.d.teach(s.now, Answer::Missed);
        CHECK(through(s, blast) <= 400);
        s.play(sig::speech(30000, 0.1, 41));
        CHECK(s.d.gain() == 1.0);
        CHECK(!s.d.letThrough(s.now + 61000).has_value());
    }
}
TEST("learns: told about a short burst once, it stops the next one") {
    Sim s = call(0.1);
    const Signal burst = sig::blast(550, dbToAmp(s.d.baseline() + 11));  // squashed, but no louder than a shout
    CHECK(through(s, burst) == 550);
    s.play(sig::speech(3000, 0.1, 40));
    s.d.teach(s.now, Answer::Missed);
    CHECK(through(s, burst) <= 400);
}
TEST("learns: told about a false alarm, it lets go at once and leaves the next one alone") {
    Sim s = call(0.1);
    const Signal tone = sig::sine(700, 0.3, 1500);
    CHECK(through(s, tone) <= 300);
    s.d.teach(s.now, Answer::Wrong);
    CHECK(s.d.gain() == 1.0);
    s.play(sig::speech(3000, 0.1, 42));
    CHECK(through(s, tone) == 1500);
    CHECK(through(s, sig::blast(3000, 1.0)) <= 60);  // a real one is still one
}
TEST("learns: a false alarm at full volume can be corrected too, but a brick never gets through") {
    Sim s = call(0.4);
    for (int i = 0; i < 6; ++i) {
        s.play(sig::sine(900, 0.8, 1500));
        s.d.teach(s.now, Answer::Wrong);
        s.play(sig::speech(2000, 0.4, 43));
    }
    CHECK(through(s, sig::sine(900, 0.8, 1500)) == 1500);
    CHECK(through(s, sig::blast(3000, 1.0)) <= 60);
}
TEST("learns: answers are limited, and a guess counts for less") {
    Sim s = call(0.1), guess = call(0.1);
    const double before = s.d.threshold();
    for (int i = 0; i < 20; ++i) s.d.teach(s.now, Answer::Missed);
    CHECK(s.d.threshold() >= before - 7);
    s.play(sig::speech(60000, 0.1, 44));
    CHECK(s.ducks <= 3);  // even then, people can still talk
    guess.d.teach(guess.now, Answer::Missed, false);
    CHECK(guess.d.threshold() == before);  // nothing was loud, so nothing was missed
    guess.play(sig::blast(1000, 0.07));
    guess.d.teach(guess.now, Answer::Missed, false);
    CHECK_NEAR(guess.d.memory().biasDb, -1, 1e-9);
    CHECK(guess.d.threshold() < before);
    for (int i = 0; i < 20; ++i) {
        guess.play(sig::speech(3000, 0.1, 45) + sig::blast(1000, 0.065));
        guess.d.teach(guess.now, Answer::Missed, false);
    }
    CHECK(guess.d.memory().biasDb >= -3);
}
TEST("learns: a miss in a game is learned too") {
    Sim s(Profile::Game);
    s.play(sig::speech(5000, 0.05));
    const Signal blast = sig::blast(2000, 0.35);
    CHECK(through(s, blast) > 1900);
    s.d.teach(s.now, Answer::Missed);
    s.play(sig::speech(5000, 0.05));
    CHECK(through(s, blast) <= 300);
}
TEST("learns: answers about games and players have the limits they always had") {
    for (Profile profile : {Profile::Game, Profile::Media}) {
        Sim s(profile);
        s.play(sig::speech(5000, 0.05));
        for (unsigned i = 0; i < 8; ++i) {
            s.play(sig::blast(1000, 0.3, 30 + i) + sig::speech(2000, 0.05, 40 + i));
            s.d.teach(s.now, Answer::Missed);
        }
        CHECK(s.d.memory().biasDb >= -6);
    }
}
TEST("learns: players and games are judged as before, whatever is stored") {
    Sim plain(Profile::Media), stored(Profile::Media);
    Memory m;
    for (int i = 0; i < 1000; ++i) m.hear(-40, 100);
    stored.d.setMemory(m);
    const Signal sound = sig::speech(5000, 0.3) + scaled(sig::loudMusic(5000, 1.4), 0.9) + sig::blast(500);
    plain.play(sound);
    stored.play(sound);
    CHECK(plain.changes == stored.changes);
}

TEST("memory: knows the level of the loud moments, and doubts it at first") {
    Memory m;
    CHECK(m.normalDb(-20) == -20);
    CHECK(m.sure() == 0);
    for (int i = 0; i < 100; ++i) m.hear(i % 10 ? -45 : -30, 10);
    CHECK(m.normalDb(-20) < -20 && m.normalDb(-20) > -25);
    for (int i = 0; i < 20000; ++i) m.hear(i % 5 ? -45 : -30, 10);
    CHECK_NEAR(m.normalDb(-20), -30, 1);
    CHECK(m.sure() > 0.9);
}
TEST("memory: older sound counts less and less") {
    Memory m;
    for (int i = 0; i < 100000; ++i) m.hear(-20, 10);
    CHECK(m.heardMs() <= 304000);
    for (int i = 0; i < 100000; ++i) m.hear(-40, 10);
    CHECK_NEAR(m.normalDb(-20), -40, 1.5);
}
TEST("memory: an accepted level is normal at once and fades if it does not come back") {
    Memory m;
    for (int i = 0; i < 6000; ++i) m.hear(-35, 10);
    m.accept(-22);
    CHECK_NEAR(m.normalDb(-20), -22, 2);
    for (int i = 0; i < 6000; ++i) m.hear(-35, 10);
    CHECK(m.normalDb(-20) < -30);
    m.accept(-50);  // quieter than normal changes nothing
    CHECK(m.normalDb(-20) < -30);
}
TEST("memory: a new process goes by what is known about its program only if it sounds like it") {
    const auto heard = [](double levelDb, double ms) {
        Memory m;
        for (double t = 0; t < ms; t += 10) m.hear(int(t / 10) % 5 ? levelDb - 12 : levelDb, 10);
        return m;
    };
    const Memory call = heard(-27, 60000);
    CHECK(heard(-27, 6000).resembles(call));
    CHECK(heard(-30, 6000).resembles(call) && heard(-24, 6000).resembles(call));
    CHECK(!heard(-27, 2000).resembles(call));  // too little to tell
    CHECK(!heard(-36, 60000).resembles(call));  // its notifications
    CHECK(!heard(-15, 6000).resembles(call));   // a video
    CHECK(!heard(-27, 6000).resembles(Memory{}));
}
TEST("memory: nonsense is ignored") {
    Memory m;
    m.hear(std::nan(""), 10);
    m.hear(-200, 10);
    m.hear(-20, -5);
    CHECK(m.heardMs() == 0);
    m.hear(40, 10);
    CHECK(m.heardMs() == 10);
    CHECK(m.normalDb(-20) <= 1);
}
TEST("memory: the file survives a round trip") {
    Memory a, b;
    for (int i = 0; i < 3000; ++i) a.hear(-60 + i % 50, 10);
    a.biasDb = -4.5, a.crestDb = 1.25;
    b.biasDb = 2;
    const std::map<std::wstring, Memory> all{{L"discord.exe", a}, {L"my game 100%.exe", b}, {L"\u043c\u0443\u0437\u044b\u043a\u0430.exe", b}};
    const auto back = parseMemories(serializeMemories(all));
    CHECK(back.size() == 3);
    CHECK_NEAR(back.at(L"discord.exe").normalDb(-20), a.normalDb(-20), 0.01);
    CHECK_NEAR(back.at(L"discord.exe").heardMs(), a.heardMs(), 1);
    CHECK(back.at(L"discord.exe").biasDb == -4.5 && back.at(L"discord.exe").crestDb == 1.25);
    CHECK(back.at(L"my game 100%.exe") == b);
    CHECK(back.at(L"\u043c\u0443\u0437\u044b\u043a\u0430.exe") == b);
    CHECK(serializeMemories(back) == serializeMemories(parseMemories(serializeMemories(back))));
}
TEST("memory: programs nothing is known about are not written down") {
    CHECK(parseMemories(serializeMemories({{L"game.exe", {}}, {L"", {}}})).empty());
}
TEST("memory: what was said about the stops of version 1.2.0 does not count for the new ones") {
    Memory m;
    m.hear(-30, 5000);
    m.biasDb = -4, m.crestDb = 1;
    std::string old = serializeMemories({{L"discord.exe", m}});
    CHECK(old.starts_with("anti-earrape-learned 2\n"));
    old.replace(0, old.find('\n'), "anti-earrape-learned 1");
    const auto back = parseMemories(old);
    CHECK(back.size() == 1 && back.at(L"discord.exe").heardMs() == 5000);
    CHECK(back.at(L"discord.exe").biasDb == 0 && back.at(L"discord.exe").crestDb == 0);
}
TEST("memory: damaged lines are skipped, the rest is kept") {
    Memory m;
    m.hear(-30, 5000);
    const std::string good = serializeMemories({{L"discord.exe", m}});
    CHECK(parseMemories("").empty());
    CHECK(parseMemories("something else\n" + good).empty());
    for (std::string bad : {"half.exe 1.0\n", "x.exe nan nan 1 2 3\n", "%zz.exe 0 0\n", "%\n", "\n", " \n", "x.exe 99 0 1\n"})
        CHECK(parseMemories(good + bad).size() == 1);
    CHECK(parseMemories(good.substr(0, good.size() - 4)).empty());     // cut off
    CHECK(parseMemories(good.substr(0, good.size() - 1) + " 5\n").empty());  // too long
    std::string windows;
    for (char c : good) windows += c == '\n' ? "\r\n" : std::string(1, c);
    CHECK(parseMemories(windows).size() == 1);
}

// ---------------------------------------------------------------- delay mode
// The app's sound goes in packet by packet, as Windows delivers it.
struct Delayed {
    LookAhead ahead;
    size_t packet;
    double now = 0;
    int refused = 0;
    Signal out;
    int ducks = 0;
    State last = State::Idle;

    explicit Delayed(Sensitivity s = Sensitivity::Balanced, size_t packetFrames = 480, double volume = 1)
        : ahead(Detector(makeTuning(Profile::Voice, s)), sig::kRate, 0, volume), packet(packetFrames) {}

    void play(const Signal& app) {
        std::vector<float> x(packet * 2);
        for (size_t at = 0; at + packet <= app.size(); at += packet) {
            now += 1000.0 * double(packet) / sig::kRate;
            for (size_t i = 0; i < packet; ++i) x[2 * i] = x[2 * i + 1] = app[at + i];
            refused += !ahead.process(now, x.data(), packet);
            for (size_t i = 0; i < packet; ++i) out.push_back(x[2 * i]);
            const State state = ahead.detector().state();
            ducks += state == State::Ducked && last != State::Ducked;
            last = state;
        }
    }
    double stop() { return ahead.detector().threshold(); }
};
// The loudest that any 10 ms of a sound are, in dB, wherever the 10 ms start.
static double loudest(const Signal& s, size_t from = 0) {
    double most = kSilenceDb;
    for (size_t phase = 0; phase < 480; phase += 120) {
        LevelMeter m;
        m.configure(sig::kRate, 1);
        for (size_t at = phase; at + 480 <= s.size(); at += 480) {
            const auto level = m.process(s.data() + at, 480);
            if (at >= from) most = std::max(most, powerToDb(level.weighted));
        }
    }
    return most;
}
static size_t held() { return size_t(LookAhead::kAheadMs * sig::kRate / 1000); }

TEST("delay: normal talking comes out unchanged, a few milliseconds later") {
    for (double peak : {0.05, 0.3, 0.6}) {
        const Signal in = sig::speech(20000, peak);
        Delayed s;
        s.play(in);
        size_t changed = 0;
        for (size_t i = held(); i < s.out.size(); ++i) changed += s.out[i] != in[i - held()];
        CHECK(changed == 0);
        for (size_t i = 0; i < held(); ++i) CHECK(s.out[i] == 0);
        CHECK(s.ducks == 0 && s.refused == 0);
    }
}
TEST("delay: nothing of a full blast comes out, whenever it starts") {
    for (size_t offset = 0; offset < 480; offset += 37) {
        Delayed s;
        s.play(sig::speech(3000, 0.3) + Signal(offset, 0.f));
        const size_t from = s.out.size();
        const double stop = s.stop();
        Signal blast(offset, 0.f);
        blast += sig::blast(400);
        s.play(blast);
        size_t loud = 0;
        for (size_t i = from; i < s.out.size(); ++i) loud += std::fabs(s.out[i]) > 0.5f;
        CHECK(loud == 0);
        CHECK(loudest(s.out, from) < stop + 1);
        CHECK(s.ducks == 1);
    }
}
TEST("delay: a milder blast never comes out louder than the stop either") {
    // Barely past the stop, the detector wants to hear it for two or three packets.
    for (double over : {0.5, 1.0, 1.5, 2.0, 2.5, 6.0})
        for (size_t offset : {0, 100, 200, 300, 400}) {
            Delayed s;
            s.play(sig::speech(3000, 0.1));
            const size_t from = s.out.size();
            const double stop = s.stop();
            Signal blast(offset, 0.f);
            blast += sig::sine(1000, dbToAmp(stop + over - loudest(sig::sine(1000, 1, 500))), 60);
            s.play(blast);
            CHECK(loudest(s.out, from) < stop + 0.4);
        }
}
TEST("delay: nor does a full blast while the detector is being patient") {
    // Loud music has taught it that loud can be harmless, so now it waits longer.
    Delayed s;
    s.play(sig::speech(3000, 0.3));
    for (unsigned i = 0; i < 3; ++i) s.play(sig::loudMusic(6000, 1.0, 20 + i));
    s.play(sig::speech(1500, 0.3));
    CHECK(s.ahead.detector().state() == State::Idle);
    const size_t from = s.out.size();
    const double stop = s.stop();
    s.play(sig::blast(500));
    CHECK(s.ahead.detector().active());
    CHECK(loudest(s.out, from) < stop + 1);
}
TEST("delay: the talk after a blast comes back unchanged") {
    const Signal after = sig::speech(3000, 0.3, 9);
    Delayed s;
    s.play(sig::speech(3000, 0.3) + sig::blast(1000));
    CHECK(s.ahead.detector().state() == State::Muted);
    const size_t from = s.out.size();
    s.play(after);
    size_t changed = 0;
    for (size_t i = sig::ms(600); i < after.size(); ++i) changed += s.out[from + i] != after[i - held()];
    CHECK(changed == 0);
    CHECK(s.ahead.detector().state() == State::Idle);
}
TEST("delay: minutes of normal voice chat are never touched") {
    for (double peak : {0.1, 0.5, 0.7}) {
        Delayed s;
        size_t changed = 0, all = 0;
        Signal before(held(), 0.f);
        for (unsigned i = 0; i < 14; ++i) {
            const Signal in = sig::speech(15000, peak, 100 + i);
            s.out.clear();
            s.play(in);
            for (size_t k = 0; k < s.out.size(); ++k) changed += std::fabs(s.out[k] - (k < held() ? before[k] : in[k - held()])) > 0.001f;
            before.assign(in.end() - held(), in.end());
            all += s.out.size();
        }
        CHECK(s.ducks == 0);
        CHECK(double(changed) < 0.002 * double(all));  // the odd peak may be shaved
    }
}
TEST("delay: an app the user has turned down is judged like one at full volume") {
    const Signal in = sig::speech(3000, 0.3) + sig::blast(400) + sig::speech(3000, 0.3) + sig::blast(60, 0.5) + sig::speech(2000, 0.3);
    Delayed full;
    full.play(in);
    CHECK(full.ducks > 0);
    for (double volume : {0.5, 0.1, 0.02}) {
        Signal turnedDown = in;
        for (float& x : turnedDown) x = float(x * volume);
        Delayed s(Sensitivity::Balanced, 480, volume);
        s.play(turnedDown);
        double off = 0;
        for (size_t i = 0; i < s.out.size(); ++i) off = std::max(off, std::fabs(s.out[i] / volume - full.out[i]));
        CHECK_NEAR(off, 0, 1e-4);
        CHECK(s.ducks == full.ducks);
        CHECK_NEAR(s.stop(), full.stop(), 0.01);
        CHECK_NEAR(s.ahead.levelDb(), full.ahead.levelDb(), 0.01);
    }
}
TEST("delay: works with any packet size") {
    for (size_t packet : {128, 441, 480, 1056, 4800}) {
        Delayed s(Sensitivity::Balanced, packet);
        s.play(sig::speech(3000, 0.3));
        CHECK(s.ducks == 0);
        const size_t from = s.out.size();
        s.play(sig::blast(500));
        CHECK(loudest(s.out, from) < -5);
        CHECK(s.ahead.detector().active());
    }
}
TEST("delay: a volume that is not what we set is never heard") {
    // The user drags the slider up while the app is held at a whisper: what
    // arrives is then amplified a thousand times or more.
    for (double wrong : {1000.0, 100000.0}) {
        Delayed s;
        s.play(sig::speech(3000, 0.3));
        const size_t from = s.out.size();
        s.play(scaled(sig::speech(500, 0.3, 5), wrong));
        CHECK(s.refused > 0);
        CHECK(loudest(s.out, from) < s.stop() + 1);
        float most = 0;
        for (size_t i = from; i < s.out.size(); ++i) most = std::max(most, std::fabs(s.out[i]));
        CHECK(most <= 1);
    }
    // Even faint noise, which could pass for a sound at that volume, stays bearable.
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1, 1);
    Signal hiss(sig::ms(500));
    for (float& x : hiss) x = 2 * u(rng);
    Delayed s;
    s.play(sig::speech(3000, 0.3));
    const size_t from = s.out.size();
    const double stop = s.stop();
    s.play(hiss);
    CHECK(loudest(s.out, from) < stop + 1);
}
TEST("delay: after something impossible it stays silent until it is surely over") {
    Delayed s;
    s.play(sig::speech(1000, 0.3));
    size_t from = s.out.size();
    s.play(Signal(480, 500.f));
    s.play(sig::sine(500, 0.3, 90));
    float most = 0;
    for (size_t i = from + held(); i < s.out.size(); ++i) most = std::max(most, std::fabs(s.out[i]));
    CHECK(most == 0);
    s.play(sig::sine(500, 0.3, 200));
    from = s.out.size() - sig::ms(100);
    CHECK(loudest(s.out, from) > -20);
}
TEST("delay: broken samples are silence") {
    Delayed s;
    Signal in = sig::speech(500, 0.3);
    in[5000] = NAN;
    in[9000] = INFINITY;
    s.play(in);
    CHECK(s.refused == 2);
    for (float x : s.out) CHECK(std::isfinite(x) && std::fabs(x) <= 1);
}
TEST("delay: carries on with what is known about the app") {
    Sim normal(Profile::Voice);
    normal.play(sig::speech(20000, 0.08));
    LookAhead ahead(normal.d, sig::kRate);
    CHECK(ahead.detector().threshold() == normal.d.threshold());
    CHECK(ahead.detector().threshold() < Delayed().stop() - 1);
}
TEST("delay: an app that stops in the middle of a blast is let go") {
    Delayed s;
    s.play(sig::speech(2000, 0.3) + sig::blast(1000));
    CHECK(s.ahead.detector().active());
    for (int i = 0; i < 60; ++i) s.ahead.idle(s.now += 10);
    CHECK(s.ahead.detector().gain() == 1.0);
    const auto caught = s.ahead.detector().takeCatch();
    CHECK(caught && caught->muted);
}

// ---------------------------------------------------------------- journal
static const char* kId = "{0.0.0.00000000}.{6eda985b}|\\Device\\HarddiskVolume2\\Apps\\Discord.exe%b{0000}";

TEST("journal: survives a round trip") {
    Journal j;
    j.clean = false;
    j.entries.push_back({kId, 0.73f, 0.0365f, true});
    j.entries.push_back({"weird|id\\with\nnewline \xC3\xA9", 1.f, 1.f, false});
    Journal r;
    CHECK(parse(serialize(j), r));
    CHECK(!r.clean);
    CHECK(r.entries.size() == 2);
    if (r.entries.size() == 2) {
        CHECK(r.entries[0].id == kId);
        CHECK(r.entries[0].original == 0.73f && r.entries[0].applied == 0.0365f && r.entries[0].lowered);
        CHECK(r.entries[1].id == j.entries[1].id);
    }
}
TEST("journal: damaged text is rejected") {
    Journal j;
    j.entries.push_back({kId, 0.5f, 0.5f, false});
    std::string text = serialize(j);
    Journal r;
    CHECK(!parse("", r));
    CHECK(!parse("hello", r));
    CHECK(!parse(text.substr(0, text.size() / 2), r));
    std::string flipped = text;
    flipped[text.size() / 2] ^= 1;
    CHECK(!parse(flipped, r));
    CHECK(r.entries.empty());
    CHECK(parse(text, r));
}
TEST("journal: impossible volumes are rejected") {
    Journal j;
    j.entries.push_back({kId, std::nanf(""), 0.5f, true});
    Journal r;
    CHECK(!parse(serialize(j), r));
    j.entries[0] = {kId, 4.f, 0.5f, true};
    CHECK(!parse(serialize(j), r));
}
TEST("journal: sessions match across a changed disk volume number only") {
    std::string other = kId;
    other.replace(other.find("Volume2"), 7, "Volume11");
    CHECK(sameSession(kId, other));
    CHECK(sameSession(kId, kId));
    std::string app = kId;
    app.replace(app.find("Discord"), 7, "Spotify");
    CHECK(!sameSession(kId, app));
    std::string dev = kId;
    dev[25] = 'f';
    CHECK(!sameSession(kId, dev));
}
TEST("journal: volumes we set are told apart from every slider position") {
    for (int percent = 0; percent <= 100; ++percent) CHECK(!looksOurs(float(percent) / 100));
    for (float user : {1.f, 0.8f, 0.55f, 0.3f, 0.07f, 0.02f, 0.01f})
        for (double gain : {0.00001, 0.01, 0.05, 0.0713, 0.2, 0.5, 0.97}) {
            const float v = markedVolume(float(user * gain), user);
            CHECK(looksOurs(v));
            CHECK(v <= float(user * gain) + 1e-7f);                         // never louder than intended
            if (user * gain > 0.0005) CHECK(ampToDb(v) > ampToDb(user * gain) - 2);  // and not noticeably quieter
        }
    CHECK(markedVolume(0.8f, 0.8f) == 0.8f);  // the user's own volume is given back exactly
}
TEST("journal: a failed write is reported and repeated until it works") {
    const auto folder = std::filesystem::temp_directory_path() / (L"ae-unit-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::remove_all(folder);
    std::atomic<int> failing{-1};
    {
        JournalStore store((folder / L"volumes.journal").wstring(), [&](bool on) { failing = on; });
        store.submit({false, {{kId, 0.8f, 0.8f, false}}});
        store.flush();  // must not hang
        CHECK(failing == 1);
        std::filesystem::create_directories(folder);
        // It tries again every second, but a virus scanner can hold up a single write.
        const double from = nowMs();
        while (failing && nowMs() - from < 15000) Sleep(20);
        CHECK(failing == 0);
        if (nowMs() - from > 1500) std::printf("  (the second write took %.0f ms)\n", nowMs() - from - 1000);
        const Journal j = store.load();
        CHECK(!j.clean && j.entries.size() == 1);
    }
    std::filesystem::remove_all(folder);
}
TEST("journal: an app we left turned down is restored") {
    const float ducked = markedVolume(0.04f, 0.8f);
    const JournalEntry e{kId, 0.8f, ducked, true};
    CHECK(shouldRestore(e, false, ducked));
    CHECK(shouldRestore(e, false, 0.000008f));  // muted right after the last write
    CHECK(shouldRestore(e, true, ducked));      // Discord closed while it was down
}
TEST("journal: a volume the user picked later is left alone") {
    const JournalEntry e{kId, 0.8f, markedVolume(0.04f, 0.8f), true};
    for (float v : {0.f, 0.04f, 0.05f, 0.5f, 0.8f, 1.f}) CHECK(!shouldRestore(e, false, v));
}
TEST("journal: power lost in the instant before the state was written") {
    const float ducked = markedVolume(0.04f, 0.8f);
    const JournalEntry e{kId, 0.8f, 0.8f, false};
    CHECK(shouldRestore(e, false, ducked));
    CHECK(shouldRestore(e, false, 0.000008f));
    CHECK(!shouldRestore(e, true, ducked));  // clean exit: nothing was left to give back
    CHECK(!shouldRestore(e, false, 0.3f));
}
TEST("journal: a fade that was cut short is restored wherever it stopped") {
    const JournalEntry e{kId, 0.8f, markedVolume(0.31f, 0.8f), true};
    for (float v = 0.045f; v < 0.795f; v += 0.013f) CHECK(shouldRestore(e, false, markedVolume(v, 0.8f)));
}

// ---------------------------------------------------------------- app
TEST("app: settings survive a round trip") {
    EngineSettings s;
    s.enabled = false;
    s.sensitivity = Sensitivity::Strict;
    s.duckPercent = 2.5;
    s.delay = true;
    s.modes[L"discord.exe"] = Mode::Voice;
    s.modes[L"\u6e38\u620f=1.exe"] = Mode::Off;
    CHECK(parseSettings(serializeSettings(s)) == s);
}
TEST("app: a missing or damaged settings file keeps protection on") {
    CHECK(parseSettings("") == EngineSettings{});
    const auto s = parseSettings("\xef\xbb\xbfgarbage\r\nenabled\nduck = banana\nduck = 900\nsensitivity = strict\r\nfuture = 1\nmode. = off\n");
    CHECK(s.enabled);
    CHECK_NEAR(s.duckPercent, 5, 1e-9);
    CHECK(s.sensitivity == Sensitivity::Strict);
    CHECK(s.modes.empty());
}
TEST("app: delay mode is off unless the settings file clearly asks for it") {
    CHECK(!EngineSettings{}.delay);
    for (const char* text : {"", "delay = 0", "delay =", "delay = yes", "delay = 10", "delay", "Delay = 1", "enabled = 1\nduck = 5\n"})
        CHECK(!parseSettings(text).delay);
    CHECK(parseSettings("delay = 1").delay);
    CHECK(serializeSettings({}).find("delay") == std::string::npos);
}
TEST("app: delay mode is switched off after a crash, and nothing else is") {
    EngineSettings s;
    s.delay = true;
    s.sensitivity = Sensitivity::Strict;
    CHECK(settingsAfterRestart(s, 0) == s);
    const auto after = settingsAfterRestart(s, 1);
    CHECK(!after.delay && after.sensitivity == Sensitivity::Strict && after.enabled);
    CHECK(afterExit(kFrozen, 5000, 0, false) == AfterExit::Restart);  // a frozen app counts as one
}
TEST("app: the words next to an app") {
    AppView row;
    CHECK(rowNote(row, 5, 0) == L"");
    CHECK(rowNote(row, 5, 3) == L"Caught 3");
    row.delayed = true;
    CHECK(rowNote(row, 5, 0) == L"Delayed");
    CHECK(rowNote(row, 5, 3) == L"Delayed, caught 3");
    row.state = State::Ducked;
    CHECK(rowNote(row, 2.5, 3) == L"Held at 2.5 %");
    row.state = State::Muted;
    CHECK(rowNote(row, 5, 3) == L"Silenced");
}
TEST("app: automatic modes are not written to the settings file") {
    EngineSettings s;
    s.modes[L"a.exe"] = Mode::Auto;
    CHECK(serializeSettings(s).find("a.exe") == std::string::npos);
}
TEST("app: the answers of the first start survive a round trip") {
    EngineSettings s;
    s.setUp = true;
    s.inStartMenu = true;
    s.update = false;
    s.output = L"{0.0.0.00000000}.{6eda985b-0000-4000-8000-123456789abc}";
    s.focus = {L"discord.exe", L"a = b.exe"};
    CHECK(parseSettings(serializeSettings(s)) == s);
}

TEST("app: a settings file from before the first-start questions changes nothing") {
    const auto s = parseSettings("enabled = 1\nsensitivity = balanced\nduck = 5\ndelay = 1\n");
    CHECK(s.delay && s.update && !s.setUp && !s.inStartMenu);
    CHECK(s.output.empty() && s.focus.empty());
    CHECK(s.modeOf(L"discord.exe") == Mode::Auto);
    CHECK(s.modeOf(L"anything.exe") == Mode::Auto);
}

TEST("app: with a choice of apps, the others are left alone") {
    EngineSettings s;
    s.focus = {L"discord.exe"};
    CHECK(s.modeOf(L"discord.exe") == Mode::Auto);
    CHECK(s.modeOf(L"spotify.exe") == Mode::Off);
    s.setMode(L"spotify.exe", Mode::Auto);  // picked in the panel later
    CHECK(s.modeOf(L"spotify.exe") == Mode::Auto);
    s.setMode(L"game.exe", Mode::Voice);
    CHECK(s.modeOf(L"game.exe") == Mode::Voice);
    s.setMode(L"discord.exe", Mode::Off);
    CHECK(s.modeOf(L"discord.exe") == Mode::Off);
}

TEST("app: choosing a mode without a choice of apps does not make one") {
    EngineSettings s;
    s.setMode(L"spotify.exe", Mode::Media);
    s.setMode(L"spotify.exe", Mode::Auto);
    CHECK(s.focus.empty());
    CHECK(s.modeOf(L"other.exe") == Mode::Auto);
}

TEST("app: versions are compared by number, not by letter") {
    CHECK(*parseVersion("1.10.0") > *parseVersion("1.9.9"));
    CHECK(*parseVersion("2.0.0") > *parseVersion("1.99.99"));
    CHECK(*parseVersion("1.2.0") == *parseVersion("1.2.0"));
    CHECK(versionText(*parseVersion("1.12.3")) == L"1.12.3");
    for (const char* bad : {"", "1", "1.2", "1.2.", "1.2.3.4", "1.2.3-beta", "v1.2.3", " 1.2.3", "1.-2.3", "1.2.99999999999", "../../x"})
        CHECK(!parseVersion(bad));
}

TEST("app: only a release of this project counts as a new version") {
    const std::string_view releases = "https://github.com/Jestriker/Anti-Earrape/releases";
    CHECK(releaseVersion("https://github.com/Jestriker/Anti-Earrape/releases/tag/v1.2.0", releases) == Version(1, 2, 0));
    CHECK(!releaseVersion("https://github.com/Jestriker/Anti-Earrape/releases", releases));  // no release yet
    CHECK(!releaseVersion("https://github.com/Other/Anti-Earrape/releases/tag/v9.0.0", releases));
    CHECK(!releaseVersion("http://github.com/Jestriker/Anti-Earrape/releases/tag/v9.0.0", releases));
    CHECK(!releaseVersion("https://github.com/Jestriker/Anti-Earrape/releases/tag/v9.0.0/../../x", releases));
    CHECK(!releaseVersion("https://github.com/Jestriker/Anti-Earrape/releases/tag/nightly", releases));
    CHECK(!releaseVersion("", releases));
}

TEST("app: the checksum of the right file is used, or none") {
    const std::string a(64, 'a'), b = "97B3710A289001927682070cbd76e481ab82940f0266a139429fd2eba79d8eb1";
    const std::string list = a + " *LICENSE\r\n" + b + " *Anti-Earrape.exe\r\n";
    CHECK(checksumOf(list, "Anti-Earrape.exe") == "97b3710a289001927682070cbd76e481ab82940f0266a139429fd2eba79d8eb1");
    CHECK(checksumOf(a + "  LICENSE", "LICENSE") == a);
    CHECK(checksumOf(list, "Earrape.exe").empty());
    CHECK(checksumOf(a.substr(1) + " *Anti-Earrape.exe", "Anti-Earrape.exe").empty());
    CHECK(checksumOf(std::string(64, 'g') + " *Anti-Earrape.exe", "Anti-Earrape.exe").empty());
    CHECK(checksumOf("<html>not found</html>", "Anti-Earrape.exe").empty());
    CHECK(checksumOf("", "Anti-Earrape.exe").empty());
}

TEST("app: the history has one line of numbers per event") {
    CatchEvent e{.exe = L"discord.exe", .path = L"", .durationMs = 2340, .muted = true, .levelDb = -4.2, .overDb = 24.8, .crestDb = 3.1};
    const auto line = historyLine("2026-12-27 14:03:22", e, "caught");
    CHECK(line == "2026-12-27 14:03:22  discord.exe          caught       +24.8 dB over normal, -4.2 dB, peaks 3.1 dB, 2.3 s, silenced\n");
    CHECK(historyLine("2026-12-27 14:03:22", {.exe = L"discord.exe", .path = L""}, "told: missed") == "2026-12-27 14:03:22  discord.exe          told: missed\n");
    CHECK(historyLine("2026-12-27 14:03:22", {.exe = L"discord.exe", .path = L"", .levelDb = -15.6, .overDb = 11.4, .crestDb = 9.8}, "let through") ==
          "2026-12-27 14:03:22  discord.exe          let through  +11.4 dB over normal, -15.6 dB, peaks 9.8 dB\n");
}

TEST("app: the answer to a lesson says what it was about") {
    CHECK(taughtText(Answer::Missed, L"Discord") == L"Got it. Discord will be stopped sooner.");
    CHECK(taughtText(Answer::Wrong, L"Discord") == L"Got it. Discord gets more room.");
    CHECK(taughtText(Answer::Missed, L"") == L"Nothing loud was playing in the last minute.");
    CHECK(taughtText(Answer::Wrong, L"") == L"Nothing was turned down in the last 10 minutes.");
}

TEST("app: the guard restores after a kill and also restarts after a crash") {
    CHECK(afterExit(0, 5000, 0, false) == AfterExit::Nothing);
    CHECK(afterExit(1, 5000, 0, false) == AfterExit::Restore);           // Task Manager: the user wanted it gone
    CHECK(afterExit(0xC0000005, 5000, 0, false) == AfterExit::Restart);  // access violation
    CHECK(afterExit(0xC0000409, 5000, 2, false) == AfterExit::Restart);
}
TEST("app: the guard gives up on a crash loop but forgives old crashes") {
    CHECK(afterExit(0xC0000005, 5000, 3, false) == AfterExit::Restore);
    CHECK(afterExit(0xC0000005, 3600000, 3, false) == AfterExit::Restart);
}
TEST("app: the guard never restarts anything while Windows shuts down") {
    CHECK(afterExit(0xC000013A, 5000, 0, true) == AfterExit::Restore);
}
TEST("app: the Task Manager startup switch is respected") {
    CHECK(startupApproved({}));
    CHECK(startupApproved({2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(startupApproved({6, 0, 0, 0}));
    CHECK(!startupApproved({3, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8}));
}
TEST("app: processes of one program share a row and playing programs come first") {
    AppView quiet{L"discord.exe", L"d", Mode::Auto, Profile::Voice, State::Idle, false, -200, -12};
    AppView loud{L"discord.exe", L"d", Mode::Auto, Profile::Voice, State::Ducked, true, -5, -14};
    AppView idle{L"a.exe", L"a", Mode::Auto, Profile::Game, State::Idle, false, -200, -6};
    const auto rows = groupByProgram({idle, quiet, loud});
    CHECK(rows.size() == 2);
    CHECK(rows[0].exe == L"discord.exe" && rows[0].playing && rows[0].state == State::Ducked);
    CHECK_NEAR(rows[0].levelDb, -5, 1e-9);
    CHECK_NEAR(rows[0].thresholdDb, -14, 1e-9);
    CHECK(rows[1].exe == L"a.exe");
    CHECK(!rows[0].delayed);
    quiet.delayed = true;  // one of its processes is enough
    CHECK(groupByProgram({idle, quiet, loud})[0].delayed);
}
TEST("app: a program that runs but has not played anything yet is listed too") {
    AppView music{.exe = L"spotify.exe", .path = L"\\s", .playing = true};
    const std::vector<SoundApp> running = {{L"discord.exe", L"\\d"}, {L"spotify.exe", L"\\s2"}, {L"ts3client_win64.exe", L"\\t"}};
    EngineSettings s;
    s.modes[L"ts3client_win64.exe"] = Mode::Off;
    const auto rows = withRunning({music}, running, s);
    CHECK(rows.size() == 3);
    CHECK(rows[0].exe == L"spotify.exe" && rows[0].playing && !rows[0].unheard && rows[0].path == L"\\s");
    CHECK(rows[1].exe == L"discord.exe" && rows[1].path == L"\\d" && rows[1].unheard && !rows[1].playing);
    CHECK(rows[1].mode == Mode::Auto && rows[1].profile == Profile::Voice);
    CHECK(rows[2].exe == L"ts3client_win64.exe" && rows[2].mode == Mode::Off);
    CHECK(rowNote(rows[1], 5, 0) == L"Nothing heard yet");
    CHECK(rowNote(rows[1], 5, 2) == L"Nothing heard yet, caught 2");
    s.focus = {L"spotify.exe"};  // only this one is to be guarded
    CHECK(withRunning({}, running, s)[0].mode == Mode::Off);
}
TEST("app: voice apps and the chosen ones are looked for, not everything that runs") {
    EngineSettings s;
    CHECK(worthListing(L"discord.exe", s) && worthListing(L"ts3client_win64.exe", s));
    for (auto helper : {L"discordsystemhelper.exe", L"discordsetup.exe", L"ms-teams_autostarter.exe", L"ms-teamsupdate.exe", L"teamspeak_crash_reporter.exe"})
        CHECK(!worthListing(helper, s));
    CHECK(!worthListing(L"explorer.exe", s) && !worthListing(L"chrome.exe", s) && !worthListing(L"cs2.exe", s));
    s.focus = {L"cs2.exe"};
    s.modes[L"chrome.exe"] = Mode::Game;
    CHECK(worthListing(L"cs2.exe", s) && worthListing(L"chrome.exe", s) && worthListing(L"discord.exe", s));
}
TEST("app: apps that turn up while the setup is open go below the others") {
    std::vector<SoundApp> apps = {{L"b.exe", L"1"}, {L"a.exe", L"2"}};
    CHECK(!addNew(apps, {{L"a.exe", L"3"}}));
    CHECK(addNew(apps, {{L"discord.exe", L"4"}, {L"b.exe", L"5"}}));
    CHECK(apps.size() == 3 && apps[0].exe == L"b.exe" && apps[1].path == L"2" && apps[2].exe == L"discord.exe");
}
TEST("app: the level bar runs from quiet to full scale") {
    CHECK_NEAR(meterPosition(-200), 0, 1e-9);
    CHECK_NEAR(meterPosition(0), 1, 1e-9);
    CHECK_NEAR(meterPosition(6), 1, 1e-9);
    CHECK(meterPosition(-9) > meterPosition(-16));
}
TEST("app: wording") {
    CHECK(agoText(4000) == L"just now");
    CHECK(agoText(61000) == L"1 min ago");
    CHECK(agoText(3 * 3600e3) == L"3 h ago");
    CHECK(agoText(50 * 3600e3) == L"2 days ago");
    CHECK(statusText({.enabled = true, .playing = 0}) == L"Ready. Nothing is playing");
    CHECK(statusText({.enabled = true, .playing = 1}) == L"Guarding 1 app");
    CHECK(statusText({.enabled = true, .playing = 3}) == L"Guarding 3 apps");
    CHECK(statusText({.enabled = true, .playing = 3, .holding = L"Discord"}) == L"Turning down Discord");
    CHECK(statusText({.enabled = true, .playing = 3, .holding = L"Discord", .silenced = true}) == L"Silencing Discord");
    CHECK(statusText({.enabled = true, .pauseLeftMs = 61000, .playing = 3}) == L"Paused for 2 min");
    CHECK(statusText({.enabled = false, .playing = 3}) == L"Protection is off");
}

TEST("app: a program that runs is found, once and with its path") {
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring exe = normalizeExe(self);
    const auto me = [&](const std::wstring& name) { return name == exe; };
    const auto found = runningApps(me);
    CHECK(found.size() == 1 && found[0].exe == exe);
    CHECK(!found.empty() && found[0].path.starts_with(L"\\Device\\") && normalizeExe(found[0].path) == exe);
    CHECK(runningApps(me, GetCurrentProcessId()).size() == 1);
    CHECK(runningApps(me, 4).empty());  // only that process, and it is another program
    CHECK(runningApps([](const std::wstring&) { return false; }).empty());
}

// The entry in the Start menu, which is what Windows search finds.
namespace {
std::wstring targetOf(const std::filesystem::path& link) {
    ComPtr<IShellLinkW> entry;
    ComPtr<IPersistFile> file;
    wchar_t target[MAX_PATH] = {};
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&entry))) || FAILED(entry.As(&file)) ||
        FAILED(file->Load(link.c_str(), STGM_READ))) return {};
    entry->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH);
    return target;
}
void pointTo(const std::filesystem::path& link, const wchar_t* target) {
    ComPtr<IShellLinkW> entry;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&entry))) || FAILED(entry.As(&file))) return;
    entry->SetPath(target);
    file->Save(link.c_str(), TRUE);
}
}  // namespace

TEST("search: the entry is made, follows a moved exe, and stays away once it was deleted") {
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    const auto folder = std::filesystem::temp_directory_path() / std::format(L"ae-search-{}", GetCurrentProcessId());
    std::filesystem::create_directory(folder);
    const auto link = folder / L"Anti-Earrape.lnk";
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);

    CHECK(keepInStartMenu(link.wstring(), false));
    CHECK(_wcsicmp(targetOf(link).c_str(), self) == 0);

    pointTo(link, L"C:\\Somewhere else\\Anti-Earrape.exe");
    CHECK(targetOf(link) == L"C:\\Somewhere else\\Anti-Earrape.exe");
    CHECK(keepInStartMenu(link.wstring(), true));
    CHECK(_wcsicmp(targetOf(link).c_str(), self) == 0);

    std::filesystem::remove(link);
    CHECK(keepInStartMenu(link.wstring(), true));
    CHECK(!std::filesystem::exists(link));

    CHECK(!keepInStartMenu(L"", false) && !keepInStartMenu(L"", true));
    CHECK(!keepInStartMenu((folder / L"not there" / L"Anti-Earrape.lnk").wstring(), false));
    std::filesystem::remove(folder);
}
