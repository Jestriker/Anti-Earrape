// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#pragma once
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "engine/win.h"

namespace ae {

// Marks volume changes made by this app, so they are not mistaken for the user's.
inline constexpr GUID kOurChange = {0x6b0f7c51, 0x2f0e, 0x4d0b, {0x9e, 0x57, 0x31, 0x5a, 0xc4, 0x8d, 0x22, 0x9b}};

struct Message {
    enum class Type { Devices, NewSession, Volume, State, Gone, TapReady } type;
    uint64_t key = 0;  // session or tap the message is about
    float volume = 0;
    bool muted = false;
    bool active = false;
    HRESULT result = S_OK;
    ComPtr<IAudioSessionControl> session;
    ComPtr<IAudioClient> client;
    std::wstring device;
};

// Windows calls back on its own threads, where blocking or releasing audio
// objects can deadlock. Callbacks only drop a message here.
class Inbox {
public:
    Inbox() : event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    void post(Message m) {
        {
            std::lock_guard lock(mutex_);
            if (closed_) return;
            messages_.push_back(std::move(m));
        }
        SetEvent(event_.get());
    }
    std::vector<Message> take() {
        std::lock_guard lock(mutex_);
        return std::exchange(messages_, {});
    }
    void close() {
        std::vector<Message> drop;
        std::lock_guard lock(mutex_);
        closed_ = true;
        drop.swap(messages_);
    }
    HANDLE event() const { return event_.get(); }

private:
    std::mutex mutex_;
    std::vector<Message> messages_;
    bool closed_ = false;
    Handle event_;
};

template <class... Interfaces>
using ComObject = Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase, Interfaces...>;

class SessionEvents : public ComObject<IAudioSessionEvents> {
public:
    SessionEvents(std::shared_ptr<Inbox> inbox, uint64_t key) : inbox_(std::move(inbox)), key_(key) {}
    IFACEMETHODIMP OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    IFACEMETHODIMP OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    IFACEMETHODIMP OnChannelVolumeChanged(DWORD, float*, DWORD, LPCGUID) override { return S_OK; }
    IFACEMETHODIMP OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    IFACEMETHODIMP OnSimpleVolumeChanged(float volume, BOOL mute, LPCGUID context) override {
        if (context && *context == kOurChange) return S_OK;
        Message m{Message::Type::Volume, key_};
        m.volume = volume;
        m.muted = mute != FALSE;
        inbox_->post(std::move(m));
        return S_OK;
    }
    IFACEMETHODIMP OnStateChanged(AudioSessionState state) override {
        Message m{state == AudioSessionStateExpired ? Message::Type::Gone : Message::Type::State, key_};
        m.active = state == AudioSessionStateActive;
        inbox_->post(std::move(m));
        return S_OK;
    }
    IFACEMETHODIMP OnSessionDisconnected(AudioSessionDisconnectReason) override {
        inbox_->post({Message::Type::Gone, key_});
        return S_OK;
    }

private:
    std::shared_ptr<Inbox> inbox_;
    uint64_t key_;
};

class SessionCreated : public ComObject<IAudioSessionNotification> {
public:
    SessionCreated(std::shared_ptr<Inbox> inbox, std::wstring device) : inbox_(std::move(inbox)), device_(std::move(device)) {}
    IFACEMETHODIMP OnSessionCreated(IAudioSessionControl* session) override {
        Message m{Message::Type::NewSession};
        m.session = session;
        m.device = device_;
        inbox_->post(std::move(m));
        return S_OK;
    }

private:
    std::shared_ptr<Inbox> inbox_;
    std::wstring device_;
};

class DeviceEvents : public ComObject<IMMNotificationClient> {
public:
    explicit DeviceEvents(std::shared_ptr<Inbox> inbox) : inbox_(std::move(inbox)) {}
    IFACEMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return changed(); }
    IFACEMETHODIMP OnDeviceAdded(LPCWSTR) override { return changed(); }
    IFACEMETHODIMP OnDeviceRemoved(LPCWSTR) override { return changed(); }
    IFACEMETHODIMP OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    HRESULT changed() {
        inbox_->post({Message::Type::Devices});
        return S_OK;
    }
    std::shared_ptr<Inbox> inbox_;
};

class TapActivated : public ComObject<IActivateAudioInterfaceCompletionHandler> {
public:
    TapActivated(std::shared_ptr<Inbox> inbox, uint64_t key) : inbox_(std::move(inbox)), key_(key) {}
    IFACEMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        Message m{Message::Type::TapReady, key_};
        HRESULT result = E_FAIL;
        ComPtr<IUnknown> unknown;
        const HRESULT hr = operation->GetActivateResult(&result, &unknown);
        m.result = FAILED(hr) ? hr : result;
        if (SUCCEEDED(m.result)) m.result = unknown.As(&m.client);
        inbox_->post(std::move(m));
        return S_OK;
    }

private:
    std::shared_ptr<Inbox> inbox_;
    uint64_t key_;
};

}  // namespace ae
