// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/relay.h"

#include <avrt.h>
#include <endpointvolume.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#include "core/lookahead.h"
#include "engine/tap.h"

namespace ae {
namespace {
constexpr double kSettleMs = 100;   // after a volume change, until its old sound has come through
constexpr double kCushionMs = 10;   // queued ahead, against hiccups
constexpr double kSurplusMs = 10;   // more than this too much in the queue is dropped in a quiet moment,
constexpr double kFarTooMuchMs = 40;  // and more than this at any moment
constexpr double kCheckQueueMs = 1000;
constexpr REFERENCE_TIME kPlayBuffer = 2'000'000;  // 200 ms, hardly ever more than the cushion in use
constexpr double kQuietDb = -60;
constexpr DWORD kOpenTimeoutMs = 3000, kStopTimeoutMs = 100;

std::atomic<int> threads{0};

// The same program gets the same session each time, so Windows remembers its volume.
GUID sessionFor(const std::wstring& exe) {
    uint64_t h[2] = {14695981039346656037ull, 1099511628211ull};
    for (const wchar_t c : L"anti-earrape " + exe)
        for (auto& x : h) x = (x ^ c) * 1099511628211ull + 1;
    GUID id;
    static_assert(sizeof id == sizeof h);
    std::memcpy(&id, h, sizeof id);
    return id;
}
}  // namespace

struct Relay::Core {
    Options options;
    Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle silent{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<bool> stop{false};

    std::mutex mutex;  // guards everything up to the next comment
    Status status;
    std::optional<Detector> start, finished;
    double fraction = 1, userVolume = 1;
    std::optional<Tuning> tuning;
    std::optional<Memory> memory;
    std::vector<std::pair<Answer, bool>> answers;
    ComPtr<IAudioMeterInformation> meter;
    ComPtr<ISimpleAudioVolume> volume;

    // The relay's thread only.
    ComPtr<IAudioClient> in, out;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    Handle packet{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::optional<LookAhead> ahead;
    double undo = 1, playFrom = 0;
    double impossibleSince = 0, lastImpossible = -1e9;
    UINT32 room = 0, least = UINT32_MAX, surplus = 0;
    double queueCheckAt = 0;
    std::vector<float> sound;

    UINT32 frames(double ms) const { return UINT32(ms * options.rate / 1000); }
    void setPhase(Phase phase) {
        {
            std::lock_guard lock(mutex);
            status.phase = phase;
            status.progressAt = nowMs();
        }
        SetEvent(options.engine->event());
    }

    void run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task = 0;
        const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        _controlfp_s(nullptr, _DN_FLUSH, _MCW_DN);

        const bool good = open();
        if (good) setPhase(Phase::Ready);
        const bool broke = !good || !loop();
        if (out) out->Stop();
        {
            std::lock_guard lock(mutex);
            if (ahead) finished = ahead->detector();
            if (broke) status.phase = Phase::Failed;
            meter.Reset();
            volume.Reset();
        }
        SetEvent(silent.get());
        if (broke) SetEvent(options.engine->event());

        if (in) in->Stop();
        capture.Reset();
        render.Reset();
        in.Reset();
        out.Reset();
        options.device.Reset();
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        if (SUCCEEDED(com)) CoUninitialize();
    }

    bool open() {
        const WAVEFORMATEX format = stereoFloat(options.rate);
        const GUID session = sessionFor(options.exe);
        ComPtr<IAudioSessionControl> control;
        ComPtr<IAudioSessionControl2> control2;
        if (FAILED(options.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(out.GetAddressOf()))) ||
            FAILED(out->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                   kPlayBuffer, 0, &format, &session)) ||
            FAILED(out->GetBufferSize(&room)) || FAILED(out->GetService(IID_PPV_ARGS(&render))) ||
            FAILED(out->GetService(IID_PPV_ARGS(&control))) || FAILED(control.As(&control2)))
            return false;
        // Windows turns other programs down during calls. This is the call.
        control2->SetDuckingPreference(TRUE);
        // The app's own slider says how loud it is. Do not come back at what
        // someone, or some program, once set this one to.
        ComPtr<ISimpleAudioVolume> own;
        if (SUCCEEDED(control.As(&own))) {
            own->SetMasterVolume(1, nullptr);
            own->SetMute(FALSE, nullptr);
        }
        const std::wstring name = L"Anti-Earrape (" + options.exe.substr(0, options.exe.rfind(L'.')) + L")";
        control->SetDisplayName(name.c_str(), nullptr);

