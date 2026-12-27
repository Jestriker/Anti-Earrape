// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
// Process loopback: one program's own sound, after its volume, about 40 ms late.
#pragma once
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>

#include "engine/callbacks.h"

namespace ae {

inline constexpr REFERENCE_TIME kCaptureBuffer = 2'000'000;  // 200 ms

inline WAVEFORMATEX stereoFloat(DWORD rate) {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    f.nChannels = 2;
    f.nSamplesPerSec = rate;
    f.wBitsPerSample = 32;
    f.nBlockAlign = 8;
    f.nAvgBytesPerSec = rate * 8;
    return f;
}

// The answer arrives in `inbox` as TapReady with this key.
inline bool requestTap(DWORD pid, const std::shared_ptr<Inbox>& inbox, uint64_t key) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT v{};
    v.vt = VT_BLOB;
    v.blob.cbSize = sizeof params;
    v.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    const auto handler = Microsoft::WRL::Make<TapActivated>(inbox, key);
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    return SUCCEEDED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &v,
                                                 handler.Get(), &operation));
}

}  // namespace ae
