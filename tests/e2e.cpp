// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
//
// End-to-end tests against the real Windows audio engine. Everything played is
// scaled to -60 dB, so nothing is audible, and the engine under test is limited
// to this program's own player process: no other app's volume is ever touched.
//
// Usage: e2e [scenario...]   (needs an active output device; not run in CI)
// It plays on an output that is not the default one, if there is one. Set
// AE_TEST_OUTPUT to a part of an output's name to pick it yourself.
#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "core/levels.h"
#include "engine/audio_engine.h"
#include "engine/file.h"
#include "engine/journal_store.h"
#include "engine/outputs.h"
#include "engine/relay.h"
#include "engine/win.h"
#include "signals.h"

#include <timeapi.h>

using namespace ae;

namespace {
constexpr float kScale = 0.001f;
constexpr double kCalibrationDb = 60;
constexpr float kUserVolume = 0.8f;

int failed = 0;
#define EXPECT(cond, ...) \
    do { if (cond) { std::printf("  ok    "); } else { ++failed; std::printf("  FAIL  "); } std::printf(__VA_ARGS__); std::puts(""); } while (0)
#define MUST(hr) \
    do { const HRESULT h_ = (hr); if (FAILED(h_)) { std::printf("%s failed: 0x%08lx\n", #hr, h_); std::exit(3); } } while (0)

enum Sound : LONG { Speech, Blast, Quiet, Quit, SofterBlast, Hum, Clicks, Tone, Music, Softly, Ping, Wait };
struct Shared {
    volatile LONG sound;
    volatile LONG offset;  // start the next sound this many samples into a buffer
    volatile LONG started;
    volatile double changedAt;  // when the last change of sound reaches the mixer
};

struct Mapping {
    Handle handle;
    Shared* shared = nullptr;
    explicit Mapping(const std::wstring& name) {
        handle = Handle(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), name.c_str()));
        shared = static_cast<Shared*>(MapViewOfFile(handle.get(), FILE_MAP_ALL_ACCESS, 0, 0, 0));
    }
    ~Mapping() { UnmapViewOfFile(shared); }
};

std::wstring nameOf(IMMDevice* device) {
    constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    ComPtr<IPropertyStore> store;
    PROPVARIANT v{};
    if (FAILED(device->OpenPropertyStore(STGM_READ, &store)) || FAILED(store->GetValue(kFriendlyName, &v)) || v.vt != VT_LPWSTR) return {};
    return takeString(v.pwszVal);
}

// An output nobody is listening to, if there is one.
ComPtr<IMMDevice> testDevice() {
    wchar_t wanted[200] = {};
    GetEnvironmentVariableW(L"AE_TEST_OUTPUT", wanted, 200);
    ComPtr<IMMDeviceEnumerator> e;
    MUST(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)));
    ComPtr<IMMDevice> fallback, device;
    MUST(e->GetDefaultAudioEndpoint(eRender, eConsole, &fallback));
    LPWSTR raw = nullptr;
    fallback->GetId(&raw);
    const std::wstring usual = takeString(raw);
    ComPtr<IMMDeviceCollection> all;
    e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all);
    UINT n = 0;
    all->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        all->Item(i, &device);
        if (*wanted) {
            if (nameOf(device.Get()).find(wanted) != std::wstring::npos) return device;
            continue;
        }
        device->GetId(&raw);
        if (takeString(raw) != usual) return device;
    }
    if (*wanted) { std::puts("no output with the name in AE_TEST_OUTPUT"); std::exit(3); }
    return fallback;
}

int player(const std::wstring& name) {
    Mapping map(name);
    while (map.shared->sound == Wait) Sleep(5);
    sig::Signal clicks = sig::silence(1000);  // full scale on the peak meter, yet hardly any loudness
    const sig::Signal click = sig::sine(1000, 1, 1);
    for (size_t i = 0; i < clicks.size(); i += sig::ms(100)) std::copy(click.begin(), click.end(), clicks.begin() + i);
    sig::Signal softer = sig::blast(1000);  // stays 4 dB below full scale
    for (float& x : softer) x *= 0.6f;
    sig::Signal ping = sig::sine(880, 0.25, 1500);
    for (size_t i = 0; i < ping.size(); ++i) ping[i] *= float(std::exp(-double(i) / sig::kRate / 0.12));
    const sig::Signal sounds[] = {sig::speech(3000, 0.35), sig::blast(1000), sig::silence(1000), {}, softer, sig::sine(220, 0.32, 1000), clicks, sig::sine(1000, 1, 1000), sig::loudMusic(4000, 1.0),
                                  sig::speech(3000, 0.05), ping};
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    MUST(testDevice()->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())));
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, sig::kRate, sig::kRate * 8, 8, 32, 0};
    const GUID common = {0x8c1d7a40, 0x2f6e, 0x4b0b, {0xa3, 0x5d, 0x71, 0xe4, 0x09, 0xc6, 0x52, 0x1f}};
    const bool joins = name.find(L"shared") != std::wstring::npos;  // an entry in the mixer that several processes may use
    MUST(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                                (joins ? AUDCLNT_STREAMFLAGS_CROSSPROCESS : 0),
                            200000, 0, &f, joins ? &common : nullptr));
    Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    client->SetEventHandle(event.get());
    MUST(client->GetService(IID_PPV_ARGS(&render)));
    UINT32 size = 0;
    client->GetBufferSize(&size);
    ComPtr<IAudioClient> twin;  // a second entry in the mixer, always silent
    if (name.find(L"twin") != std::wstring::npos) {
        const GUID session = {0x5f0f3c52, 0x7d0b, 0x4c56, {0x9a, 0x51, 0x0e, 0x2b, 0x6d, 0x14, 0x88, 0x03}};
        MUST(testDevice()->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(twin.GetAddressOf())));
        MUST(twin->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                              200000, 0, &f, &session));
        twin->Start();
    }
    DWORD task = 0;
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    client->Start();
    map.shared->started = 1;
    LONG current = map.shared->sound;
    size_t at = 0;
    for (LONG next; (next = map.shared->sound) != Quit;) {
        WaitForSingleObject(event.get(), 100);
        UINT32 pad = 0;
        client->GetCurrentPadding(&pad);
        BYTE* data = nullptr;
        const UINT32 n = size - pad;
        if (!n || FAILED(render->GetBuffer(n, &data))) continue;
        next = map.shared->sound;
        const UINT32 change = next != current ? UINT32(map.shared->offset) % n : n;
        auto* out = reinterpret_cast<float*>(data);
        for (UINT32 i = 0; i < n; ++i) {
            if (i == change && next != Quit) { current = next; at = 0; map.shared->changedAt = nowMs() + (pad + i) * 1000.0 / sig::kRate; }
            const auto& s = sounds[current];
            out[2 * i] = out[2 * i + 1] = kScale * s[at++ % s.size()];
        }
        render->ReleaseBuffer(n, 0);
    }
    client->Stop();
    return 0;
}

// Listens to the whole output, as clip recorders do. Windows shows it in the
// mixer as if it were playing everything it hears.
int recorder(const std::wstring& name) {
    Mapping map(name);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    MUST(testDevice()->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())));
    WAVEFORMATEX* f = nullptr;
    MUST(client->GetMixFormat(&f));
    MUST(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 10'000'000, 0, f, nullptr));
    MUST(client->GetService(IID_PPV_ARGS(&capture)));
    client->Start();
    map.shared->started = 1;
    while (map.shared->sound != Quit) {
        Sleep(10);
        BYTE* data = nullptr;
        UINT32 n = 0;
        DWORD flags = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&n)) && n && SUCCEEDED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr)))
            capture->ReleaseBuffer(n);
    }
    return 0;
}

std::wstring self() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

struct Process {
    Handle handle;
    DWORD pid = 0;
    explicit Process(const std::wstring& arguments, const std::wstring& program = self()) {
        std::wstring command = L"\"" + program + L"\" " + arguments;
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) std::exit(4);
        CloseHandle(pi.hThread);
        handle = Handle(pi.hProcess);
        pid = pi.dwProcessId;
    }
    void kill(UINT exitCode = 1) {
        TerminateProcess(handle.get(), exitCode);
        WaitForSingleObject(handle.get(), 3000);
    }
    ~Process() { kill(); }
};

// The player process plus direct access to its Windows mixer volume.
struct App {
    std::wstring name, role;
    Mapping map;
    std::unique_ptr<Process> process;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<ISimpleAudioVolume> volume;
    std::wstring program;

    explicit App(std::wstring n, std::wstring r = L"player ", std::wstring p = self())
        : name(std::move(n)), role(std::move(r)), map(name), program(std::move(p)) { open(); }
    ~App() { if (volume) volume->SetMasterVolume(1, nullptr); }
    void open() {
        map.shared->sound = Speech;
        map.shared->started = 0;
        process = std::make_unique<Process>(role + name, program);
        for (int i = 0; i < 300 && !map.shared->started; ++i) Sleep(10);
        for (int i = 0; i < 100 && !find(); ++i) Sleep(20);
        if (!volume) { std::puts("the player has no audio session"); std::exit(5); }
    }
    bool find() {
        const auto all = volumes();
        if (!all.empty()) volume = all.front();
        return !all.empty();
    }
    // One for each entry of the app in the mixer.
    std::vector<ComPtr<ISimpleAudioVolume>> volumes() {
        std::vector<ComPtr<ISimpleAudioVolume>> all;
        manager.Reset();
        MUST(testDevice()->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf())));
        ComPtr<IAudioSessionEnumerator> list;
        int n = 0;
        manager->GetSessionEnumerator(&list);
        list->GetCount(&n);
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> c;
            ComPtr<IAudioSessionControl2> c2;
            DWORD pid = 0;
            list->GetSession(i, &c);
            c.As(&c2);
            c2->GetProcessId(&pid);
            ComPtr<ISimpleAudioVolume> v;
            if (pid == process->pid && SUCCEEDED(c.As(&v))) all.push_back(v);
        }
        return all;
    }
    void close() {
        volume.Reset();
        process->kill();
    }
    float level() const { float v = -1; volume->GetMasterVolume(&v); return v; }
    void play(Sound s, LONG offset = 0) const { map.shared->offset = offset; map.shared->sound = s; }
    bool waitFor(auto test, double timeoutMs) const {
        const double end = nowMs() + timeoutMs;
        while (nowMs() < end) { if (test(level())) return true; Sleep(2); }
        return test(level());
    }
};

