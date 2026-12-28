// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/audio_engine.h"

#include "engine/callbacks.h"

#include <avrt.h>
#include <endpointvolume.h>
#include <ksmedia.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/levels.h"
#include "engine/journal_store.h"
#include "engine/relay.h"
#include "engine/tap.h"

namespace ae {
namespace {

constexpr float kSameVolume = 0.0015f;
constexpr double kPassMs = 10;
constexpr double kPeriodicMs = 200, kViewingMs = 50;
constexpr double kHeardDb = -45;  // a meter above this means the app is making sound
constexpr int kEchoesNeeded = 6;
constexpr double kMetersSettleMs = 250;  // a meter holds its peaks, and a recorder hears everything a little late
// Windows tells us about new sounds. This is in case it does not, and takes some 8 ms of CPU.
constexpr double kViewingRescanMs = 1000, kPlayingRescanMs = 10000, kIdleRescanMs = 20000;
constexpr double kUnlikeDb = 6;   // a new process may be this much louder than what is known of its program
constexpr double kAssumedDb = -20;  // and of a program that was hardly heard, this is assumed
constexpr double kTapLingerMs = 5000, kTapRetryMs = 60000;
constexpr double kNever = 1e18;
constexpr size_t kMaxPending = 200;

// Delay mode. The app is held at a volume nobody can hear while a relay plays it.
constexpr double kHeldFraction = 0.00001;
constexpr double kRelayCheckMs = 300, kRelayStartMs = 5000, kRelayGiveUpMs = 500;
constexpr int kRelayMismatches = 3;         // checks in a row in which it did not play what the app does
constexpr double kRelayToleranceDb = 12;
constexpr double kRelayRetryMs = 60000, kAfterUserMs = 2000;
constexpr double kRelayLingerMs = 60000;    // or an app that pauses would lose its first word every time
constexpr double kPauseMs = 150, kPauseDb = -50, kPatienceMs = 3000;  // waits this long for a pause to switch over in
constexpr float kLeastHeldVolume = 0.01f;
constexpr double kSleptMs = 1000;           // the loop never takes that long unless the PC was asleep
constexpr double kBeatMs = 250;

constexpr double kAnswerMs = 600000;        // a catch longer ago than this is not what the user means
constexpr double kTellAboveDb = 8, kTellPauseMs = 10000;  // what is worth a line in the history

// `memory`, with what the user has said about the program according to `by`.
Memory told(Memory memory, const Memory& by) {
    memory.biasDb = by.biasDb;
    memory.crestDb = by.crestDb;
    return memory;
}

bool differs(float a, float b) { return std::fabs(a - b) > kSameVolume; }

// The session identifier looks like
//   {endpoint}|\Device\HarddiskVolume2\Path\App.exe%b{group}
// which gives the program without having to open its process. Only a session
// that several processes may use has "#" there, whoever it belongs to.
std::wstring programPath(const std::wstring& id, DWORD pid) {
    const auto bar = id.find(L'|');
    if (bar == id.npos) return {};
    const auto end = id.find(L"%b", bar);
    const std::wstring path = id.substr(bar + 1, end == id.npos ? end : end - bar - 1);
    return path == L"#" ? programOf(pid) : path;
}

bool isFloat(const WAVEFORMATEX* f) {
    if (f->wBitsPerSample != 32) return false;
    if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    return f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22 &&
           reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
}

std::map<DWORD, DWORD> parentProcesses() {
    std::map<DWORD, DWORD> parents;
    const Handle list(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{sizeof e};
    for (BOOL ok = list && Process32FirstW(list.get(), &e); ok; ok = Process32NextW(list.get(), &e))
        parents[e.th32ProcessID] = e.th32ParentProcessID;
    return parents;
}
bool descends(const std::map<DWORD, DWORD>& parents, DWORD pid, DWORD from) {
    for (int depth = 0; depth < 20; ++depth) {
        const auto it = parents.find(pid);
        if (it == parents.end() || it->second == 0) return false;
        if ((pid = it->second) == from) return true;
    }
    return false;
}

float currentVolume(ISimpleAudioVolume* v, float fallback) {
    float x = fallback;
    return SUCCEEDED(v->GetMasterVolume(&x)) ? x : fallback;
}

struct Endpoint;

struct Session {
    uint64_t key = 0;
    DWORD pid = 0;
    std::string id;
    std::wstring instance;
    ComPtr<IAudioSessionControl> control;
    ComPtr<ISimpleAudioVolume> volume;
    ComPtr<IAudioMeterInformation> meter;
    ComPtr<SessionEvents> events;
    Endpoint* endpoint = nullptr;
    bool active = false;
    bool userMuted = false;
    float userVolume = 1;  // what the user wants
    float applied = 1;     // what we last set or saw
    double peakDb = kSilenceDb;

    bool audible() const { return active && !userMuted && userVolume > 0.0001f; }
    bool lowered() const { return applied < userVolume && differs(applied, userVolume); }
};

struct App {
    DWORD pid = 0;
    std::wstring exe, path;
    Mode mode = Mode::Auto;
    Detector detector;

    ComPtr<IAudioClient> tapClient;
    ComPtr<IAudioCaptureClient> tap;
    LevelMeter tapMeter;
    uint64_t tapKey = 0;
    bool tapPending = false;
    double tapRetryAt = 0;
    double lastPlaying = -1e9;
    double lastTapSound = -1e9;
    int tapMisses = 0;
    double levelDb = kSilenceDb;
    double lastMeterFeed = -1e9;

    std::unique_ptr<Relay> relay;  // delay mode
    Endpoint* relayOn = nullptr;
    bool held = false;             // at a whisper, the relay plays it
    double relayAt = 0;            // since when it is there, or held
    double relayRetryAt = 0, relayPause = kRelayRetryMs;
    double noisyAt = 0;            // when it was last heard while waiting for a pause
    double meterReadAt = 0, relayCheckAt = 0, relayPeakDb = kSilenceDb, meterPeakDb = kSilenceDb;
    int relayMismatches = 0;
    State relayState = State::Idle;
    double relayThresholdDb = 0;
    Memory relayMemory;
    double relayHeardMs = 0;
    std::optional<Catch> relayMissed;

    double caughtAt = -1e9;        // when the last catch ended
    double missedAt = -1e9;        // when something was last reported as let through
    double assumedDb = 0;          // its normal loudness going by the program's last process, 0 if there was none
    bool taught = false;           // the user has said something about this process
    std::optional<Memory> asked;   // the relay was told, and this is what it knew before

    State state() const { return held ? relayState : detector.state(); }
    const Memory& memory() const { return held ? relayMemory : detector.memory(); }
    double heardMs() const { return held ? relayHeardMs : detector.heardMs(); }
    std::optional<Catch> letThrough(double now) const { return held ? relayMissed : detector.letThrough(now); }
    int echoes = 0;         // checks in a row in which its meter only copied another app
    double lastEchoCheck = -1e9;
    bool recorder = false;  // listens to the output instead of playing something
};

struct Endpoint {
    std::wstring id;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<SessionCreated> created;

    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    Handle event;
    LevelMeter meter;
    MixWatch watch;
    int channels = 2;
    double rate = 48000;
    bool running = false;
    int failures = 0;
    double retryAt = 0;
    bool wanted = false;
    bool broken = false;  // Windows dropped it: open it again from scratch
    bool guarded = true;  // if not, it is only open to give back what a crash left turned down
};

Journal withPending(const std::vector<JournalEntry>& pending) {
    Journal j;
    j.entries = pending;
    return j;
}

}  // namespace

// ================================================================ engine

class AudioEngine::Impl {
public:
    void start(EngineOptions options, EngineSettings settings) {
        options_ = std::move(options);
        settings_ = std::move(settings);
        for (auto& [exe, memory] : options_.learned) learned_[exe].memory = memory;
        inbox_ = std::make_shared<Inbox>();
        Handle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        thread_ = std::thread([this, r = ready.get()] { run(r); });
        WaitForSingleObject(ready.get(), INFINITE);
    }
    void stop() {
        if (!thread_.joinable()) return;
        stop_ = true;
        SetEvent(inbox_->event());
        thread_.join();
    }
    void apply(EngineSettings settings) {
        {
            std::lock_guard lock(mutex_);
            nextSettings_ = std::move(settings);
        }
        SetEvent(inbox_->event());
    }
    void restoreAll() {
        restore_ = true;
        SetEvent(inbox_->event());
    }
    void teach(Answer answer) {
        {
            std::lock_guard lock(mutex_);
            answers_.push_back(answer);
        }
        SetEvent(inbox_->event());
    }
    void forgetLearned() {
        forget_ = true;
        SetEvent(inbox_->event());
    }
    Memories learned() const {
        std::lock_guard lock(mutex_);
        Memories out;
        for (auto& [exe, known] : learned_) out[exe] = known.memory;
        return out;
    }
    void setViewing(bool viewing) {
        viewing_ = viewing;
        SetEvent(inbox_->event());
    }
    std::vector<AppView> view() const {
        std::lock_guard lock(mutex_);
        return view_;
    }

private:
    // ------------------------------------------------------------ main loop
    void run(HANDLE ready) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task = 0;
        const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        _controlfp_s(nullptr, _DN_FLUSH, _MCW_DN);

