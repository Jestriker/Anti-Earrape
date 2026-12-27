// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
//
// End-to-end tests against the real Windows audio engine. Everything played is
// scaled to -60 dB, so nothing is audible, and the engine under test is limited
// to this program's own player process: no other app's volume is ever touched.
//
// Usage: e2e [scenario...]   (needs an active output device; not run in CI)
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
#include "engine/journal_store.h"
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

enum Sound : LONG { Speech, Blast, Quiet, Quit, SofterBlast, Hum, Clicks, Tone, Music };
struct Shared {
    volatile LONG sound;
    volatile LONG offset;  // start the next sound this many samples into a buffer
    volatile LONG started;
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

// An output nobody is listening to, if there is one.
ComPtr<IMMDevice> testDevice() {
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
        device->GetId(&raw);
        if (takeString(raw) != usual) return device;
    }
    return fallback;
}

int player(const std::wstring& name) {
    Mapping map(name);
    sig::Signal clicks = sig::silence(1000);  // full scale on the peak meter, yet hardly any loudness
    const sig::Signal click = sig::sine(1000, 1, 1);
    for (size_t i = 0; i < clicks.size(); i += sig::ms(100)) std::copy(click.begin(), click.end(), clicks.begin() + i);
    sig::Signal softer = sig::blast(1000);  // stays 4 dB below full scale
    for (float& x : softer) x *= 0.6f;
    const sig::Signal sounds[] = {sig::speech(3000, 0.35), sig::blast(1000), sig::silence(1000), {}, softer, sig::sine(220, 0.32, 1000), clicks, sig::sine(1000, 1, 1000), sig::loudMusic(4000, 1.0)};
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    MUST(testDevice()->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())));
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, sig::kRate, sig::kRate * 8, 8, 32, 0};
    MUST(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            200000, 0, &f, nullptr));
    Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    client->SetEventHandle(event.get());
    MUST(client->GetService(IID_PPV_ARGS(&render)));
    UINT32 size = 0;
    client->GetBufferSize(&size);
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
            if (i == change && next != Quit) { current = next; at = 0; }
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

    explicit App(std::wstring n, std::wstring r = L"player ") : name(std::move(n)), role(std::move(r)), map(name) { open(); }
    ~App() { if (volume) volume->SetMasterVolume(1, nullptr); }
    void open() {
        map.shared->sound = Speech;
        map.shared->started = 0;
        process = std::make_unique<Process>(role + name);
        for (int i = 0; i < 300 && !map.shared->started; ++i) Sleep(10);
        for (int i = 0; i < 100 && !find(); ++i) Sleep(20);
        if (!volume) { std::puts("the player has no audio session"); std::exit(5); }
    }
    bool find() {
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
            if (pid == process->pid) return SUCCEEDED(c.As(&volume));
        }
        return false;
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
            if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) return;
            for (UINT32 i = 0; keep && i < n; ++i)
                samples.push_back(flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0.f : reinterpret_cast<float*>(data)[size_t(i) * f->nChannels] / kScale);
            capture->ReleaseBuffer(n);
        }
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
    Sleep(3500);
    int missed = 0, touched = 0;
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
    }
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
    EXPECT(app.waitFor([](float v) { return near_(v, 0.3f); }, 100), "choosing 'leave alone' gives it back (%.3f)", app.level());
    engine.apply(voice());
    const double t0 = nowMs();
    const bool caught = app.waitFor(isLow, 1000);
    EXPECT(caught, "protection starts again in the middle of a blast (%.0f ms)", nowMs() - t0);
    off = voice();
    off.enabled = false;
    int stayed = 0;
    for (const int delay : {0, 0, 5, 10, 20, 40, 80, 300}) {
        Sleep(delay);
        engine.apply(off);
        app.waitFor([](float v) { return near_(v, 0.3f); }, 100);
        bool low = false;  // audio still in the pipe must not turn it down again
        for (int i = 0; i < 60; ++i, Sleep(4)) low |= isLow(app.level());
        stayed += !low;
        engine.apply(voice());
        app.waitFor(isLow, 1000);
    }
    EXPECT(stayed == 8, "switching protection off gives it back for good (%d of 8)", stayed);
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

int engineProcess(DWORD pid, const std::wstring& journal) {
    AudioEngine engine;
    EngineOptions o;
    o.journalPath = journal;
    o.onlyPids = {pid};
    o.calibrationDb = kCalibrationDb;
    engine.start(o, voice());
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
    const auto measure = [&](const char* what, double limit) {
        const auto c0 = cpu();
        Sleep(4000);
        const double percent = 100.0 * double(cpu() - c0) / (4.0 * mhz * 1e6);
        EXPECT(percent < limit, "%s: %.3f %% of one core", what, percent);
    };
    measure("while an app plays", 1.5);
    app.close();
    Sleep(6000);
    measure("while nothing plays", 0.05);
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
    o.deafPid = app.process->pid;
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

int wmain(int argc, wchar_t** argv) {
    MUST(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const std::wstring first = argc > 1 ? argv[1] : L"";
    if (first == L"player") return player(argv[2]);
    if (first == L"recorder" && argc > 2 && std::wstring(argv[2]).starts_with(L"ae_")) return recorder(argv[2]);
    if (first == L"engine") return engineProcess(DWORD(_wtoi(argv[2])), argv[3]);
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
        {L"mute", mute}, {L"user", user}, {L"restart", restart}, {L"crash", crash}, {L"program", program}, {L"cost", cost}};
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