// Records what actually leaves the mixer.
struct Recorder {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    WAVEFORMATEX* f = nullptr;
    std::vector<float> samples;
    double startedAt = 0;  // when the first of them was mixed
    Recorder() {
        MUST(testDevice()->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())));
        MUST(client->GetMixFormat(&f));
        MUST(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 10'000'000, 0, f, nullptr));
        MUST(client->GetService(IID_PPV_ARGS(&capture)));
        client->Start();
    }
    void read(bool keep = true) {
        UINT32 n = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&n)) && n) {
            BYTE* data = nullptr;
            DWORD flags = 0;
            UINT64 ticks = 0;
            if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, &ticks))) return;
            if (keep && samples.empty()) startedAt = double(ticks) / 10000;
            for (UINT32 i = 0; keep && i < n; ++i)
                samples.push_back(flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0.f : reinterpret_cast<float*>(data)[size_t(i) * f->nChannels] / kScale);
            capture->ReleaseBuffer(n);
        }
    }
    void record(double ms) {
        for (const double end = nowMs() + ms; nowMs() < end; Sleep(5)) read();
    }
    float peak() const {
        float most = 0;
        for (const float x : samples) most = std::max(most, std::fabs(x));
        return most;
    }
    // Time at (nearly) full blast level. Speech peaks at 0.35 * 0.8.
    double loudMs(float limit = 0.55f) const {
        return 1000.0 * double(std::count_if(samples.begin(), samples.end(), [&](float x) { return std::fabs(x) > limit; })) / f->nSamplesPerSec;
    }
};

EngineOptions options(const App& app, const std::wstring& journal) {
    EngineOptions o;
    o.journalPath = journal;
    o.onlyPids = {app.process->pid};
    o.calibrationDb = kCalibrationDb;
    return o;
}
EngineSettings as(Mode mode) {
    EngineSettings s;
    s.modes[L"e2e.exe"] = mode;
    return s;
}
EngineSettings voice() { return as(Mode::Voice); }
EngineSettings delayed() {
    auto s = voice();
    s.delay = true;
    return s;
}
std::wstring tempJournal(const wchar_t* scenario) {
    const auto dir = std::filesystem::temp_directory_path() / (L"ae-e2e-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    const auto path = dir / (std::wstring(scenario) + L".journal");
    std::filesystem::remove(path);
    return path.wstring();
}
bool near_(float a, float b) { return std::fabs(a - b) < 0.002f; }
auto isUser = [](float v) { return near_(v, kUserVolume); };
auto isLow = [](float v) { return v < 0.05f; };
auto isMuted = [](float v) { return v < 0.0001f; };
auto isHeld = [](float v) { return v > 0 && v < 0.00002f; };  // by delay mode

// ---------------------------------------------------------------- scenarios
// Windows mixes in 10 ms passes and a new volume applies from the next pass. The
// detector wants 2.5 ms of loud signal, so 12.5 ms is the worst case by design.
constexpr double kWorstLeakMs = 13;

// Fills one CPU core and moves this process, engine included, onto that core.
struct BusyCore {
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    DWORD_PTR before = 0, system = 0;
    BusyCore() {
        GetProcessAffinityMask(GetCurrentProcess(), &before, &system);
        constexpr DWORD_PTR kThirdCore = 4;
        if (before & kThirdCore) SetProcessAffinityMask(GetCurrentProcess(), kThirdCore);
        for (int i = 0; i < 3; ++i)
            threads.emplace_back([this] { volatile unsigned x = 0; while (!stop) x = x + 1; });
    }
    ~BusyCore() {
        stop = true;
        for (auto& t : threads) t.join();
        SetProcessAffinityMask(GetCurrentProcess(), before);
    }
};

void latency(const wchar_t* title, bool taps, bool capture, double limitMs, int rounds, bool busy = false, Mode mode = Mode::Voice) {
    App app(std::wstring(L"ae_e2e_") + title);
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    std::optional<BusyCore> load;
    if (busy) load.emplace();
    AudioEngine engine;
    auto o = options(app, tempJournal(title));
    o.disableTaps = !taps;
    o.disableCapture = !capture;
    std::atomic<int> catches{0};
    o.onCatch = [&](const CatchEvent&) { ++catches; };
    engine.start(o, as(mode));
    Sleep(1500);
    EXPECT(isUser(app.level()), "normal speech is left alone (volume %.3f)", app.level());
    std::mt19937 rng(7);
    std::vector<double> leaks, back;
    int missed = 0;
    for (int i = 0; i < rounds; ++i) {
        Recorder rec;
        Sleep(30);
        rec.read(false);
        app.play(Blast, LONG(rng() % 480));
        const double t0 = nowMs();
        while (nowMs() - t0 < 180) { Sleep(5); rec.read(); }
        if (!isLow(app.level())) ++missed;
        leaks.push_back(rec.loudMs());
        app.play(Speech);
        const double t1 = nowMs();
        app.waitFor(isUser, 3000);
        back.push_back(nowMs() - t1);
        Sleep(350);
    }
    std::sort(leaks.begin(), leaks.end());
    std::printf("  blast that got through: median %.1f ms, worst %.1f ms | volume back %.0f ms after the first blast, %.0f ms after the last\n",
                leaks[leaks.size() / 2], leaks.back(), back.front(), back.back());
    EXPECT(missed == 0, "every blast was lowered (%d missed)", missed);
    EXPECT(leaks.back() <= limitMs, "worst leak is within %.0f ms", limitMs);
    EXPECT(isUser(app.level()), "volume is back where the user had it (%.3f)", app.level());
    EXPECT(catches == rounds, "each blast was reported once (%d)", catches.load());
}

// Another app makes sound, or seems to, while this one blasts below full scale.
void company(const wchar_t* title, const wchar_t* role, bool taps, Sound otherSound = Speech) {
    App app(std::wstring(L"ae_e2e_") + title);
    App other(std::wstring(L"ae_e2e_other_") + title, role);
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    other.volume->SetMasterVolume(1, nullptr);  // Windows remembers one volume per program name
    other.play(otherSound);
    AudioEngine engine;
    auto o = options(app, tempJournal(title));
    o.onlyPids.push_back(other.process->pid);
    o.disableTaps = !taps;
    std::atomic<int> catches{0};
    o.onCatch = [&](const CatchEvent&) { ++catches; };
    engine.start(o, voice());
    const bool isRecorder = std::wstring(role).starts_with(L"recorder");
    if (isRecorder) {
        // It leaves the list once it is recognised. How long that takes depends
        // on how much there was to compare: pauses do not count.
        const double startedAt = nowMs();
        while (engine.view().size() != 2 && nowMs() - startedAt < 2000) Sleep(10);
        while (engine.view().size() != 1 && nowMs() - startedAt < 15000) Sleep(10);
        EXPECT(engine.view().size() == 1, "the recorder is recognised (after %.1f s)", (nowMs() - startedAt) / 1000);
    }
    Sleep(3500);
    int missed = 0, touched = 0, forgotten = 0;
    double worst = 0, slowest = 0;
    constexpr int kRounds = 8;
    std::mt19937 rng(11);
    for (int i = 0; i < kRounds; ++i) {
        const Sound sound = i % 2 ? Blast : SofterBlast;
        Recorder rec;
        Sleep(30);
        rec.read(false);
        app.play(sound, LONG(rng() % 480));
        const double t0 = nowMs();
        bool low = false;
        while (nowMs() - t0 < 180) {
            Sleep(5);
            rec.read();
            if (!low && (low = isLow(app.level()))) slowest = std::max(slowest, nowMs() - t0);
            touched += !near_(other.level(), 1);
        }
        missed += !isLow(app.level());
        if (sound == Blast) worst = std::max(worst, rec.loudMs(0.65f));  // louder than both apps talking at once
        app.play(Speech);
        app.waitFor(isUser, 3000);
        Sleep(350);
        forgotten += isRecorder && engine.view().size() != 1;
    }
    EXPECT(forgotten == 0, "the recorder stays recognised (forgotten %d times)", forgotten);
    EXPECT(missed == 0, "every blast was lowered (%d missed)", missed);
    // Includes the player's own buffer, about 30 ms.
    EXPECT(slowest < 70, "no blast had to wait for a slower check (%.0f ms after asking for it)", slowest);
    EXPECT(worst <= kWorstLeakMs, "worst leak %.1f ms is within %.0f ms", worst, kWorstLeakMs);
    EXPECT(touched == 0, "the other app is never touched (%d times)", touched);
    EXPECT(catches == kRounds, "each blast was reported once (%d)", catches.load());
}

void mute() {
    App app(L"ae_e2e_mute");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    engine.start(options(app, tempJournal(L"mute")), voice());
    Sleep(1200);
    app.play(Blast);
    EXPECT(app.waitFor(isLow, 100), "lowered at once (%.4f)", app.level());
    EXPECT(app.waitFor(isMuted, 500), "silenced when it keeps going (%.6f)", app.level());
    Sleep(2500);
    EXPECT(isMuted(app.level()), "still silent after 3 s of blasting (%.6f)", app.level());
    app.play(Quiet);
    EXPECT(app.waitFor(isUser, 700), "back when the app goes quiet (%.3f)", app.level());
}

void user() {
    App app(L"ae_e2e_user");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    engine.start(options(app, tempJournal(L"user")), voice());
    Sleep(1200);
    app.play(Blast);
    app.waitFor(isLow, 200);
    app.volume->SetMasterVolume(0.3f, nullptr);
    Sleep(100);
    bool again = false;
    for (int i = 0; i < 250; ++i, Sleep(4)) again |= isLow(app.level());
    EXPECT(!again, "nor is it touched while that blast goes on");
    app.play(Speech);
    Sleep(500);
    EXPECT(near_(app.level(), 0.3f), "a volume set by the user during a blast stays (%.3f)", app.level());
    Sleep(1500);
    app.play(Blast);
    EXPECT(app.waitFor([](float v) { return v < 0.02f; }, 200), "protection carries on afterwards (%.4f)", app.level());
    app.play(Speech);
    EXPECT(app.waitFor([](float v) { return near_(v, 0.3f); }, 1500), "and gives back the new volume (%.3f)", app.level());
    app.play(Blast);
    app.waitFor(isLow, 200);
    engine.restoreAll();
    EXPECT(app.waitFor([](float v) { return near_(v, 0.3f); }, 100), "'restore now' works (%.3f)", app.level());
    Sleep(1600);
    app.waitFor(isLow, 200);
    auto off = voice();
    off.modes[L"e2e.exe"] = Mode::Off;
    engine.apply(off);
    const auto backAfter = [&](double since) {  // in ms, and it keeps looking for longer than is allowed
        const bool back = app.waitFor([](float v) { return near_(v, 0.3f); }, 3000);
        return back ? nowMs() - since : 1e9;
    };
    double asked = nowMs();
    double took = backAfter(asked);
    EXPECT(took < 100, "choosing 'leave alone' gives it back (%.3f after %.0f ms)", app.level(), took);
    engine.apply(voice());
    const double t0 = nowMs();
    const bool caught = app.waitFor(isLow, 1000);
    EXPECT(caught, "protection starts again in the middle of a blast (%.0f ms)", nowMs() - t0);
    off = voice();
    off.enabled = false;
    int stayed = 0;
    double longest = 0;
    for (const int delay : {0, 0, 5, 10, 20, 40, 80, 300}) {
        Sleep(delay);
        asked = nowMs();
        engine.apply(off);
        took = backAfter(asked);
        longest = std::max(longest, took);
        bool low = false;  // audio still in the pipe must not turn it down again
        for (int i = 0; i < 60; ++i, Sleep(4)) low |= isLow(app.level());
        stayed += !low && took < 100;
        engine.apply(voice());
        app.waitFor(isLow, 1000);
    }
    EXPECT(stayed == 8, "switching protection off gives it back for good (%d of 8, %.0f ms at most)", stayed, longest);
    engine.stop();
    EXPECT(near_(app.level(), 0.3f), "quitting during a blast gives the volume back (%.3f)", app.level());
}

void restart() {
    App app(L"ae_e2e_restart");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    auto o = options(app, tempJournal(L"restart"));
    engine.start(o, voice());
    Sleep(1200);
    app.play(Blast);
    app.waitFor(isMuted, 800);
    app.close();
    Sleep(300);
    engine.stop();  // onlyPids is fixed per engine, so follow the new process with a new one
    app.open();
    std::printf("  Windows gave the restarted app volume %.6f\n", app.level());
    o.onlyPids = {app.process->pid};
    engine.start(o, voice());
    EXPECT(app.waitFor(isUser, 500), "an app that closed during a blast comes back at its old volume (%.3f)", app.level());
}

int engineProcess(DWORD pid, const std::wstring& journal, bool delay) {
    AudioEngine engine;
    EngineOptions o;
    o.journalPath = journal;
    o.onlyPids = {pid};
    o.calibrationDb = kCalibrationDb;
    engine.start(o, delay ? delayed() : voice());
    Sleep(INFINITE);
    return 0;
}

void crash() {
    App app(L"ae_e2e_crash");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto journal = tempJournal(L"crash");
    int stuck = 0, restored = 0;
    for (int delay : {0, 1, 3, 10, 60, 400}) {
        Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\"");
        Sleep(900);
        app.play(Blast);
        app.waitFor(isLow, 300);
        Sleep(delay);
        engine.kill();
        app.play(Speech);
        Sleep(50);
        stuck += isLow(app.level());
        recoverVolumes(journal);
        restored += isUser(app.level());
        app.volume->SetMasterVolume(kUserVolume, nullptr);
    }
    int faded = 0, back = 0;
    for (float level : {0.05f, 0.15f, 0.3f, 0.5f}) {  // killed halfway through giving the volume back
        Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\"");
        Sleep(900);
        app.play(Blast);
        app.waitFor(isLow, 300);
        app.play(Speech);
        app.waitFor([&](float v) { return v > level; }, 3000);
        engine.kill();
        faded += !isUser(app.level());
        recoverVolumes(journal);
        back += isUser(app.level());
        app.volume->SetMasterVolume(kUserVolume, nullptr);
    }
    EXPECT(stuck == 6, "killing the engine leaves the app lowered (%d of 6)", stuck);
    EXPECT(restored == 6, "recovery gives the volume back whenever it was killed (%d of 6)", restored);
    EXPECT(faded > 0 && back == 4, "also halfway through fading back in (%d of 4, %d caught in the act)", back, faded);
    {
        Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\"");
        Sleep(900);
        app.play(Blast);
        app.waitFor(isMuted, 900);
        engine.kill();
        app.close();  // both gone, as after a power cut
        recoverVolumes(journal);
        app.open();
        std::printf("  Windows gave the restarted app volume %.6f\n", app.level());
        recoverVolumes(journal);
        EXPECT(isUser(app.level()), "an app that was not running during recovery is fixed later (%.3f)", app.level());
        // Exactly 5 % of the old volume, so only the mark tells it from ours.
        app.volume->SetMasterVolume(0.04f, nullptr);
        recoverVolumes(journal);
        EXPECT(near_(app.level(), 0.04f), "a low volume the user picks later is not touched (%.3f)", app.level());
    }
}