        const auto inbox = std::make_shared<Inbox>();
        if (!requestTap(options.pid, inbox, 1)) return false;
        const HANDLE waits[] = {wake.get(), inbox->event()};
        const double until = nowMs() + kOpenTimeoutMs;
        while (!in) {
            if (stop || nowMs() > until) return false;
            WaitForMultipleObjects(2, waits, FALSE, 100);
            for (auto& m : inbox->take()) {
                if (FAILED(m.result) || !m.client) return false;
                in = std::move(m.client);
            }
        }
        if (FAILED(in->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                  kCaptureBuffer, 0, &format, nullptr)) ||
            FAILED(in->SetEventHandle(packet.get())) || FAILED(in->GetService(IID_PPV_ARGS(&capture))) || FAILED(in->Start()))
            return false;
        std::lock_guard lock(mutex);
        return SUCCEEDED(control.As(&meter)) && SUCCEEDED(control.As(&volume));
    }

    bool loop() {
        const HANDLE waits[] = {wake.get(), packet.get()};
        while (!stop) {
            WaitForMultipleObjects(2, waits, FALSE, 20);
            const RelayFault fault = options.fault ? options.fault->load() : RelayFault::None;
            while (options.fault && *options.fault == RelayFault::Hangs) Sleep(5);
            const double now = nowMs();
            if (!takeRequests(now)) return false;

            UINT32 n = 0;
            HRESULT hr;
            bool any = false;
            while (SUCCEEDED(hr = capture->GetNextPacketSize(&n)) && n) {
                BYTE* data = nullptr;
                DWORD flags = 0;
                if (FAILED(hr = capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
                const auto* x = reinterpret_cast<const float*>(data);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT || now < playFrom || fault == RelayFault::Deaf) sound.assign(size_t(n) * 2, 0.f);
                else sound.assign(x, x + size_t(n) * 2);
                capture->ReleaseBuffer(n);
                any = true;
                if (ahead && !play(now, n)) return false;
            }
            if (FAILED(hr) || fault == RelayFault::Breaks) return false;
            if (ahead && !any) ahead->idle(now);
            publish(now);
        }
        return true;
    }

    bool takeRequests(double now) {
        bool begin = false;
        {
            std::lock_guard lock(mutex);
            if (start) {
                ahead.emplace(*start, options.rate, options.calibrationDb, userVolume);
                undo = 1 / fraction;
                playFrom = now + kSettleMs;
                start.reset();
                status.phase = Phase::Playing;
                begin = true;
            }
            if (tuning && ahead) ahead->detector().setTuning(*tuning);
            tuning.reset();
            if (memory && ahead) ahead->detector().setMemory(*memory);
            memory.reset();
            if (ahead)
                for (const auto& [answer, sure] : answers) ahead->detector().teach(now, answer, sure);
            answers.clear();
        }
        return !begin || SUCCEEDED(out->Start());
    }

    bool play(double now, UINT32 n) {
        float peak = 0;
        for (float& x : sound) {
            x = float(x * undo);
            peak = std::max(peak, std::fabs(x));
        }
        const double peakDb = ampToDb(peak) + options.calibrationDb;
        if (!ahead->process(now, sound.data(), n)) {
            if (now - lastImpossible > kSettleMs) impossibleSince = now;
            lastImpossible = now;
        } else {
            std::lock_guard lock(mutex);
            status.peakDb = std::max(status.peakDb, peakDb);
        }
        return write(now, n, peakDb < kQuietDb);
    }

    // What arrives and what is played keep the same time, so the queue only
    // changes when something hiccups. Too long a queue means too much delay.
    bool write(double now, UINT32 n, bool quiet) {
        UINT32 queued = 0;
        if (FAILED(out->GetCurrentPadding(&queued))) return false;
        if (queued == 0) {
            if (!put(nullptr, frames(kCushionMs))) return false;
            queued = frames(kCushionMs);
        }
        least = std::min(least, queued);
        if (now >= queueCheckAt) {
            surplus = least != UINT32_MAX && least > frames(kCushionMs + kSurplusMs) ? least - frames(kCushionMs) : 0;
            least = UINT32_MAX;
            queueCheckAt = now + kCheckQueueMs;
        }
        UINT32 skip = quiet || surplus > frames(kFarTooMuchMs) ? std::min(surplus, n) : 0;
        surplus -= skip;
        if (queued + n - skip > room) skip = n;  // it does not even fit
        return put(sound.data() + size_t(skip) * 2, n - skip);
    }

    bool put(const float* x, UINT32 n) {
        BYTE* data = nullptr;
        if (n == 0) return true;
        if (FAILED(render->GetBuffer(n, &data))) return false;
        if (x) std::memcpy(data, x, size_t(n) * 8);
        return SUCCEEDED(render->ReleaseBuffer(n, x ? 0 : AUDCLNT_BUFFERFLAGS_SILENT));
    }

    void publish(double now) {
        bool news = false;
        {
            std::lock_guard lock(mutex);
            status.progressAt = now;
            if (!ahead) return;
            status.impossibleMs = now - lastImpossible <= kSettleMs ? now - impossibleSince : 0;
            news = std::exchange(status.state, ahead->detector().state()) != status.state;
            status.levelDb = ahead->levelDb();
            status.thresholdDb = ahead->detector().threshold();
            status.memory = ahead->detector().memory();
            status.heardMs = ahead->detector().heardMs();
            status.missed = ahead->detector().letThrough(now);
            if (const auto c = ahead->detector().takeCatch()) status.catches.push_back(*c), news = true;
        }
        if (news) SetEvent(options.engine->event());
    }
};