        store_ = std::make_unique<JournalStore>(options_.journalPath, options_.onSaveFailing);
        const Journal old = store_->load();
        cleanStart_ = old.clean;
        for (const auto& e : old.entries)
            if (e.lowered || !old.clean) remember(e);

        connect();
        SetEvent(ready);

        double nextPeriodic = 0, rescannedAt = nowMs();
        while (!stop_) {
            const double before = std::exchange(now_, nowMs());
            slept_ = now_ - before > kSleptMs;
            handleRequests();
            handleMessages();
            for (auto& ep : endpoints_)
                if (ep->running) drainEndpoint(*ep);
            for (auto& [pid, app] : apps_) {
                watchRelay(*app);
                if (app->held) continue;
                drainTap(*app);
                feedMeterWhileLowered(*app);
                app->detector.update(now_);
                applyGain(*app);
                report(*app);
            }
            if (now_ >= nextPeriodic) {
                nextPeriodic = now_ + (viewing_ ? kViewingMs : kPeriodicMs);
                periodic();
            }
            if (now_ - rescannedAt >= rescanEvery() || now_ >= rebuildAt_) {
                rescannedAt = now_;
                refreshDevices();
            }
            manageStreams();
            saveJournal();
            beat();
            wait();  // last, so that apps already playing are watched right away
        }

        inbox_->close();
        for (auto& [pid, app] : apps_) {
            dropRelay(*app);
            app->detector.release(now_);
            applyGain(*app);
            keepLearned(*app);
        }
        beat();
        saveJournal(true);
        store_->flush();
        disconnect();
        Relay::waitForAll(500);
        store_.reset();
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        if (SUCCEEDED(com)) CoUninitialize();
    }

    double rescanEvery() const { return viewing_ ? kViewingRescanMs : playing_ ? kPlayingRescanMs : kIdleRescanMs; }

    void wait() {
        HANDLE handles[MAXIMUM_WAIT_OBJECTS];
        DWORD n = 0;
        handles[n++] = inbox_->event();
        bool running = false, polling = false, lowered = false, recording = false, relaying = false;
        for (auto& ep : endpoints_) {
            if (ep->running && n < MAXIMUM_WAIT_OBJECTS - 1) {
                handles[n++] = ep->event.get();
                running = true;
            } else if (ep->wanted) {
                polling = true;
            }
        }
        for (auto& [pid, app] : apps_) {
            lowered |= !app->held && app->detector.active();
            recording |= app->recorder && now_ - app->lastPlaying < 1000;
            relaying |= app->relay != nullptr;
        }
        DWORD timeout = DWORD(rescanEvery());
        if (polling) {  // no capture on this device: look at the meters on a timer
            if (!timer_)
                timer_ = Handle(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
            LARGE_INTEGER due;
            due.QuadPart = -50'000;  // 5 ms
            if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) handles[n++] = timer_.get();
            timeout = 10;
        } else if (lowered) {
            timeout = DWORD(kPassMs);
        } else if (running || lowered_ || playing_ || changed_) {  // the last three: periodic() has yet to report it
            timeout = DWORD(viewing_ ? kViewingMs : kPeriodicMs);
        } else if (recording) {
            timeout = 1000;  // in case it starts to play something itself
        }
        if (relaying) timeout = std::min(timeout, DWORD(viewing_ ? kViewingMs : kRelayCheckMs / 3));
        if (rebuildAt_ < kNever) timeout = std::min(timeout, DWORD(std::clamp(rebuildAt_ - nowMs(), 0.0, 1000.0)));
        WaitForMultipleObjects(n, handles, FALSE, timeout);
    }

    void handleRequests() {
        std::optional<EngineSettings> next;
        std::vector<Answer> answers;
        {
            std::lock_guard lock(mutex_);
            next = std::exchange(nextSettings_, std::nullopt);
            answers.swap(answers_);
        }
        if (next) {
            const bool elsewhere = next->output != settings_.output;
            settings_ = std::move(*next);
            if (elsewhere) refreshDevices();
            for (auto& [pid, app] : apps_) configure(*app);
        }
        for (const Answer answer : answers) learnFrom(answer);
        if (forget_.exchange(false)) {
            for (auto& [pid, app] : apps_) {
                app->assumedDb = 0;
                app->taught = false;
                app->asked.reset();
                configure(*app);
                setMemory(*app, {});
            }
            std::lock_guard lock(mutex_);
            learned_.clear();
        }
        if (restore_.exchange(false))
            for (auto& [pid, app] : apps_) {
                dropRelay(*app);
                app->relayRetryAt = now_ + kRelayRetryMs;
                if (app->detector.active()) app->detector.teach(now_, Answer::Wrong, false);
                app->detector.yield(now_);
                applyGain(*app);
            }
    }