std::vector<DWORD> childrenOf(DWORD parent) {
    std::vector<DWORD> out;
    Handle list(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{sizeof e};
    for (BOOL ok = Process32FirstW(list.get(), &e); ok; ok = Process32NextW(list.get(), &e))
        if (e.th32ParentProcessID == parent) out.push_back(e.th32ProcessID);
    return out;
}

// The finished program with its guard process, killed in every way.
void program() {
    const std::wstring exe = (std::filesystem::path(self()).parent_path() / L"Anti-Earrape.exe").wstring();
    if (!std::filesystem::exists(exe)) { std::puts("  skipped: Anti-Earrape.exe is not built"); return; }
    App app(L"ae_e2e_program");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto data = std::filesystem::path(tempJournal(L"program")).parent_path() / L"program";
    std::filesystem::remove_all(data);
    const std::wstring common = L" --data \"" + data.wstring() + L"\" --only " + std::to_wstring(app.process->pid) + L" --calibrate 60";
    const std::wstring start = L"--startup" + common;
    const auto quit = [&] {
        Process q(L"--quit" + common, exe);
        WaitForSingleObject(q.handle.get(), 6000);
        DWORD code = 1;
        GetExitCodeProcess(q.handle.get(), &code);
        return code == 0;
    };
    const auto blast = [&] {
        app.play(Blast);
        return app.waitFor(isLow, 400);
    };
    const auto timeToRestore = [&] {
        const double t0 = nowMs();
        return app.waitFor(isUser, 3000) ? nowMs() - t0 : -1;
    };
    double ms = 0;
    {
        Process main(start, exe);
        Sleep(1200);
        EXPECT(blast(), "the program lowers a blast (%.4f)", app.level());
        main.kill(1);
        ms = timeToRestore();
        EXPECT(ms >= 0, "killed in Task Manager: the guard gives the volume back (%.0f ms)", ms);
        Sleep(300);
        EXPECT(isUser(app.level()), "and does not start the program again (%.3f)", app.level());
    }
    app.play(Speech);
    {
        Process main(start, exe);
        Sleep(1200);
        const auto guards = childrenOf(main.pid);
        for (const DWORD guard : guards) TerminateProcess(Handle(OpenProcess(PROCESS_TERMINATE, FALSE, guard)).get(), 1);
        Sleep(600);
        const auto now = childrenOf(main.pid);
        EXPECT(guards.size() == 1 && now.size() == 1 && now != guards, "a guard that is killed is replaced");
        blast();
        main.kill(1);
        ms = timeToRestore();
        EXPECT(ms >= 0, "and the new one does its job (%.0f ms)", ms);
    }
    app.play(Speech);
    {
        Process main(start, exe);
        Sleep(1200);
        blast();
        main.kill(0xC0000005);
        ms = timeToRestore();
        EXPECT(ms >= 0, "crashed: the guard gives the volume back (%.0f ms)", ms);
        EXPECT(app.waitFor(isLow, 2000), "and starts the program again, which carries on (%.4f)", app.level());
        EXPECT(quit(), "the program can be told to quit");
        EXPECT(isUser(app.level()), "and gives the volume back on the way out (%.3f)", app.level());
    }
    app.play(Speech);
    {
        Process main(start, exe);
        Sleep(1200);
        blast();
        for (const DWORD guard : childrenOf(main.pid)) {
            Handle h(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, guard));
            TerminateProcess(h.get(), 1);
            WaitForSingleObject(h.get(), 1000);
        }
        main.kill(1);
        Sleep(400);
        EXPECT(isLow(app.level()), "program and guard gone at once, as in a power cut: stays low (%.4f)", app.level());
        app.play(Speech);
        Sleep(200);
        Process again(start, exe);
        ms = timeToRestore();
        EXPECT(ms >= 0, "until the program starts again (%.0f ms after launch)", ms);
        quit();
    }
    std::error_code ignored;
    std::filesystem::remove_all(data, ignored);
}