Relay::Relay(Options options) : core_(std::make_shared<Core>()) {
    core_->options = std::move(options);
    core_->status.progressAt = nowMs();
    ++threads;
    // The thread keeps what it needs alive, so nobody ever has to wait for it.
    std::thread([core = core_]() mutable {
        core->run();
        core.reset();
        --threads;
    }).detach();
}

Relay::~Relay() { stop(); }

void Relay::play(const Detector& detector, double fraction, double userVolume) {
    {
        std::lock_guard lock(core_->mutex);
        core_->start = detector;
        core_->fraction = fraction;
        core_->userVolume = userVolume;
    }
    SetEvent(core_->wake.get());
}

void Relay::setTuning(const Tuning& tuning) {
    std::lock_guard lock(core_->mutex);
    core_->tuning = tuning;
}

void Relay::teach(Answer answer, bool sure) {
    std::lock_guard lock(core_->mutex);
    core_->answers.push_back({answer, sure});
}

void Relay::setMemory(const Memory& memory) {
    std::lock_guard lock(core_->mutex);
    core_->memory = memory;
}

Relay::Status Relay::status() {
    std::lock_guard lock(core_->mutex);
    Status s = core_->status;
    core_->status.peakDb = kSilenceDb;
    core_->status.catches.clear();
    return s;
}

double Relay::playedDb() const {
    ComPtr<IAudioMeterInformation> meter;
    ComPtr<ISimpleAudioVolume> volume;
    {
        std::lock_guard lock(core_->mutex);
        meter = core_->meter;
        volume = core_->volume;
    }
    float peak = 0, level = 0;
    if (!meter || FAILED(meter->GetPeakValue(&peak)) || FAILED(volume->GetMasterVolume(&level))) return kSilenceDb;
    return ampToDb(peak) + ampToDb(level) + core_->options.calibrationDb;
}

std::optional<Detector> Relay::stop() {
    core_->stop = true;
    SetEvent(core_->wake.get());
    if (WaitForSingleObject(core_->silent.get(), kStopTimeoutMs) != WAIT_OBJECT_0) return std::nullopt;
    std::lock_guard lock(core_->mutex);
    return core_->finished;
}

void Relay::waitForAll(DWORD ms) {
    for (const double until = nowMs() + ms; threads > 0 && nowMs() < until;) Sleep(1);
}

}  // namespace ae