    // ------------------------------------------------------------ devices and sessions
    void connect() {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)))) {
            rebuildSoon(1000);
            return;
        }
        deviceEvents_ = Microsoft::WRL::Make<DeviceEvents>(inbox_);
        enumerator_->RegisterEndpointNotificationCallback(deviceEvents_.Get());
        now_ = nowMs();
        refreshDevices();
    }

    void disconnect() {
        for (auto& [pid, app] : apps_) closeTap(*app);
        while (!sessions_.empty()) forget(sessions_.begin()->first);
        for (auto& ep : endpoints_) closeEndpoint(*ep);
        endpoints_.clear();
        if (enumerator_ && deviceEvents_) enumerator_->UnregisterEndpointNotificationCallback(deviceEvents_.Get());
        deviceEvents_.Reset();
        enumerator_.Reset();
    }

    void rebuildSoon(double delayMs) { rebuildAt_ = std::min(rebuildAt_, nowMs() + delayMs); }

    void refreshDevices() {
        rebuildAt_ = kNever;
        dropEndpoints([](const Endpoint& ep) { return ep.broken; });
        ComPtr<IMMDeviceCollection> devices;
        if (!enumerator_) return connect();
        if (FAILED(enumerator_->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) return rebuildSoon(1000);
        std::map<std::wstring, ComPtr<IMMDevice>> present;
        UINT count = 0;
        devices->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            LPWSTR raw = nullptr;
            if (FAILED(devices->Item(i, &device)) || FAILED(device->GetId(&raw))) continue;
            present[takeString(raw)] = std::move(device);
        }
        // The user's choice, unless it is unplugged: then rather all than none.
        const bool chosen = present.contains(settings_.output);
        const auto guards = [&](const std::wstring& id) { return !chosen || id == settings_.output; };
        for (auto& [id, device] : present) {
            if (!guards(id)) continue;
            if (Endpoint* known = findEndpoint(id)) {
                known->guarded = true;
                scanSessions(*known);
            } else {
                openEndpoint(id, device, true);
            }
        }
        dropEndpoints([&](const Endpoint& ep) {
            return !present.contains(ep.id) || (!guards(ep.id) && (ep.guarded || !owes(ep.id)));
        });
        for (auto& [id, device] : present) {
            if (guards(id) || !owes(id)) continue;
            if (Endpoint* known = findEndpoint(id)) scanSessions(*known);
            else openEndpoint(id, device, false);
        }
        settlePending();
    }

    // Is there an app on this output that may still be turned down?
    bool owes(const std::wstring& endpoint) const {
        const std::string id = toUtf8(endpoint);
        return std::ranges::any_of(pending_, [&](const JournalEntry& e) { return e.id.starts_with(id); });
    }

    template <class F>
    void dropEndpoints(F unwanted) {
        std::erase_if(endpoints_, [&](auto& ep) {
            if (!unwanted(*ep)) return false;
            std::vector<uint64_t> gone;
            for (auto& [key, s] : sessions_)
                if (s->endpoint == ep.get()) gone.push_back(key);
            for (auto key : gone) forget(key);
            closeEndpoint(*ep);
            return true;
        });
    }

    Endpoint* findEndpoint(const std::wstring& id) {
        for (auto& ep : endpoints_)
            if (ep->id == id) return ep.get();
        return nullptr;
    }

    void openEndpoint(std::wstring id, ComPtr<IMMDevice> device, bool guarded) {
        auto ep = std::make_unique<Endpoint>();
        ep->guarded = guarded;
        ep->id = std::move(id);
        ep->device = std::move(device);
        if (FAILED(ep->device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(ep->manager.GetAddressOf()))))
            return;
        ep->created = Microsoft::WRL::Make<SessionCreated>(inbox_, ep->id);
        ep->manager->RegisterSessionNotification(ep->created.Get());
        endpoints_.push_back(std::move(ep));
        scanSessions(*endpoints_.back());
    }

    void closeEndpoint(Endpoint& ep) {
        closeCapture(ep);
        if (ep.manager && ep.created) ep.manager->UnregisterSessionNotification(ep.created.Get());
        ep.created.Reset();
        ep.manager.Reset();
    }

    void scanSessions(Endpoint& ep) {
        ComPtr<IAudioSessionEnumerator> list;
        int count = 0;
        // Windows only starts sending session notifications after this enumeration.
        if (FAILED(ep.manager->GetSessionEnumerator(&list)) || FAILED(list->GetCount(&count))) {
            ep.broken = true;  // the Windows audio service was restarted
            return rebuildSoon(1000);
        }
        for (int i = 0; i < count; ++i) {
            ComPtr<IAudioSessionControl> control;
            if (SUCCEEDED(list->GetSession(i, &control))) addSession(ep, std::move(control));
        }
    }

    void addSession(Endpoint& ep, ComPtr<IAudioSessionControl> control) {
        ComPtr<IAudioSessionControl2> c2;
        AudioSessionState state = AudioSessionStateExpired;
        LPWSTR rawId = nullptr, rawInstance = nullptr;
        if (FAILED(control.As(&c2)) || c2->IsSystemSoundsSession() == S_OK || FAILED(control->GetState(&state)) ||
            state == AudioSessionStateExpired)
            return;
        auto s = std::make_unique<Session>();
        const HRESULT pidResult = c2->GetProcessId(&s->pid);  // succeeds with a note for multi-process sessions
        if (FAILED(pidResult) || s->pid == 0 || s->pid == GetCurrentProcessId()) return;
        if (const auto& only = options_.onlyPids; !only.empty() && std::ranges::find(only, s->pid) == only.end()) return;
        if (FAILED(c2->GetSessionInstanceIdentifier(&rawInstance))) return;
        s->instance = takeString(rawInstance);
        for (auto& [key, known] : sessions_)
            if (known->instance == s->instance) return;
        if (FAILED(c2->GetSessionIdentifier(&rawId))) return;
        const std::wstring id = takeString(rawId);
        s->id = toUtf8(id);
        if (FAILED(control.As(&s->volume)) || FAILED(control.As(&s->meter))) return;

        BOOL muted = FALSE;
        s->volume->GetMute(&muted);
        s->userMuted = muted != FALSE;
        s->userVolume = s->applied = currentVolume(s->volume.Get(), 1);
        if (!ep.guarded) return restoreIfLeftLowered(*s);
        s->active = state == AudioSessionStateActive;
        s->endpoint = &ep;
        s->key = ++lastKey_;
        s->control = std::move(control);
        s->events = Microsoft::WRL::Make<SessionEvents>(inbox_, s->key);
        s->control->RegisterAudioSessionNotification(s->events.Get());
        restoreIfLeftLowered(*s);

        bool isNew = false;
        auto& app = apps_[s->pid];
        if (!app) {
            app = std::make_unique<App>();
            app->pid = s->pid;
            app->path = programPath(id, s->pid);
            app->exe = normalizeExe(app->path);
            const auto known = learned_.find(app->exe);
            const Memory memory = known == learned_.end() ? Memory{} : known->second.memory;
            // This may be a call, or the app's own chimes. Until that is clear the memory is only a
            // hint, and only once its own samples are read: a ping out of silence is over by then.
            // So setMemory() comes first, or the hint would count from the first moment.
            if (memory.heardMs() > 0) app->assumedDb = memory.normalDb(kAssumedDb) + kUnlikeDb;
            app->detector.setMemory(told({}, memory));
            configure(*app);
            isNew = true;
        }
        if (s->active) app->lastPlaying = now_;
        Session& added = *s;
        sessions_.emplace(added.key, std::move(s));
        applyGain(*app);  // the app may be lowered right now
        journalDirty_ = changed_ = true;
        if (isNew)
            for (auto& [pid, other] : apps_)
                if (other->held && sharesSound(*other)) dropRelay(*other, true);
    }

    // Windows remembers the volume we set, so an app that restarts can come
    // back turned down. Compare with the journal and with its other sessions.
    void restoreIfLeftLowered(Session& s) {
        std::optional<float> original;
        for (auto& e : pending_) {
            if (!sameSession(e.id, s.id)) continue;
            settled_.push_back(e.id);
            if (shouldRestore(e, cleanStart_, s.applied)) original = e.original;
        }
        for (auto& [key, other] : sessions_) {
            if (original || !other->lowered() || !sameSession(other->id, s.id)) continue;
            if (shouldRestore({other->id, other->userVolume, other->applied, true}, false, s.applied))
                original = other->userVolume;
        }
        if (original && SUCCEEDED(s.volume->SetMasterVolume(*original, &kOurChange))) s.userVolume = s.applied = *original;
    }

    void settlePending() {
        if (settled_.empty()) return;
        std::erase_if(pending_, [&](const JournalEntry& e) {
            return std::find(settled_.begin(), settled_.end(), e.id) != settled_.end();
        });
        settled_.clear();
        journalDirty_ = true;
    }

    void remember(JournalEntry entry) {
        std::erase_if(pending_, [&](const JournalEntry& e) { return sameSession(e.id, entry.id); });
        pending_.push_back(std::move(entry));
        if (pending_.size() > kMaxPending) pending_.erase(pending_.begin());
    }

    void forget(uint64_t key) {
        changed_ = true;
        const auto it = sessions_.find(key);
        if (it == sessions_.end()) return;
        const std::unique_ptr<Session> s = std::move(it->second);
        sessions_.erase(it);
        if (const auto app = apps_.find(s->pid); app != apps_.end()) dropRelay(*app->second);
        if (s->lowered()) {
            // It ended while turned down. Fix what Windows remembers if it still
            // lets us, and check the app's next session either way.
            remember({s->id, s->userVolume, s->applied, true});
            s->volume->SetMasterVolume(s->userVolume, &kOurChange);
        }
        s->control->UnregisterAudioSessionNotification(s->events.Get());
        journalDirty_ = true;
        const bool last = std::none_of(sessions_.begin(), sessions_.end(), [&](auto& x) { return x.second->pid == s->pid; });
        if (last) {
            if (const auto app = apps_.find(s->pid); app != apps_.end()) {
                app->second->detector.release(now_);
                report(*app->second);
                keepLearned(*app->second);
                closeTap(*app->second);
                apps_.erase(app);
            }
        }
    }

    void handleMessages() {
        for (auto& m : inbox_->take()) {
            if (m.type == Message::Type::Devices) {
                rebuildSoon(300);  // devices tend to change in bursts
            } else if (m.type == Message::Type::NewSession) {
                if (Endpoint* ep = findEndpoint(m.device)) addSession(*ep, std::move(m.session));
                settlePending();
            } else if (m.type == Message::Type::TapReady) {
                openTap(m);
            } else if (const auto it = sessions_.find(m.key); it != sessions_.end()) {
                Session& s = *it->second;
                if (m.type == Message::Type::Gone) {
                    forget(m.key);
                } else if (m.type == Message::Type::State) {
                    s.active = m.active;
                    if (s.active) apps_[s.pid]->lastPlaying = now_;
                } else if (m.type == Message::Type::Volume) {
                    userChanged(s, m.volume, m.muted);
                }
            }
        }
    }

    void userChanged(Session& s, float volume, bool muted) {
        const bool wasMuted = std::exchange(s.userMuted, muted);
        App& app = *apps_[s.pid];
        const float current = currentVolume(s.volume.Get(), volume);
        const bool wasActive = app.detector.active();
        guess(app, s, current, muted && !wasMuted);
        app.relayRetryAt = std::max(app.relayRetryAt, now_ + kAfterUserMs);
        if (app.held) {
            if (adoptWhileHeld(s, current)) dropRelay(app);
            return;
        }
        if (!differs(current, s.applied)) {
            // Only the mute switch changed, or we lowered the app right after the user's change.
            if (app.detector.active() && differs(volume, s.applied) && differs(volume, s.userVolume)) {
                s.userVolume = volume;
                applyGain(app);
                journalDirty_ = true;
            }
            return;
        }
        s.userVolume = s.applied = current;
        volumeMovedAt_ = now_;
        journalDirty_ = true;
        if (wasActive) {
            app.detector.yield(now_);
            applyGain(app);
        }
    }

    // Somebody who reaches for the volume right after a loud moment, or while we
    // hold the app down, tells us something. Only a hint: it may be about
    // something else, and other programs change volumes too.
    void guess(App& app, const Session& s, float current, bool nowMuted) {
        if (!watched(app) || resolve(app.mode, app.exe) != Profile::Voice) return;
        const bool lowered = app.state() != State::Idle;
        std::optional<Answer> answer;
        if (!lowered && (nowMuted || (current < s.userVolume * 0.8f && differs(current, s.applied)))) answer = Answer::Missed;
        if (lowered && !app.held && current > s.applied && differs(current, s.applied)) answer = Answer::Wrong;
        if (!answer) return;
        if (app.held) app.relay->teach(*answer, false);
        else app.detector.teach(now_, *answer, false);
    }

    // Takes over what somebody else set a held app to. We know to the digit what
    // we set, and even "off" is a change.
    bool adoptWhileHeld(Session& s, float current) {
        if (std::fabs(current - s.applied) <= s.applied * 0.01f) return false;
        s.userVolume = s.applied = current;
        return journalDirty_ = true;
    }

    // ------------------------------------------------------------ apps
    void configure(App& app) {
        changed_ = true;
        app.mode = settings_.modeOf(app.exe);
        Tuning t = makeTuning(resolve(app.mode, app.exe), settings_.sensitivity);
        t.duckGain = std::clamp(settings_.duckPercent, 1.0, 50.0) / 100;
        t.initialBaselineDb = std::min(t.initialBaselineDb, app.assumedDb);
        if (app.relay && !wantsRelay(app)) dropRelay(app);
        if (app.relay) app.relay->setTuning(t);
        app.detector.setTuning(t);
        if (!watched(app)) {
            closeTap(app);  // or what it still holds would turn the app down again
            app.detector.release(now_);
            applyGain(app);
        }
    }

    bool watched(const App& app) const { return settings_.enabled && app.mode != Mode::Off && !app.recorder; }

    template <class F>
    void eachSession(const App& app, F f) {
        for (auto& [key, s] : sessions_)
            if (s->pid == app.pid) f(*s);
    }

    // The loudest volume any playing session of the app has, by the user's setting.
    float userVolume(const App& app) {
        float v = 0;
        eachSession(app, [&](Session& s) { if (s.audible()) v = std::max(v, s.userVolume); });
        return v;
    }

    void applyGain(App& app) {
        const float gain = float(app.held ? kHeldFraction : app.detector.gain());
        eachSession(app, [&](Session& s) {
            if (gain < 1 && !s.lowered()) {
                // About to lower it: make sure we give back what the user has right now.
                const float current = currentVolume(s.volume.Get(), s.applied);
                if (differs(current, s.applied)) s.userVolume = s.applied = current;
            }
            const float target = gain >= 1 ? s.userVolume : markedVolume(s.userVolume * gain, s.userVolume);
            if (target == s.applied) return;
            if (SUCCEEDED(s.volume->SetMasterVolume(target, &kOurChange))) {
                s.applied = target;
                volumeMovedAt_ = now_;
                journalDirty_ = true;
            }
        });
    }

    void report(App& app) {
        if (const auto c = app.detector.takeCatch()) report(app, *c);
    }
    void report(App& app, const Catch& c) {
        app.caughtAt = now_;
        if (options_.onCatch) options_.onCatch(event(app, c));
    }
    static CatchEvent event(const App& app, const Catch& c) {
        return {app.exe, app.path, c.durationMs, c.muted, c.levelDb, c.overDb, c.crestDb};
    }

    // ------------------------------------------------------------ learning
    struct Known {
        Memory memory;
        double heardMs = 0;  // by the process it is from
        DWORD pid = 0;
    };

    // Discord plays a call from one process and its own sounds from another. One
    // memory is kept per program: of the process that heard the most, or of the
    // next one that sounds like it.
    void keepLearned(App& app) {
        std::lock_guard lock(mutex_);
        const auto known = learned_.find(app.exe);
        if (app.exe.empty() || (known == learned_.end() && app.memory() == Memory{})) return;
        Known& k = known == learned_.end() ? learned_[app.exe] : known->second;
        const bool ended = !apps_.contains(k.pid);  // the process it is from
        if (k.pid != app.pid && ended && !app.taught && app.memory().resembles(k.memory) && app.heardMs() < k.memory.heardMs()) {
            setMemory(app, told(k.memory, app.memory()));
        } else if (k.pid != app.pid && app.heardMs() <= (ended ? k.memory.heardMs() : k.heardMs)) {
            return;
        }
        k = {app.memory(), app.heardMs(), app.pid};
    }

    // What the user said counts for the whole program.
    void tellOthers(const App& app) {
        if (app.exe.empty()) return;
        for (auto& [pid, other] : apps_)
            if (other.get() != &app && other->exe == app.exe) setMemory(*other, told(other->memory(), app.memory()));
        std::lock_guard lock(mutex_);
        if (Known& k = learned_[app.exe]; k.pid == app.pid || k.memory == Memory{}) k = {app.memory(), app.heardMs(), app.pid};
        else k.memory = told(k.memory, app.memory());
    }

    // A relay takes the user's word a moment later.
    void passAnswerOn(App& app) {
        if (!app.asked || told(*app.asked, app.memory()) == *app.asked) return;
        app.asked.reset();
        tellOthers(app);
    }

    void setMemory(App& app, const Memory& memory) {
        if (app.held) app.relay->setMemory(memory), app.relayMemory = memory;
        else app.detector.setMemory(memory);
    }

    // Finds out which app the user means, and tells it.
    void learnFrom(Answer answer) {
        App* best = nullptr;
        double most = 0;
        for (auto& [pid, app] : apps_) {
            if (!watched(*app)) continue;
            double fits = 0;
            if (answer == Answer::Wrong) {
                if (app->state() != State::Idle) fits = 2 * kAnswerMs;
                else fits = kAnswerMs - (now_ - app->caughtAt);
            } else if (const auto missed = app->letThrough(now_)) {
                fits = 1 + missed->overDb;
            } else if (now_ - app->lastPlaying < Detector::kRecallMs && resolve(app->mode, app->exe) == Profile::Voice) {
                fits = 1;
            }
            if (fits > most) most = fits, best = app.get();
        }
        if (best) {
            best->caughtAt = -1e9;
            best->taught = true;
            if (best->held) {
                best->asked = best->relayMemory;
                best->relay->teach(answer, true);
            } else {
                best->detector.teach(now_, answer);
                applyGain(*best);
                tellOthers(*best);
            }
        }
        if (options_.onTaught) options_.onTaught(answer, best ? best->exe : L"", best ? best->path : L"");
    }

    // ------------------------------------------------------------ delay mode
    bool wantsRelay(const App& app) const {
        return settings_.delay && watched(app) && !options_.disableTaps && resolve(app.mode, app.exe) == Profile::Voice;
    }

    // The tap of a program also hears the programs it started. If one of those
    // is in the mixer too, there is no telling whose sound it is.
    bool sharesSound(const App& app) const {
        if (apps_.size() < 2) return false;
        const auto parents = parentProcesses();
        return std::any_of(apps_.begin(), apps_.end(), [&](auto& other) {
            return descends(parents, other.first, app.pid) || descends(parents, app.pid, other.first);
        });
    }

    bool heldAsMeant(const App& app) {
        bool good = true;
        eachSession(app, [&](Session& s) { good &= s.applied <= s.userVolume * kHeldFraction * 1.01; });
        return good;
    }

    void watchRelay(App& app) {
        if (!app.relay && (!settings_.delay || now_ < app.relayRetryAt || !wantsRelay(app))) return;
        Endpoint* on = nullptr;
        bool oneOutput = true;
        eachSession(app, [&](Session& s) {
            if (!s.active) return;
            oneOutput &= !on || on == s.endpoint;
            on = s.endpoint;
        });
        if (!app.relay) {
            // Only an app whose own sound could be read before, and not in the middle of a blast.
            if (!on || !oneOutput || !app.detector.exactTrusted() || app.detector.active() || userVolume(app) < kLeastHeldVolume) return;
            if (sharesSound(app)) app.relayRetryAt = now_ + kRelayRetryMs;
            else startRelay(app, *on);
            return;
        }
        if (!wantsRelay(app) || !oneOutput || (on && on != app.relayOn) || now_ - app.lastPlaying > kRelayLingerMs) return dropRelay(app);

        auto status = app.relay->status();
        for (const auto& c : status.catches) report(app, c);
        const bool stuck = now_ - status.progressAt > (app.held ? kRelayCheckMs : kRelayStartMs);
        if (stuck && slept_) return dropRelay(app);
        if (status.phase == Relay::Phase::Failed || stuck || status.impossibleMs > kRelayGiveUpMs) return dropRelay(app, true);
        if (!app.held) {
            if (status.phase != Relay::Phase::Ready) return;
            if (!app.detector.exactTrusted() || userVolume(app) < kLeastHeldVolume) {
                app.relayAt = app.noisyAt = now_;  // the wait for a pause starts over
                return;
            }
            // Switching over loses a moment of sound, so do it between words.
            if (app.detector.active() || appPeak(app) > kPauseDb) app.noisyAt = now_;
            const bool paused = now_ - app.noisyAt > kPauseMs, waitedEnough = now_ - app.relayAt > kPatienceMs;
            if (!app.detector.active() && (paused || waitedEnough)) hold(app);
            return;
        }
        if (!heldAsMeant(app)) return dropRelay(app, true);
        app.relayState = status.state;
        app.relayThresholdDb = status.thresholdDb;
        app.relayMemory = status.memory;
        app.relayHeardMs = status.heardMs;
        if (status.memory.heardMs() > 0) passAnswerOn(app);
        app.relayMissed = status.missed;
        app.levelDb = status.levelDb;
        app.relayPeakDb = std::max(app.relayPeakDb, status.peakDb);
        if (now_ - app.meterReadAt >= kViewingMs) {  // it holds each peak for longer than that
            app.meterReadAt = now_;
            app.meterPeakDb = std::max(app.meterPeakDb, appPeak(app, true));
        }
        if (now_ < app.relayCheckAt) return;
        // Does it hear what the app plays, as loud as the app plays it?
        const double off = app.relayPeakDb - app.meterPeakDb;
        const double heardDb = kHeardDb + ampToDb(std::max(userVolume(app), kLeastHeldVolume));  // 0 while it is muted
        const bool wrong = std::max(app.relayPeakDb, app.meterPeakDb) > heardDb && std::fabs(off) > kRelayToleranceDb;
        app.relayMismatches = wrong ? app.relayMismatches + 1 : 0;
        app.relayPeakDb = app.meterPeakDb = kSilenceDb;
        app.relayCheckAt = now_ + kRelayCheckMs;
        if (app.relayMismatches >= kRelayMismatches) return dropRelay(app, true);
        if (now_ - app.relayAt > 5 * kRelayRetryMs) app.relayPause = kRelayRetryMs;
    }

    void startRelay(App& app, Endpoint& ep) {
        app.relay = std::make_unique<Relay>(Relay::Options{app.pid, app.exe, ep.device, DWORD(ep.rate), options_.calibrationDb,
                                                           inbox_, options_.relayFault});
        app.relayOn = &ep;
        app.relayAt = app.noisyAt = now_;
    }

    // From here on the app is only heard through the relay.
    void hold(App& app) {
        if (options_.onHolding && !std::exchange(holding_, true)) options_.onHolding(true);
        closeTap(app);
        app.relayMemory = app.detector.memory();
        app.relayHeardMs = app.detector.heardMs();
        app.relayMissed.reset();
        app.held = true;
        applyGain(app);
        app.relay->play(app.detector, kHeldFraction, userVolume(app));
        app.relayAt = now_;
        app.relayState = State::Idle;
        app.relayMismatches = 0;
        app.relayPeakDb = app.meterPeakDb = kSilenceDb;
        app.relayCheckAt = now_ + 2 * kRelayCheckMs;
    }

    // Lets the app be heard directly again, held down if that is where it was.
    void dropRelay(App& app, bool failed = false) {
        if (!app.relay) return;
        if (auto detector = app.relay->stop()) {
            app.detector = std::move(*detector);
            app.detector.setExactTrusted(false);  // until it has a tap of its own again
        }
        for (const auto& c : app.relay->status().catches) report(app, c);
        app.relay.reset();
        app.relayOn = nullptr;
        app.relayRetryAt = std::max(app.relayRetryAt, now_ + (failed ? app.relayPause : kAfterUserMs));
        if (failed) app.relayPause *= 2;
        if (!std::exchange(app.held, false)) return;
        passAnswerOn(app);
        app.asked.reset();
        // The user may have moved more than one entry of the app at once.
        eachSession(app, [&](Session& s) { adoptWhileHeld(s, currentVolume(s.volume.Get(), s.applied)); });
        applyGain(app);
    }

    // While an app is held the guard wants to hear from us, or it steps in.
    void beat() {
        const bool holding = std::any_of(apps_.begin(), apps_.end(), [](auto& a) { return a.second->held; });
        if (holding && now_ >= nextBeat_) {
            nextBeat_ = now_ + kBeatMs;
            if (options_.onBeat) options_.onBeat();
        }
        if (!holding && std::exchange(holding_, false) && options_.onHolding) options_.onHolding(false);
    }

    // ------------------------------------------------------------ output capture (fast path)
    void drainEndpoint(Endpoint& ep) {
        UINT32 frames = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = ep.capture->GetNextPacketSize(&frames)) && frames) {
            BYTE* data = nullptr;
            DWORD flags = 0;
            if (FAILED(hr = ep.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            const BlockLevel level = flags & AUDCLNT_BUFFERFLAGS_SILENT
                                         ? BlockLevel{}
                                         : ep.meter.process(reinterpret_cast<const float*>(data), frames);
            ep.capture->ReleaseBuffer(frames);
            react(ep, level);
        }
        if (FAILED(hr)) {
            closeCapture(ep);
            ep.broken = true;
            rebuildSoon(500);
        }
    }

    void react(Endpoint& ep, const BlockLevel& level) {
        const auto rise = ep.watch.push(level);
        if (!settings_.enabled) return;
        const double riseDb = powerToDb(rise.weighted) + options_.calibrationDb;
        const double rawDb = powerToDb(rise.raw) + options_.calibrationDb;
        const double loudDb = powerToDb(level.weighted) + options_.calibrationDb;
        const double meanDb = powerToDb(level.mean) + options_.calibrationDb;
        const double totalDb = powerToDb(level.raw) + options_.calibrationDb;
        bool peaksRead = false;
        for (auto& [pid, app] : apps_) {
            if (app->held) continue;
            auto& detector = app->detector;
            const State state = detector.state();
            const bool lowered = state == State::Ducked || state == State::Muted;
            const bool judge = detector.wantsOutput();
            if (!watched(*app) || (!judge && (lowered || rise.weighted <= 0))) continue;
            float volume = 0;
            eachSession(*app, [&](Session& s) { if (s.endpoint == &ep && s.audible()) volume = std::max(volume, s.applied); });
            if (volume <= 0) continue;
            const double volumeDb = ampToDb(volume);
            const bool louder = !lowered && riseDb - volumeDb >= detector.threshold();
            const bool judgeNow = judge && (lowered || loudDb - volumeDb >= detector.threshold() - 10);
            if (!louder && !judgeNow) continue;

            // Something got loud. The meters cost a call into Windows each, so
            // they are only read now, to find out which app it was.
            if (!std::exchange(peaksRead, true))
                for (auto& [key, s] : sessions_)
                    if (s->endpoint == &ep && s->active) readPeak(*s);
            double mine = kSilenceDb, minePlayed = kSilenceDb, others = kSilenceDb;
            for (auto& [key, s] : sessions_) {
                if (s->endpoint != &ep || !s->audible()) continue;
                if (const auto it = apps_.find(s->pid); it != apps_.end() && it->second->recorder) continue;
                const double played = s->peakDb + ampToDb(s->applied);
                if (s->pid == pid) {
                    mine = std::max(mine, s->peakDb);
                    minePlayed = std::max(minePlayed, played);
                } else {
                    others = std::max(others, played);
                }
            }
            for (auto& [otherPid, other] : apps_)
                if (other->held && other->relayOn == &ep) others = std::max(others, other->relay->playedDb());
            const bool alone = others <= minePlayed - 6;
            // Not if it is too quiet to have caused it. If that is hard to
            // tell, leave it to the exact path.
            if (louder && mine >= rawDb - volumeDb - 1 && (mine >= -3 || alone)) detector.feedFast(now_, riseDb - volumeDb);
            // Some sounds, such as Windows' own, are in the output but not in the list.
            if (judgeNow && alone && minePlayed >= totalDb - 1) detector.feedOutput(now_, loudDb - volumeDb, meanDb - volumeDb);
            if (detector.active()) {
                detector.update(now_);
                applyGain(*app);
            }
        }
    }

    void readPeak(Session& s) {
        float peak = 0;
        s.peakDb = SUCCEEDED(s.meter->GetPeakValue(&peak)) ? ampToDb(peak) + options_.calibrationDb : kSilenceDb;
    }

    bool openCapture(Endpoint& ep) {
        WAVEFORMATEX* format = nullptr;
        if (FAILED(ep.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(ep.client.GetAddressOf()))) ||
            FAILED(ep.client->GetMixFormat(&format)))
            return false;
        const bool ok = isFloat(format) &&
                        SUCCEEDED(ep.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                        kCaptureBuffer, 0, format, nullptr));
        ep.rate = format->nSamplesPerSec;
        ep.channels = format->nChannels;
        CoTaskMemFree(format);
        if (!ok) return false;
        ep.event = Handle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (FAILED(ep.client->SetEventHandle(ep.event.get())) || FAILED(ep.client->GetService(IID_PPV_ARGS(&ep.capture))))
            return false;
        ep.meter.configure(ep.rate, ep.channels);
        ep.watch.reset();
        return true;
    }

    void closeCapture(Endpoint& ep) {
        if (ep.client && ep.running) ep.client->Stop();
        ep.running = false;
        ep.capture.Reset();
        ep.client.Reset();
        ep.event.reset();
    }

    // Streams only run while a watched app is playing, so an idle PC stays idle.
    void manageStreams() {
        for (auto& ep : endpoints_) ep->wanted = false;
        for (auto& [pid, app] : apps_) {
            bool playing = false;
            eachSession(*app, [&](Session& s) {
                if (!s.active) return;
                playing = true;
                if (watched(*app) && !app->held) s.endpoint->wanted = true;
            });
            if (playing) app->lastPlaying = now_;
            const bool want = watched(*app) && !app->held && !options_.disableTaps && now_ - app->lastPlaying < kTapLingerMs;
            if (want && !app->tapClient && !app->tapPending && playing && now_ >= app->tapRetryAt) requestTap(*app);
            if (!want && app->tapClient && !app->detector.active()) closeTap(*app);
        }
        for (auto& ep : endpoints_) {
            if (ep->wanted && !ep->running && !options_.disableCapture && now_ >= ep->retryAt) {
                if ((ep->capture || openCapture(*ep)) && SUCCEEDED(ep->client->Start())) {
                    ep->running = true;
                    ep->failures = 0;
                } else {
                    closeCapture(*ep);
                    ++ep->failures;
                    ep->retryAt = now_ + std::min(1000.0 * ep->failures, 30000.0);
                }
            } else if (!ep->wanted && ep->running) {
                ep->client->Stop();
                ep->client->Reset();
                ep->running = false;
            }
        }
    }

    // ------------------------------------------------------------ process taps (exact path)
    void requestTap(App& app) {
        app.tapKey = ++lastKey_;
        app.tapPending = ae::requestTap(app.pid, inbox_, app.tapKey);
        if (!app.tapPending) app.tapRetryAt = now_ + kTapRetryMs;
    }

    void openTap(Message& m) {
        for (auto& [pid, app] : apps_) {
            if (app->tapKey != m.key || !app->tapPending) continue;
            app->tapPending = false;
            app->tapRetryAt = now_ + kTapRetryMs;  // unless everything below works
            if (FAILED(m.result) || !m.client) return;
            DWORD rate = 48000;
            eachSession(*app, [&](Session& s) { if (s.active) rate = DWORD(s.endpoint->rate); });
            const WAVEFORMATEX f = stereoFloat(rate);
            ComPtr<IAudioCaptureClient> capture;
            if (FAILED(m.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, kCaptureBuffer, 0, &f, nullptr)) ||
                FAILED(m.client->GetService(IID_PPV_ARGS(&capture))) || FAILED(m.client->Start()))
                return;
            app->tapMeter.configure(f.nSamplesPerSec, 2);
            app->tapClient = std::move(m.client);
            app->tap = std::move(capture);
            app->tapMisses = 0;
            app->tapRetryAt = 0;  // it works: reopen at once whenever the app plays again
            return;
        }
    }

    void closeTap(App& app) {
        if (app.tapClient) app.tapClient->Stop();
        app.tap.Reset();
        app.tapClient.Reset();
        app.tapPending = false;
        app.tapKey = 0;
        app.detector.setExactTrusted(false);
    }

    void drainTap(App& app) {
        if (!app.tap) return;
        const float volume = userVolume(app);
        const double volumeDb = ampToDb(volume) - options_.calibrationDb;
        UINT32 frames = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = app.tap->GetNextPacketSize(&frames)) && frames) {
            BYTE* data = nullptr;
            DWORD flags = 0;
            if (FAILED(hr = app.tap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            const BlockLevel level = flags & AUDCLNT_BUFFERFLAGS_SILENT || (options_.deafPid && app.pid == *options_.deafPid)
                                         ? BlockLevel{}
                                         : app.tapMeter.process(reinterpret_cast<const float*>(data), frames);
            app.tap->ReleaseBuffer(frames);
            if (volume <= 0) continue;
            if (level.peak > 0) app.lastTapSound = now_;
            const double block = powerToDb(level.weighted), mean = powerToDb(level.mean);
            app.detector.feedExact(now_, block <= kSilenceDb ? kSilenceDb : block - volumeDb,
                                   mean <= kSilenceDb ? kSilenceDb : mean - volumeDb, level.crestDb);
            if (!app.detector.active()) app.levelDb = std::max(mean - volumeDb, app.levelDb - 0.6);
        }
        if (FAILED(hr)) {
            closeTap(app);
            app.tapRetryAt = now_ + 2000;
        }
    }

    // ------------------------------------------------------------ meters
    // Before the app's volume, or as loud as the user has it.
    double appPeak(App& app, bool atUserVolume = false) {
        double peak = kSilenceDb;
        eachSession(app, [&](Session& s) {
            if (!s.audible()) return;
            readPeak(s);
            peak = std::max(peak, s.peakDb + (atUserVolume ? ampToDb(s.userVolume) : 0));
        });
        return peak;
    }

    // Clip recorders and streaming programs listen to the whole output, and the
    // mixer then shows them as if they played all of it. Turning them down would
    // spoil the recording, and they would look like a second source of a blast.
    // They give themselves away: they make no sound, but their meter always
    // reads what another app is playing.
    void spotRecorder(App& app, double peak) {
        if (now_ - app.lastEchoCheck < kPeriodicMs - 5) return;
        app.lastEchoCheck = now_;
        if (now_ - volumeMovedAt_ < kMetersSettleMs) return;  // they do not match now, recorder or not
        const auto silent = [&](const App& a) { return a.tap && now_ - a.lastTapSound > 500; };
        // An app that is turned down has been loud itself, whatever its tap says.
        if (!app.recorder && (app.detector.active() || !silent(app))) {
            app.echoes = 0;
            return;
        }
        if (peak < kHeardDb && app.echoes == 0) return;
        const Session* mine = nullptr;
        eachSession(app, [&](Session& s) { if (s.audible() && (!mine || s.peakDb > mine->peakDb)) mine = &s; });
        double loudest = kSilenceDb, all = 0;
        for (auto& [pid, other] : apps_) {
            if (!mine || !other->held || other->relayOn != mine->endpoint) continue;
            const double played = other->relay->playedDb();
            loudest = std::max(loudest, played);
            all += dbToAmp(played);
        }
        for (auto& [key, s] : sessions_) {
            if (!mine || s->pid == app.pid || s->endpoint != mine->endpoint || !s->audible()) continue;
            const auto other = apps_.find(s->pid);
            if (other == apps_.end() || other->second->recorder || other->second->held || silent(*other->second)) continue;
            readPeak(*s);
            const double played = s->peakDb + ampToDb(s->applied);
            loudest = std::max(loudest, played);
            all += dbToAmp(played);
        }
        if (std::max(peak, loudest) < kHeardDb) return;  // all quiet, as a copy would be
        if (app.recorder) {
            // Louder than all others together, or quieter than what it is
            // supposed to copy.
            const bool louder = peak > ampToDb(all) + 6, quieter = peak < loudest - 3;
            if (!louder && !quieter) app.echoes = kEchoesNeeded;
            else if ((app.echoes -= louder ? 2 : 1) <= 0) app.recorder = false, app.echoes = 0;
        } else if (ampToDb(all) > loudest + 1) {
            return;  // several apps at once: no telling what a copy would read
        } else if (std::fabs(peak - loudest) > 0.5) {
            app.echoes = 0;
        } else if (++app.echoes >= kEchoesNeeded) {
            app.recorder = true;
            closeTap(app);
            app.detector.release(now_);
            applyGain(app);
        }
    }

    void feedMeterWhileLowered(App& app) {
        const bool meterOnly = std::any_of(sessions_.begin(), sessions_.end(), [&](auto& x) {
            return x.second->pid == app.pid && x.second->active && x.second->endpoint->wanted && !x.second->endpoint->running;
        });
        app.detector.setMeterOnly(meterOnly);
        if (app.detector.exactTrusted() || (!app.detector.active() && !meterOnly) || !watched(app)) return;
        if (now_ - app.lastMeterFeed < kPassMs - 1) return;
        app.lastMeterFeed = now_;
        app.detector.feedMeter(now_, appPeak(app));
    }

    void periodic() {
        bool lowered = false;
        for (auto& [pid, app] : apps_) {
            keepLearned(*app);
            if (const auto missed = app->letThrough(now_); missed && missed->overDb >= kTellAboveDb &&
                                                           missed->startMs > app->missedAt + kTellPauseMs && now_ - missed->startMs > 1000) {
                app->missedAt = missed->startMs;
                if (options_.onLetThrough) options_.onLetThrough(event(*app, *missed));
            }
            if (app->held) {
                lowered |= app->relayState != State::Idle;
                continue;
            }
            if (settings_.enabled && app->mode != Mode::Off && now_ - app->lastPlaying < 1000) spotRecorder(*app, appPeak(*app));
            lowered |= app->detector.active();
            if (!watched(*app) || now_ - app->lastPlaying > 1000) {
                app->levelDb = kSilenceDb;
                continue;
            }
            const double peak = appPeak(*app);
            if (!app->detector.active()) {
                // Taps deliver silence for some protected or call streams. Only
                // rely on one while it hears what the meter hears.
                if (!app->tap) {
                    app->detector.setExactTrusted(false);
                } else if (peak > kHeardDb) {
                    if (now_ - app->lastTapSound < 500) app->tapMisses = 0;
                    else ++app->tapMisses;
                    app->detector.setExactTrusted(app->tapMisses < 3 && app->lastTapSound > 0);
                }
                app->detector.feedMeter(now_, peak);
            }
            // For display. Blasts are squashed flat, so their peak is their loudness.
            if (app->detector.active()) app->levelDb = peak;
            else if (!app->detector.exactTrusted()) app->levelDb = peak - 10;
        }
        if (lowered != lowered_) {
            lowered_ = lowered;
            if (options_.onLowered) options_.onLowered(lowered);
        }
        std::vector<AppView> view;
        for (auto& [pid, app] : apps_)
            if (!app->recorder) view.push_back({app->exe, app->path, app->mode, resolve(app->mode, app->exe), app->state(),
                            now_ - app->lastPlaying < 1000, app->levelDb,
                            app->held ? app->relayThresholdDb : app->detector.threshold(), app->held});
        playing_ = std::ranges::any_of(view, &AppView::playing);
        changed_ = false;
        std::lock_guard lock(mutex_);
        view_ = std::move(view);
    }

    // ------------------------------------------------------------ journal
    void saveJournal(bool leaving = false) {
        if (!journalDirty_ && !leaving) return;
        journalDirty_ = false;
        Journal j = withPending(pending_);
        for (auto& e : j.entries) e.lowered = true;  // not looked at yet, whatever happens in between
        bool allBack = true;
        for (auto& [key, s] : sessions_) {
            allBack &= !s->lowered();
            if (leaving && !s->lowered()) continue;
            const auto same = std::find_if(j.entries.begin(), j.entries.end(), [&](auto& e) { return e.id == s->id; });
            const JournalEntry entry{s->id, std::clamp(s->userVolume, 0.f, 1.f), std::clamp(s->applied, 0.f, 1.f), s->lowered()};
            if (same == j.entries.end()) j.entries.push_back(entry);
            else if (entry.lowered && !same->lowered) *same = entry;
        }
        j.clean = leaving && allBack;
        store_->submit(std::move(j));
    }

    EngineOptions options_;
    EngineSettings settings_;
    std::shared_ptr<Inbox> inbox_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, restore_{false}, forget_{false}, viewing_{false};
    mutable std::mutex mutex_;
    std::optional<EngineSettings> nextSettings_;
    std::vector<AppView> view_;
    std::vector<Answer> answers_;
    std::map<std::wstring, Known> learned_;  // changed by the engine thread only

    // Engine thread only.
    double now_ = 0;
    double volumeMovedAt_ = -1e9;  // of any app, by us or by the user
    uint64_t lastKey_ = 0;
    ComPtr<IMMDeviceEnumerator> enumerator_;
    ComPtr<DeviceEvents> deviceEvents_;
    std::vector<std::unique_ptr<Endpoint>> endpoints_;
    std::map<uint64_t, std::unique_ptr<Session>> sessions_;
    std::map<DWORD, std::unique_ptr<App>> apps_;
    std::unique_ptr<JournalStore> store_;
    std::vector<JournalEntry> pending_;
    std::vector<std::string> settled_;
    bool cleanStart_ = true;
    bool journalDirty_ = true;
    double rebuildAt_ = kNever;
    bool playing_ = false;  // as last published
    bool changed_ = false;  // an app has come, gone or got other settings since then
    bool lowered_ = false;
    bool holding_ = false;  // what the guard was told
    double nextBeat_ = 0;
    bool slept_ = false;
    Handle timer_;
};