void suspend(DWORD pid) {
    using Suspend = LONG(NTAPI*)(HANDLE);
    const auto call = reinterpret_cast<Suspend>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess")));
    Handle process(OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid));
    call(process.get());
}

// Only one copy runs, and it is the one started last.
void single() {
    const std::wstring exe = (std::filesystem::path(self()).parent_path() / L"Anti-Earrape.exe").wstring();
    if (!std::filesystem::exists(exe)) { std::puts("  skipped: Anti-Earrape.exe is not built"); return; }
    App app(L"ae_e2e_single");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto data = std::filesystem::path(tempJournal(L"single")).parent_path() / L"single";
    std::filesystem::remove_all(data);
    const std::wstring start = L"--startup --data \"" + data.wstring() + L"\" --only " + std::to_wstring(app.process->pid) + L" --calibrate 60";
    const auto runs = [](const Process& p) { return WaitForSingleObject(p.handle.get(), 0) == WAIT_TIMEOUT; };
    const auto endsWithin = [](const Process& p, DWORD ms) { return WaitForSingleObject(p.handle.get(), ms) == WAIT_OBJECT_0; };
    {
        Process first(start, exe);
        Sleep(1200);
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 400), "the first copy lowers a blast (%.4f)", app.level());
        std::vector<Handle> guards;
        for (const DWORD guard : childrenOf(first.pid)) guards.emplace_back(OpenProcess(SYNCHRONIZE, FALSE, guard));
        app.play(Speech);
        const double t0 = nowMs();
        Process second(start, exe);
        const bool closed = endsWithin(first, 3000);
        const double ms = nowMs() - t0;
        DWORD code = 1;
        GetExitCodeProcess(first.handle.get(), &code);
        EXPECT(closed && code == 0, "a second copy closes the first properly (after %.0f ms, code %lu)", ms, code);
        EXPECT(app.waitFor(isUser, 500), "which gives the volume back (%.3f)", app.level());
        EXPECT(guards.size() == 1 && WaitForSingleObject(guards[0].get(), 1000) == WAIT_OBJECT_0, "and takes its guard with it");
        Sleep(800);
        EXPECT(runs(second) && childrenOf(second.pid).size() == 1, "the second one stays, with a guard of its own");
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 400), "and protects (%.4f)", app.level());

        suspend(second.pid);
        app.play(Speech);
        Process third(start, exe);
        EXPECT(endsWithin(second, 9000), "a frozen copy is ended by the next one");
        EXPECT(app.waitFor(isUser, 2000), "and the volume is given back (%.3f)", app.level());
        Sleep(800);
        EXPECT(runs(third) && childrenOf(third.pid).size() == 1, "which stays");

        Process fourth(start, exe), fifth(start, exe);  // at the same moment
        Sleep(4000);
        EXPECT(!runs(third) && runs(fourth) + runs(fifth) == 1, "of two started at once, one stays (%d, %d)", runs(fourth), runs(fifth));
    }
    Sleep(300);
    std::error_code ignored;
    std::filesystem::remove_all(data, ignored);
}

void cost() {
    App app(L"ae_e2e_cost");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + tempJournal(L"cost") + L"\"");
    const auto cpu = [&] {
        FILETIME a, b, k, u;
        GetProcessTimes(engine.handle.get(), &a, &b, &k, &u);
        ULONG64 cycles = 0;
        QueryProcessCycleTime(engine.handle.get(), &cycles);
        return cycles;
    };
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    HKEY key;
    DWORD mhz = 0, size = sizeof mhz;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegQueryValueExW(key, L"~MHz", nullptr, nullptr, reinterpret_cast<BYTE*>(&mhz), &size);
        RegCloseKey(key);
    }
    Sleep(1000);
    const auto measure = [&](const char* what, int seconds, double limit) {  // as long as from one look for new apps to the next
        const auto c0 = cpu();
        Sleep(DWORD(seconds) * 1000);
        const double percent = 100.0 * double(cpu() - c0) / (double(seconds) * mhz * 1e6);
        EXPECT(percent < limit, "%s: %.3f %% of one core", what, percent);
    };
    measure("while an app plays", 10, 1.5);
    app.close();
    Sleep(6000);
    measure("while nothing plays", 20, 0.05);
}
}  // namespace

// Some streams reach the output but not a tap. The peak meter then has to do,
// and the app must not be mistaken for a clip recorder.
void deaf() {
    App app(L"ae_e2e_deaf");
    App other(L"ae_e2e_other_deaf");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    other.volume->SetMasterVolume(1, nullptr);
    other.play(Clicks);
    AudioEngine engine;
    auto o = options(app, tempJournal(L"deaf"));
    o.onlyPids.push_back(other.process->pid);
    o.deafPid = std::make_shared<std::atomic<unsigned long>>(app.process->pid);
    engine.start(o, voice());
    Sleep(2500);
    EXPECT(isUser(app.level()), "normal speech is left alone (volume %.3f)", app.level());
    app.play(Tone);  // keeps its exact peak when Windows converts the sample rate
    const double t0 = nowMs();
    EXPECT(app.waitFor(isLow, 1000), "a blast is lowered (%.0f ms after asking for it)", nowMs() - t0);
    int up = 0;
    while (nowMs() - t0 < 3500) { Sleep(10); up += !isLow(app.level()); }
    EXPECT(up == 0, "and stays lowered next to an app with the same peaks (up at %d looks)", up);
    EXPECT(engine.view().size() == 2, "both apps are in the list (%zu)", engine.view().size());
    app.play(Speech);
    EXPECT(app.waitFor(isUser, 8000), "the volume comes back (%.3f)", app.level());
    EXPECT(near_(other.level(), 1), "the other app is not touched (%.3f)", other.level());
}

// Without a tap, only the output can tell mastered music from a blast.
void music() {
    App app(L"ae_e2e_music");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    auto o = options(app, tempJournal(L"music"));
    o.disableTaps = true;
    engine.start(o, voice());
    Sleep(1500);
    app.play(Music);
    Sleep(6000);
    int down = 0;
    for (int i = 0; i < 600; ++i) { Sleep(10); down += !isUser(app.level()); }
    EXPECT(down < 60, "loud music plays on (down at %d of 600 looks)", down);
    app.play(Blast);
    const double t0 = nowMs();
    EXPECT(app.waitFor(isLow, 1000), "a blast in it is lowered (%.0f ms after asking for it)", nowMs() - t0);
    int up = 0;
    while (nowMs() - t0 < 6000) { Sleep(10); up += app.level() > kUserVolume / 2; }
    EXPECT(up < 10, "and stays lowered (up at %d looks)", up);
    app.play(Speech);
    EXPECT(app.waitFor(isUser, 8000), "the volume comes back (%.3f)", app.level());
}

// ---------------------------------------------------------------- delay mode
AppView viewOf(const AudioEngine& engine, const wchar_t* exe = L"e2e.exe") {
    for (auto& v : engine.view())
        if (v.exe == exe) return v;
    return {};
}
bool reaches(const std::atomic<int>& count, int wanted, double timeoutMs) {
    const double end = nowMs() + timeoutMs;
    while (count < wanted && nowMs() < end) Sleep(5);
    return count >= wanted;
}

// How long after leaving the app a sound reaches the output, on average.
double lateness(const App& app, int rounds) {
    std::mt19937 rng(3);
    double sum = 0;
    for (int i = 0; i < rounds; ++i) {
        app.play(Quiet);
        Sleep(150);
        Recorder rec;
        Sleep(20);
        rec.read(false);
        app.play(Hum, LONG(rng() % 480));
        rec.record(150);
        size_t first = 0;
        while (first < rec.samples.size() && std::fabs(rec.samples[first]) < 0.02f) ++first;
        sum += rec.startedAt + 1000.0 * double(first) / rec.f->nSamplesPerSec - app.map.shared->changedAt;
    }
    app.play(Speech);
    return sum / rounds;
}

// The player repeats three seconds of speech, so a recording must repeat too.
// Returns how far below the sound the differences are, in dB.
double unevenness(const Recorder& rec) {
    const size_t period = size_t(rec.f->nSamplesPerSec) * 3;
    double sound = 0, difference = 0;
    for (size_t i = period; i < rec.samples.size(); ++i) {
        const double d = double(rec.samples[i]) - rec.samples[i - period];
        sound += double(rec.samples[i]) * rec.samples[i];
        difference += d * d;
    }
    return powerToDb(difference / std::max(sound, 1e-12));
}

