// SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
// Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
#include "engine/outputs.h"

#include <windows.h>

#include <mmdeviceapi.h>
#include <propsys.h>

#include <initguid.h>  // makes the next one define its keys
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>

#include "engine/win.h"

namespace ae {

std::vector<Output> connectedOutputs() {
    std::vector<Output> out;
    ComPtr<IMMDeviceEnumerator> all;
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) ||
        FAILED(all->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)))
        return out;
    const auto idOf = [](IMMDevice* device) {
        LPWSTR raw = nullptr;
        return SUCCEEDED(device->GetId(&raw)) ? takeString(raw) : std::wstring{};
    };
    ComPtr<IMMDevice> standard;
    all->GetDefaultAudioEndpoint(eRender, eConsole, &standard);
    const std::wstring standardId = standard ? idOf(standard.Get()) : L"";
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        if (FAILED(devices->Item(i, &device))) continue;
        Output o{idOf(device.Get()), L"Unnamed output"};
        PROPVARIANT name;
        PropVariantInit(&name);
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties)) &&
            SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR && name.pwszVal)
            o.name = name.pwszVal;
        PropVariantClear(&name);
        o.standard = o.id == standardId;
        if (!o.id.empty()) out.push_back(std::move(o));
    }
    std::ranges::stable_sort(out, [](auto& a, auto& b) { return a.standard > b.standard; });
    return out;
}

}  // namespace ae