AudioEngine::AudioEngine() = default;
AudioEngine::~AudioEngine() { stop(); }

void AudioEngine::start(EngineOptions options, EngineSettings settings) {
    stop();
    impl_ = std::make_unique<Impl>();
    impl_->start(std::move(options), std::move(settings));
}
void AudioEngine::stop() {
    if (!impl_) return;
    impl_->stop();
    learned_ = impl_->learned();
    impl_.reset();
}
void AudioEngine::apply(EngineSettings settings) { if (impl_) impl_->apply(std::move(settings)); }
void AudioEngine::restoreAll() { if (impl_) impl_->restoreAll(); }
void AudioEngine::teach(Answer answer) { if (impl_) impl_->teach(answer); }
void AudioEngine::forgetLearned() { if (impl_) impl_->forgetLearned(); }
Memories AudioEngine::learned() const { return impl_ ? impl_->learned() : learned_; }
void AudioEngine::setViewing(bool viewing) { if (impl_) impl_->setViewing(viewing); }
std::vector<AppView> AudioEngine::view() const { return impl_ ? impl_->view() : std::vector<AppView>{}; }

// ================================================================ recovery without an engine

void recoverVolumes(const std::wstring& journalPath) {
    // The engine restores on connect and rewrites the journal on stop. Running
    // it switched off does exactly that and nothing else.
    AudioEngine engine;
    EngineSettings off;
    off.enabled = false;
    engine.start({.journalPath = journalPath}, off);
    engine.stop();
}

}  // namespace ae