void delay() {
    App app(L"ae_e2e_delay");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    auto o = options(app, tempJournal(L"delay"));
    std::atomic<int> catches{0}, holds{0}, beats{0};
    o.onCatch = [&](const CatchEvent&) { ++catches; };
    o.onHolding = [&](bool on) { holds += on ? 1 : 100; };
    o.onBeat = [&] { ++beats; };
    engine.start(o, voice());
    Sleep(1500);
    EXPECT(isUser(app.level()) && !viewOf(engine).delayed && holds == 0, "off unless asked for (volume %.3f)", app.level());
    const double before = lateness(app, 8);
    engine.apply(delayed());
    EXPECT(app.waitFor(isHeld, 3000), "switched on: the app is held at a whisper (volume %.7f)", app.level());
    Sleep(700);
    EXPECT(viewOf(engine).delayed && holds == 1, "and is shown as delayed");
    const double after = lateness(app, 8);
    EXPECT(after - before > 20 && after - before < 75, "its sound comes %.1f ms later (%.1f instead of %.1f)", after - before, after, before);
    {
        Sleep(300);
        Recorder rec;
        rec.record(6500);
        EXPECT(std::fabs(rec.peak() - 0.35f * kUserVolume) < 0.01f, "as loud as the user has it (peak %.3f, should be %.3f)", rec.peak(), 0.35f * kUserVolume);
        EXPECT(unevenness(rec) < -40, "without breaks (repeats itself to %.0f dB)", unevenness(rec));
    }
    std::mt19937 rng(7);
    constexpr int kRounds = 12;
    double worst = 0, most = 0, slowest = 0;
    int moved = 0;
    for (int i = 0; i < kRounds; ++i) {
        Recorder rec;
        Sleep(30);
        rec.read(false);
        app.play(Blast, LONG(rng() % 480));
        rec.record(250);
        moved += !isHeld(app.level());
        worst = std::max(worst, rec.loudMs());
        most = std::max(most, double(rec.peak()));
        app.play(Speech);
        const double t0 = nowMs();
        reaches(catches, i + 1, 4000);  // reported once it is let go
        slowest = std::max(slowest, nowMs() - t0);
        Sleep(400);
    }
    EXPECT(worst == 0 && most < 0.35 * kUserVolume + 0.03, "nothing of %d blasts gets through (%.1f ms, loudest sample %.2f, talking %.2f)", kRounds, worst, most, 0.35 * kUserVolume);
    EXPECT(moved == 0, "the app's own volume was not touched for it (%d)", moved);
    EXPECT(catches == kRounds, "and each was reported once (%d)", catches.load());
    std::printf("  back to normal at most %.0f ms after a blast\n", slowest);
    {
        Recorder rec;
        rec.record(3100);
        EXPECT(std::fabs(rec.peak() - 0.35f * kUserVolume) < 0.01f, "talking is as loud as before afterwards (peak %.3f)", rec.peak());
    }
    EXPECT(beats > 20, "the guard kept hearing from us (%d times)", beats.load());

    // An app that is turned down still blasts, compared to what one is used to.
    constexpr float kLow = 0.15f;
    app.volume->SetMasterVolume(kLow, nullptr);
    Sleep(1000);
    EXPECT(app.waitFor(isHeld, 5000) && app.level() < kLow * 0.00002f, "with the app at %.0f %% it is held too (%.8f)", kLow * 100, app.level());
    Sleep(1500);
    most = 0;
    catches = 0;
    for (int i = 0; i < 4; ++i) {
        Recorder rec;
        Sleep(30);
        rec.read(false);
        app.play(Blast, LONG(rng() % 480));
        rec.record(250);
        most = std::max(most, double(rec.peak()));
        app.play(Speech);
        reaches(catches, i + 1, 4000);
        Sleep(400);
    }
    EXPECT(catches == 4 && most < 0.35 * kLow + 0.01, "and its blasts are cut as well (%d of 4, loudest sample %.3f of %.3f)", catches.load(), most, kLow);
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    app.waitFor(isUser, 300);
    engine.stop();
    EXPECT(isUser(app.level()) && holds / 100 == holds % 100, "quitting gives the volume back (%.3f)", app.level());
}

void delayUser() {
    App app(L"ae_e2e_delayuser");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    engine.start(options(app, tempJournal(L"delayuser")), delayed());
    EXPECT(app.waitFor(isHeld, 4000), "held (volume %.7f)", app.level());
    Sleep(500);
    {
        Recorder rec;
        rec.record(200);
        for (const float v : {0.05f, 0.2f, 0.5f, 0.4f, 0.3f}) {  // dragging the slider
            app.volume->SetMasterVolume(v, nullptr);
            rec.record(60);
        }
        rec.record(1000);
        EXPECT(near_(app.level(), 0.3f), "a slider the user moves stays where it is (%.3f)", app.level());
        EXPECT(rec.peak() < 0.35f * kUserVolume + 0.02f, "and nothing loud comes out while it moves (peak %.3f)", rec.peak());
    }
    EXPECT(app.waitFor(isHeld, 4000), "held again a moment later (%.7f)", app.level());
    Sleep(400);
    {
        Recorder rec;
        rec.record(3100);
        EXPECT(std::fabs(rec.peak() - 0.35f * 0.3f) < 0.005f, "at the new volume (peak %.3f, should be %.3f)", rec.peak(), 0.35f * 0.3f);
    }
    app.volume->SetMasterVolume(0, nullptr);
    Sleep(3500);
    EXPECT(app.level() == 0, "turned all the way down it stays down (%.7f)", app.level());
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    EXPECT(app.waitFor(isHeld, 5000), "and is held again once it is turned up (%.7f)", app.level());
    app.volume->SetMute(TRUE, nullptr);
    Sleep(300);
    {
        Recorder rec;
        rec.record(1500);
        EXPECT(rec.peak() < 0.0001f && isHeld(app.level()), "muted in the mixer it is silent (peak %.5f)", rec.peak());
    }
    app.volume->SetMute(FALSE, nullptr);
    Sleep(1000);
    EXPECT(isHeld(app.level()), "and still held afterwards (%.7f)", app.level());

    const auto change = [&](const char* what, const EngineSettings& s) {
        engine.apply(s);
        EXPECT(app.waitFor(isUser, 300), "%s: the volume is back (%.3f)", what, app.level());
        engine.apply(delayed());
        EXPECT(app.waitFor(isHeld, 5000), "and held again (%.7f)", app.level());
        Sleep(300);
    };
    change("switched off", voice());
    auto game = delayed();
    game.modes[L"e2e.exe"] = Mode::Game;
    change("game mode", game);
    auto off = delayed();
    off.enabled = false;
    change("protection off", off);
    {
        Recorder rec;
        app.play(Blast);
        rec.record(400);
        engine.apply(voice());  // switched off in the middle of a blast
        rec.record(600);
        EXPECT(rec.loudMs() <= kWorstLeakMs, "switched off during a blast, hardly any of it gets through (%.1f ms)", rec.loudMs());
        EXPECT(isLow(app.level()), "the app is now turned down itself (%.4f)", app.level());
        app.play(Speech);
        EXPECT(app.waitFor(isUser, 3000), "and comes back after it (%.3f)", app.level());
    }
    engine.apply(delayed());
    EXPECT(app.waitFor(isHeld, 5000), "held again (%.7f)", app.level());
    engine.restoreAll();
    EXPECT(app.waitFor(isUser, 300), "'restore now' works (%.3f)", app.level());
    Sleep(4000);
    EXPECT(isUser(app.level()), "and is left alone after that (%.3f)", app.level());
}

// Whatever goes wrong with the replay, the app must be heard directly again.
void delayFaults() {
    App app(L"ae_e2e_delayfaults");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const std::pair<RelayFault, const char*> faults[] = {
        {RelayFault::Breaks, "its streams fail"}, {RelayFault::Hangs, "it hangs"}, {RelayFault::Deaf, "it no longer hears the app"}};
    for (auto& [fault, what] : faults) {
        AudioEngine engine;
        auto o = options(app, tempJournal(L"delayfaults"));
        o.relayFault = std::make_shared<std::atomic<RelayFault>>(RelayFault::None);
        engine.start(o, delayed());
        const bool held = app.waitFor(isHeld, 4000);
        Sleep(1200);
        const double t0 = nowMs();
        *o.relayFault = fault;
        const bool back = app.waitFor(isUser, 3000);
        const double ms = nowMs() - t0;
        EXPECT(held && back, "%s: the app is heard again after %.0f ms", what, ms);
        Sleep(1500);
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 200), "and protected the usual way (%.4f)", app.level());
        app.play(Speech);
        EXPECT(app.waitFor(isUser, 3000), "(%.3f)", app.level());
        const double t1 = nowMs();
        *o.relayFault = RelayFault::None;
        engine.stop();
        EXPECT(nowMs() - t1 < 1500, "stopping works (%.0f ms)", nowMs() - t1);
    }
}

void delayOdd() {
    {
        App app(L"ae_e2e_delayodd_twin");
        const auto volumes = app.volumes();
        const auto all = [&](auto test) {
            return std::all_of(volumes.begin(), volumes.end(), [&](auto& v) { float x = -1; v->GetMasterVolume(&x); return test(x); });
        };
        const auto wait = [&](auto test, double ms) {
            for (const double end = nowMs() + ms; nowMs() < end; Sleep(2)) if (all(test)) return true;
            return all(test);
        };
        const auto set = [&](float x) { for (auto& v : volumes) v->SetMasterVolume(x, nullptr); };
        set(kUserVolume);
        AudioEngine engine;
        engine.start(options(app, tempJournal(L"delayodd")), delayed());
        EXPECT(volumes.size() == 2 && wait(isHeld, 5000), "an app with two entries in the mixer is held (%zu)", volumes.size());
        int kept = 0;
        for (const float x : {0.3f, 0.6f, 0.2f}) {
            wait(isHeld, 6000);
            Sleep(300);
            set(x);
            Sleep(300);
            kept += all([&](float now) { return near_(now, x); });
        }
        EXPECT(kept == 3, "moving both at once keeps both where the user put them (%d of 3)", kept);
        engine.stop();
        EXPECT(all([](float now) { return near_(now, 0.2f); }), "also after quitting");
        set(1);
    }
    App app(L"ae_e2e_delayodd_deaf");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    AudioEngine engine;
    auto o = options(app, tempJournal(L"delayodd"));
    o.deafPid = std::make_shared<std::atomic<unsigned long>>(0);
    engine.start(o, voice());
    Sleep(1500);
    *o.deafPid = app.process->pid;  // as when a call starts in a stream that cannot be read
    Sleep(1500);
    engine.apply(delayed());
    int held = 0;
    for (const double end = nowMs() + 6000; nowMs() < end; Sleep(10)) held += !isUser(app.level());
    EXPECT(held == 0, "an app whose sound cannot be read is never held (%d times)", held);
    *o.deafPid = 0;
    EXPECT(app.waitFor(isHeld, 8000), "but it is as soon as it can (%.7f)", app.level());

    // The least volume at which an app is held is a tenth of a millionth.
    constexpr float kLeast = 0.01f;
    app.volume->SetMasterVolume(kLeast, nullptr);
    Sleep(1000);
    const bool least = app.waitFor([](float v) { return v < kLeast * 0.00002f; }, 8000);
    Sleep(500);
    int let = 0;
    Recorder rec;
    for (const double end = nowMs() + 3500; nowMs() < end; rec.record(20)) let += app.level() >= kLeast * 0.00002f;
    EXPECT(least && let == 0, "at 1 %% it is held and stays held (%.9f)", app.level());
    EXPECT(std::fabs(rec.peak() - 0.35f * kLeast) < 0.0003f, "and is as loud as it should be (peak %.4f, should be %.4f)", rec.peak(), 0.35f * kLeast);

    // Muted while the switch-over is pending: it still waits for a pause afterwards.
    engine.apply(voice());
    app.waitFor(isUser, 300);
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    Sleep(1500);
    app.play(Hum);  // no pauses in it
    Sleep(500);
    engine.apply(delayed());
    Sleep(1000);
    app.volume->SetMute(TRUE, nullptr);
    Sleep(4500);
    app.volume->SetMute(FALSE, nullptr);
    const double unmuted = nowMs();
    EXPECT(app.waitFor(isHeld, 6000) && nowMs() - unmuted > 2000, "after unmuting it waits for a pause again (%.0f ms)", nowMs() - unmuted);
}

// A game and a clip recorder next to a delayed voice app.
void delayApps() {
    const auto game = std::filesystem::temp_directory_path() / L"ae-e2e-game.exe";
    std::error_code ignored;
    std::filesystem::copy_file(self(), game, std::filesystem::copy_options::overwrite_existing, ignored);
    {
        App app(L"ae_e2e_delayapps");
        App other(L"ae_e2e_other_delayapps", L"player ", game.wstring());
        App clips(L"ae_e2e_clips_delayapps", L"recorder ", game.wstring());
        app.volume->SetMasterVolume(kUserVolume, nullptr);
        other.volume->SetMasterVolume(1, nullptr);
        clips.volume->SetMasterVolume(1, nullptr);
        AudioEngine engine;
        auto o = options(app, tempJournal(L"delayapps"));
        o.onlyPids.push_back(other.process->pid);
        o.onlyPids.push_back(clips.process->pid);
        std::atomic<int> catches{0}, wrong{0};
        o.onCatch = [&](const CatchEvent& e) { ++(e.exe == L"e2e.exe" ? catches : wrong); };
        auto s = delayed();
        s.modes[L"ae-e2e-game.exe"] = Mode::Game;
        engine.start(o, s);
        EXPECT(app.waitFor(isHeld, 4000), "the voice app is held (%.7f)", app.level());
        Sleep(2500);
        EXPECT(near_(other.level(), 1) && near_(clips.level(), 1), "the others are not (%.3f, %.3f)", other.level(), clips.level());
        std::mt19937 rng(5);
        double worst = 0;
        int touched = 0;
        for (int i = 0; i < 6; ++i) {
            Recorder rec;
            Sleep(30);
            rec.read(false);
            app.play(i % 2 ? Blast : SofterBlast, LONG(rng() % 480));
            for (const double end = nowMs() + 250; nowMs() < end; Sleep(5)) {
                rec.read();
                touched += !near_(other.level(), 1) || !near_(clips.level(), 1);
            }
            worst = std::max(worst, rec.loudMs(0.65f));
            app.play(Speech);
            reaches(catches, i + 1, 4000);  // or two blasts would count as one
            Sleep(300);
        }
        // Now and then a peak of the game lands on one of what is left of a blast.
        EXPECT(worst < 0.5 && touched == 0, "its blasts are not heard (%.2f ms), nor blamed on the others (%d times)", worst, touched);
        EXPECT(catches == 6 && wrong == 0, "and reported once each (%d, %d)", catches.load(), wrong.load());
        other.play(Blast);
        EXPECT(other.waitFor(isLow, 200) && isHeld(app.level()) && near_(clips.level(), 1), "a blast in the game lowers the game alone (%.4f)", other.level());
        other.play(Speech);
        EXPECT(other.waitFor([](float v) { return near_(v, 1); }, 3000), "which comes back (%.3f)", other.level());
        // The voice app closes while it is held.
        app.close();
        Sleep(500);
        engine.stop();
        app.open();
        std::printf("  Windows gave the restarted app volume %.7f\n", app.level());
        o.onlyPids = {app.process->pid};
        engine.start(o, voice());
        EXPECT(app.waitFor(isUser, 500), "a held app that closed comes back at its old volume (%.3f)", app.level());
    }
    std::filesystem::remove(game, ignored);
}

void delayCrash() {
    App app(L"ae_e2e_delaycrash");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto journal = tempJournal(L"delaycrash");
    int held = 0, stuck = 0, back = 0;
    for (int delay : {0, 1, 5, 30, 200}) {
        Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\" delay");
        held += app.waitFor(isHeld, 5000);
        Sleep(delay);
        engine.kill();
        stuck += isHeld(app.level());
        recoverVolumes(journal);
        back += isUser(app.level());
        app.volume->SetMasterVolume(kUserVolume, nullptr);
    }
    EXPECT(held == 5 && stuck == 5, "killing the engine leaves the app at a whisper (%d of %d)", stuck, held);
    EXPECT(back == 5, "recovery gives the volume back whenever it was killed (%d of 5)", back);
    Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\" delay");
    app.waitFor(isHeld, 5000);
    engine.kill();
    app.close();  // both gone, as after a power cut
    recoverVolumes(journal);
    app.open();
    std::printf("  Windows gave the restarted app volume %.7f\n", app.level());
    recoverVolumes(journal);
    EXPECT(isUser(app.level()), "an app that was not running during recovery is fixed later (%.3f)", app.level());
}

// The finished program in delay mode, killed and frozen.
void delayProgram() {
    const std::wstring exe = (std::filesystem::path(self()).parent_path() / L"Anti-Earrape.exe").wstring();
    if (!std::filesystem::exists(exe)) { std::puts("  skipped: Anti-Earrape.exe is not built"); return; }
    App app(L"ae_e2e_delayprogram");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto data = std::filesystem::path(tempJournal(L"delayprogram")).parent_path() / L"delayprogram";
    std::filesystem::remove_all(data);
    std::filesystem::create_directories(data);
    const auto settings = data / L"settings.ini";
    const auto configure = [&](bool delay) {
        auto s = delayed();
        s.delay = delay;
        writeFileAtomic(settings.wstring(), serializeSettings(s));
    };
    const auto isOn = [&] { return parseSettings(readFile(settings.wstring()).value_or("")).delay; };
    const std::wstring common = L" --data \"" + data.wstring() + L"\" --only " + std::to_wstring(app.process->pid) + L" --calibrate 60";
    const std::wstring start = L"--startup" + common;
    const auto quit = [&] {
        Process q(L"--quit" + common, exe);
        WaitForSingleObject(q.handle.get(), 6000);
        DWORD code = 1;
        GetExitCodeProcess(q.handle.get(), &code);
        return code == 0;
    };
    const auto timeToRestore = [&](double limit) {
        const double t0 = nowMs();
        return app.waitFor(isUser, limit) ? nowMs() - t0 : -1;
    };
    configure(true);
    double ms = 0;
    {
        Process main(start, exe);
        EXPECT(app.waitFor(isHeld, 5000), "the program holds the app (%.7f)", app.level());
        main.kill(1);
        ms = timeToRestore(3000);
        EXPECT(ms >= 0, "killed in Task Manager: the guard gives the volume back (%.0f ms)", ms);
    }
    {
        Process main(start, exe);
        EXPECT(app.waitFor(isHeld, 5000), "held (%.7f)", app.level());
        Sleep(6000);
        EXPECT(isHeld(app.level()), "the guard does not step in while all is well (%.7f)", app.level());
        suspend(main.pid);
        ms = timeToRestore(8000);
        EXPECT(ms >= 0, "frozen: the guard ends it and gives the volume back (%.0f ms)", ms);
        EXPECT(WaitForSingleObject(main.handle.get(), 0) == WAIT_OBJECT_0, "(it is gone)");
        Sleep(4000);
        EXPECT(isUser(app.level()) && !isOn(), "it starts again with the delay switched off (%.3f)", app.level());
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 400), "and protects the usual way (%.4f)", app.level());
        app.play(Speech);
        app.waitFor(isUser, 3000);
        EXPECT(quit(), "it can be told to quit");
    }
    configure(true);
    {
        Process main(start, exe);
        app.waitFor(isHeld, 5000);
        EXPECT(quit() && isUser(app.level()) && isOn(), "quitting gives the volume back and keeps the switch on (%.3f)", app.level());
    }
    {
        Process main(start, exe);
        app.waitFor(isHeld, 5000);
        for (const DWORD guard : childrenOf(main.pid)) {
            Handle h(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, guard));
            TerminateProcess(h.get(), 1);
            WaitForSingleObject(h.get(), 1000);
        }
        main.kill(1);
        Sleep(400);
        EXPECT(isHeld(app.level()), "program and guard gone at once, as in a power cut: stays at a whisper (%.7f)", app.level());
        configure(false);
        Process again(start, exe);
        ms = timeToRestore(3000);
        EXPECT(ms >= 0, "until the program starts again (%.0f ms after launch)", ms);
        quit();
    }
    std::error_code ignored;
    std::filesystem::remove_all(data, ignored);
}

// A longer talk, also with a busy core, and what delay mode costs.
void delayLong() {
    App app(L"ae_e2e_delaylong");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    {
        Process engine(L"engine " + std::to_wstring(app.process->pid) + L" \"" + tempJournal(L"delaycost") + L"\" delay");
        app.waitFor(isHeld, 5000);
        Sleep(6000);  // until the tap it no longer needs is closed
        ULONG64 a = 0, b = 0;
        QueryProcessCycleTime(engine.handle.get(), &a);
        Sleep(5000);
        QueryProcessCycleTime(engine.handle.get(), &b);
        std::printf("  %.2f million CPU cycles a second while an app is held\n", double(b - a) / 5e6);
        engine.kill();
        recoverVolumes(tempJournal(L"delaycost"));
        app.volume->SetMasterVolume(kUserVolume, nullptr);
    }
    AudioEngine engine;
    engine.start(options(app, tempJournal(L"delaylong")), delayed());
    EXPECT(app.waitFor(isHeld, 5000), "held (%.7f)", app.level());
    Sleep(1000);
    for (const bool busy : {false, true}) {
        std::optional<BusyCore> load;
        if (busy) load.emplace();
        // A stall longer than the queue costs one short break, then the queue is
        // longer. So on a busy core one is allowed, but not one after the other.
        double db = 0;
        for (int tries = busy ? 2 : 1; tries > 0 && db >= -40; --tries) {
            Recorder rec;
            rec.record(20000);
            db = unevenness(rec);
            if (db >= -40 && tries > 1) std::printf("  a stall broke the sound (repeats itself to %.0f dB), once more\n", db);
        }
        EXPECT(db < -40, "20 seconds%s without a break (repeats itself to %.0f dB)", busy ? " on a busy core" : "", db);
    }
    EXPECT(isHeld(app.level()), "still held (%.7f)", app.level());
}

// What is learned and told survives a restart of the engine, also in delay mode.
void learn() {
    App app(L"ae_e2e_learn");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    std::atomic<int> catches{0}, taught{0};
    std::wstring about;
    const auto prepare = [&] {
        auto o = options(app, tempJournal(L"learn"));
        o.onCatch = [&](const CatchEvent& e) {
            std::printf("  caught %.1f dB, %+.1f dB over normal, peaks %.1f dB\n", e.levelDb, e.overDb, e.crestDb);
            ++catches;
        };
        o.onTaught = [&](Answer, const std::wstring& exe, const std::wstring&) { about = exe, ++taught; };
        return o;
    };
    const auto threshold = [](const AudioEngine& e) {
        Sleep(500);
        const auto apps = e.view();
        return apps.empty() ? 0 : apps.front().thresholdDb;
    };
    AudioEngine first;
    first.start(prepare(), voice());
    Sleep(5000);
    app.play(Blast);
    EXPECT(app.waitFor(isLow, 200), "a blast is caught (%.4f)", app.level());
    app.play(Speech);
    EXPECT(reaches(catches, 1, 4000) && app.waitFor(isUser, 3000), "and reported");
    const double before = threshold(first);
    first.teach(Answer::Wrong);
    EXPECT(reaches(taught, 1, 1000) && about == L"e2e.exe", "\"that was no earrape\" is about this app");
    const double after = threshold(first);
    EXPECT(after > before + 1, "and gives it more room (%.1f to %.1f dB)", before, after);
    first.stop();
    const Memories kept = first.learned();
    const auto known = kept.find(L"e2e.exe");
    EXPECT(known != kept.end() && known->second.biasDb > 0 && known->second.heardMs() > 3000, "what it learned is there after the end (%zu apps)", kept.size());

    AudioEngine second;
    auto o = prepare();
    o.learned = kept;
    second.start(std::move(o), voice());
    Sleep(6000);  // it has to hear that this is the same sound
    const double again = threshold(second);
    EXPECT(std::fabs(again - after) < 3, "and the next start carries on with it (%.1f dB)", again);
    second.teach(Answer::Missed);
    reaches(taught, 2, 1000);
    const double sooner = threshold(second);
    EXPECT(sooner < again - 1, "\"missed an earrape\" stops it sooner (%.1f dB)", sooner);

    second.apply(delayed());
    EXPECT(app.waitFor(isHeld, 6000), "delay mode takes over (%.7f)", app.level());
    const double held = threshold(second);
    EXPECT(std::fabs(held - sooner) < 3, "with the same knowledge (%.1f dB)", held);
    second.teach(Answer::Missed);
    reaches(taught, 3, 1000);
    const double heldSooner = threshold(second);
    const auto now = second.learned();
    EXPECT(heldSooner < held - 1 && now.at(L"e2e.exe").biasDb < kept.at(L"e2e.exe").biasDb, "and learns there too (%.1f dB)", heldSooner);
    second.forgetLearned();
    Sleep(500);
    const auto empty = second.learned();
    EXPECT(empty.empty() || empty.begin()->second.biasDb == 0, "until it is told to forget");
    second.stop();

    // The next process of a program carries on where the last one stopped, once it turns out to sound like it.
    Mapping next(L"ae_e2e_learn_next");
    next.shared->sound = Wait;
    Process newcomer(L"player ae_e2e_learn_next");
    // Another one was there all the time, and hardly heard anything.
    Mapping quiet(L"ae_e2e_learn_quiet");
    quiet.shared->sound = Speech;
    Process sibling(L"player ae_e2e_learn_quiet");
    o = prepare();
    o.onlyPids.push_back(newcomer.pid);
    o.onlyPids.push_back(sibling.pid);
    AudioEngine third;
    third.start(std::move(o), voice());
    const auto heard = [&] {
        const auto all = third.learned();
        return all.contains(L"e2e.exe") ? all.at(L"e2e.exe").heardMs() : 0;
    };
    Sleep(2000);
    quiet.shared->sound = Quiet;
    Sleep(6000);
    app.close();
    Sleep(500);
    const double one = heard();
    next.shared->sound = Speech;
    Sleep(11000);
    const double both = heard();
    next.shared->sound = quiet.shared->sound = Quit;
    EXPECT(one > 3000 && both > one + 1500, "a restarted program goes on learning (%.1f s, then %.1f s)", one / 1000, both / 1000);
}

// What is known after two minutes of a call that sounds like Softly.
Memory quietCall() {
    const sig::Signal talk = sig::speech(3000, 0.05);
    LevelMeter meter;
    meter.configure(sig::kRate, 1);
    Memory known;
    for (int i = 0; i < 40; ++i)
        for (size_t at = 0; at + 480 <= talk.size(); at += 480) known.hear(powerToDb(meter.process(&talk[at], 480).mean), 10);
    return known;
}

// A restarted program takes over what was learned before. That must not undo what
// the user has said in the meantime.
void word() {
    App app(L"ae_e2e_word");
    app.play(Softly);
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    std::atomic<int> catches{0};
    auto o = options(app, tempJournal(L"word"));
    o.onCatch = [&](const CatchEvent&) { ++catches; };
    o.learned[L"e2e.exe"] = quietCall();
    AudioEngine engine;
    engine.start(o, voice());
    Sleep(1000);
    app.play(Hum);
    const double since = nowMs();
    EXPECT(app.waitFor(isLow, 2000), "what is far too loud for the last call is stopped in the first seconds already (after %.0f ms)", nowMs() - since);
    app.play(Softly);
    EXPECT(reaches(catches, 1, 4000) && app.waitFor(isUser, 3000), "and reported");
    engine.teach(Answer::Wrong);
    const auto stop = [&] {
        const auto apps = engine.view();
        return apps.empty() ? 0 : apps.front().thresholdDb;
    };
    Sleep(500);
    const double said = stop();
    Sleep(7000);
    const double later = stop();
    EXPECT(later > said - 1.5, "\"that was no earrape\" still counts later on (stop at %.1f, then %.1f dB)", said, later);
}

// Discord plays its own sounds from another process than the call.
void pings() {
    App call(L"ae_e2e_pings_call"), other(L"ae_e2e_pings_other");
    other.play(Quiet);
    call.play(Softly);
    call.volume->SetMasterVolume(kUserVolume, nullptr);
    other.volume->SetMasterVolume(kUserVolume, nullptr);
    std::atomic<int> catches{0};
    auto o = options(call, tempJournal(L"pings"));
    o.onlyPids.push_back(other.process->pid);
    o.onCatch = [&](const CatchEvent& e) {
        std::printf("  caught %.1f dB, %+.1f dB over normal, peaks %.1f dB\n", e.levelDb, e.overDb, e.crestDb);
        ++catches;
    };
    o.learned[L"e2e.exe"] = quietCall();
    const double heardMs = o.learned.at(L"e2e.exe").heardMs();
    AudioEngine engine;
    engine.start(o, voice());
    Sleep(9000);
    const auto stops = [&] {
        double low = 0, high = -200;
        for (auto& row : engine.view()) low = std::min(low, row.thresholdDb), high = std::max(high, row.thresholdDb);
        return std::pair{low, high};
    };
    const auto [callDb, pingDb] = stops();
    EXPECT(callDb < -14 && pingDb > callDb + 4, "the call is known by now, the other process is not judged by it (%.1f and %.1f dB)", callDb, pingDb);
    const auto lowered = [&](App& app, double ms) {
        const double until = nowMs() + ms;
        int times = 0;
        while (nowMs() < until) times += !isUser(app.level()), Sleep(5);
        return times;
    };
    other.play(Ping);
    EXPECT(lowered(other, 9000) == 0 && catches == 0, "six pings, far louder than the quiet call, are left alone");
    other.play(Blast);
    EXPECT(other.waitFor(isLow, 200), "a blast from there is still caught (%.4f)", other.level());
    other.play(Quiet);
    call.play(Blast);
    EXPECT(call.waitFor(isLow, 200), "and one in the call (%.4f)", call.level());
    call.play(Softly);
    EXPECT(call.waitFor(isUser, 3000) && other.waitFor(isUser, 3000), "both get their volume back (%.3f, %.3f)", call.level(), other.level());
    const Memory now = engine.learned().at(L"e2e.exe");
    EXPECT(now.heardMs() > heardMs && now.resembles(o.learned.at(L"e2e.exe")), "what is kept is the call (%.0f, then %.0f s of sound)",
           heardMs / 1000, now.heardMs() / 1000);
    const auto [callBefore, pingBefore] = stops();
    engine.teach(Answer::Wrong);
    Sleep(500);
    const auto [callAfter, pingAfter] = stops();
    EXPECT(engine.learned().at(L"e2e.exe").biasDb > 0 && callAfter > callBefore + 1 && pingAfter > pingBefore + 1,
           "what the user says counts for both (%.1f to %.1f dB, %.1f to %.1f dB)", callBefore, callAfter, pingBefore, pingAfter);
}

// Guarding only the chosen output and the chosen apps.
void choice() {
    App app(L"ae_e2e_choice");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    LPWSTR raw = nullptr;
    MUST(testDevice()->GetId(&raw));
    const std::wstring here = takeString(raw);
    std::wstring elsewhere;
    for (auto& output : connectedOutputs())
        if (output.id != here) elsewhere = output.id;
    auto s = voice();
    s.output = elsewhere;
    if (!elsewhere.empty()) {
        const auto journal = tempJournal(L"choice_crash");
        {
            Process killed(L"engine " + std::to_wstring(app.process->pid) + L" \"" + journal + L"\"");
            Sleep(900);
            app.play(Blast);
            app.waitFor(isLow, 300);
            killed.kill();
            app.play(Speech);
        }
        const bool stuck = isLow(app.level());
        AudioEngine after;
        after.start(options(app, journal), s);
        EXPECT(stuck && app.waitFor(isUser, 1000), "after a crash an app on an output that is left alone gets its volume back too (%.4f)", app.level());
    }
    AudioEngine engine;
    engine.start(options(app, tempJournal(L"choice")), s);
    const auto lowered = [&] {
        Sleep(1500);
        app.play(Blast);
        const bool low = app.waitFor(isLow, 400);
        app.play(Speech);
        app.waitFor(isUser, 5000);
        return low;
    };
    if (elsewhere.empty()) std::puts("  only one output: the first check is skipped");
    else EXPECT(!lowered() && engine.view().empty(), "another output is chosen: this one is left alone");
    s.output = here;
    engine.apply(s);
    EXPECT(lowered(), "chosen: it is guarded");
    s.output = L"{0.0.0.00000000}.{not-connected}";
    engine.apply(s);
    EXPECT(lowered(), "the chosen one is not connected: all are guarded");
    s = {};
    s.focus = {L"other.exe"};
    engine.apply(s);
    EXPECT(!lowered(), "another app is chosen: this one is left alone");
    s.focus.insert(L"e2e.exe");
    engine.apply(s);
    EXPECT(lowered(), "chosen: it is guarded");
    if (!elsewhere.empty()) {
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 400), "while it is turned down (%.4f)", app.level());
        s.output = elsewhere;
        engine.apply(s);
        EXPECT(app.waitFor(isUser, 1000), "choosing another output gives the volume back (%.4f)", app.level());
        app.play(Speech);
        s.output.clear();
        engine.apply(s);
        Sleep(1500);
    }
    const auto playing = [&] { return std::ranges::any_of(engine.view(), &AppView::playing); };
    EXPECT(playing(), "it is listed as playing");
    app.close();
    Sleep(1500);
    EXPECT(!playing(), "and no longer once it is closed");
}

// A program that is started again is a new process, and has nothing in the mixer until it plays something.
void found() {
    struct Start {
        std::wstring name;
        Mapping map{name};
        std::unique_ptr<Process> process;
        explicit Start(int i) : name(L"ae_e2e_found_" + std::to_wstring(i)) {
            map.shared->sound = Wait;
            process = std::make_unique<Process>(L"player " + name);
        }
    };
    std::vector<std::unique_ptr<Start>> starts;
    EngineOptions o;
    o.journalPath = tempJournal(L"found");
    o.calibrationDb = kCalibrationDb;
    for (int i = 0; i < 9; ++i) {
        starts.push_back(std::make_unique<Start>(i));
        o.onlyPids.push_back(starts.back()->process->pid);
    }
    AudioEngine engine;
    engine.start(o, voice());
    Sleep(1500);
    EXPECT(engine.view().empty(), "nothing is listed before it plays");
    double slowest = 0, longest = 0;
    int guarded = 0;
    const auto until = [&](size_t rows) {
        const double from = nowMs();
        while (engine.view().size() != rows && nowMs() - from < 40000) Sleep(5);
        return nowMs() - from;
    };
    const auto play = [](Start& start) {
        start.map.shared->sound = Speech;
        while (!start.map.shared->started) Sleep(1);
    };
    for (size_t i = 0; i < 5; ++i) {
        play(*starts[i]);
        slowest = std::max(slowest, until(1));
        guarded += viewOf(engine).profile == Profile::Voice;
        starts[i]->process->kill();
        longest = std::max(longest, until(0));
    }
    EXPECT(slowest < 500 && guarded == 5, "each new process is listed as guarded (%d of 5) after %.0f ms at most", guarded, slowest);
    EXPECT(longest < 1000, "and gone from the list %.0f ms after it is closed, at most", longest);
    for (size_t i = 5; i < 9; ++i) starts[i]->map.shared->sound = Speech;  // as Discord does, which has several
    for (size_t i = 5; i < 9; ++i) play(*starts[i]);
    slowest = until(4);
    EXPECT(slowest < 500, "four that start at the same time are all listed after %.0f ms", slowest);
    for (size_t i = 5; i < 9; ++i) starts[i]->process->kill();
    longest = until(0);
    EXPECT(longest < 1000, "and gone after %.0f ms", longest);
}

// Windows does not say which program an entry belongs to that several may use. Xbox Game Bar has one.
void shared() {
    App app(L"ae_e2e_shared");
    app.volume->SetMasterVolume(kUserVolume, nullptr);
    const auto listed = [](const AudioEngine& engine) {
        const auto all = engine.view();
        return all.size() == 1 ? all.front() : AppView{L"nothing, or more than one"};
    };
    {
        AudioEngine engine;
        engine.start(options(app, tempJournal(L"shared")), voice());
        Sleep(1200);
        const auto v = listed(engine);
        EXPECT(v.exe == L"e2e.exe" && v.path.starts_with(L"\\Device\\") && v.path.ends_with(L"\\e2e.exe"), "it goes by the name of its program (%ls, %ls)",
               v.exe.c_str(), v.path.c_str());
        EXPECT(v.mode == Mode::Voice && v.profile == Profile::Voice, "and gets the mode chosen for that program");
        app.play(Blast);
        EXPECT(app.waitFor(isLow, 100), "a blast is lowered (%.4f)", app.level());
        app.play(Speech);
        EXPECT(app.waitFor(isUser, 5000), "the volume comes back (%.3f)", app.level());
    }
    Mapping map(L"ae_e2e_shared_too");
    map.shared->sound = Speech;
    Process other(L"player ae_e2e_shared_too");  // joins the same entry
    for (int i = 0; i < 300 && !map.shared->started; ++i) Sleep(10);
    const auto afterwards = options(app, tempJournal(L"shared_ended"));
    app.process.reset();  // Windows can name an ended program for as long as somebody holds on to it
    Sleep(300);
    AudioEngine engine;
    engine.start(afterwards, voice());
    Sleep(1200);
    const auto v = listed(engine);
    EXPECT(v.exe.empty() && v.path.empty(), "without its program it has no name, not a wrong one ('%ls', '%ls')", v.exe.c_str(), v.path.c_str());
}

int wmain(int argc, wchar_t** argv) {
    MUST(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const std::wstring first = argc > 1 ? argv[1] : L"";
    if (first == L"player") return player(argv[2]);
    if (first == L"recorder" && argc > 2 && std::wstring(argv[2]).starts_with(L"ae_")) return recorder(argv[2]);
    if (first == L"engine") return engineProcess(DWORD(_wtoi(argv[2])), argv[3], argc > 4);
    setvbuf(stdout, nullptr, _IONBF, 0);
    timeBeginPeriod(1);

    const std::pair<const wchar_t*, void (*)()> all[] = {
        {L"latency", [] { latency(L"latency", true, true, kWorstLeakMs, 12); }},
        {L"game", [] { latency(L"game", true, true, 35, 6, false, Mode::Game); }},
        {L"media", [] { latency(L"media", true, true, 35, 6, false, Mode::Media); }},
        {L"notaps", [] { latency(L"notaps", false, true, kWorstLeakMs, 5); }},
        {L"nocapture", [] { latency(L"nocapture", true, false, 75, 5); }},
        {L"busy", [] { latency(L"busy", true, true, kWorstLeakMs + 10, 6, true); }},
        {L"recorder", [] { company(L"recorder", L"recorder ", true); }},
        {L"talk", [] { company(L"talk", L"player ", true); }},
        {L"hum", [] { company(L"hum", L"player ", false, Hum); }},
        {L"deaf", deaf}, {L"music", music},
        {L"mute", mute}, {L"user", user}, {L"restart", restart}, {L"crash", crash}, {L"program", program}, {L"single", single}, {L"cost", cost},
        {L"delay", delay}, {L"delayuser", delayUser}, {L"delayfaults", delayFaults}, {L"delayodd", delayOdd}, {L"delayapps", delayApps},
        {L"learn", learn}, {L"choice", choice}, {L"shared", shared}, {L"found", found}, {L"pings", pings}, {L"word", word},
        {L"delaycrash", delayCrash}, {L"delayprogram", delayProgram}, {L"delaylong", delayLong}};
    int ran = 0;
    for (auto& [name, run] : all) {
        if (argc > 1 && std::none_of(argv + 1, argv + argc, [&](auto a) { return !wcscmp(a, name); })) continue;
        std::printf("%ls\n", name);
        run();
        ++ran;
    }
    std::error_code ignored;
    std::filesystem::remove_all(std::filesystem::temp_directory_path() / (L"ae-e2e-" + std::to_wstring(GetCurrentProcessId())), ignored);
    if (!ran) return std::puts("no such test"), 1;
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
