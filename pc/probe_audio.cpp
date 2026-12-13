// 探测本机 MIDI 输出（Microsoft GS Wavetable Synth）和默认音频渲染设备
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmsystem.h>
#include <cstdio>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "ole32.lib")

int main() {
    const UINT n = midiOutGetNumDevs();
    std::printf("MIDI OUT devices: %u\n", n);
    for (UINT i = 0; i < n; ++i) {
        MIDIOUTCAPSA caps = {};
        if (midiOutGetDevCapsA(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            std::printf("  [%u] %s (tech=%u, voices=%u)\n", i, caps.szPname,
                        static_cast<unsigned>(caps.wTechnology), static_cast<unsigned>(caps.wVoices));
        }
    }

    const UINT w = waveOutGetNumDevs();
    std::printf("WAVE OUT devices: %u\n", w);
    for (UINT i = 0; i < w; ++i) {
        WAVEOUTCAPSA caps = {};
        if (waveOutGetDevCapsA(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            std::printf("  [%u] %s\n", i, caps.szPname);
        }
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::printf("CoInitialize failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || enumerator == nullptr) {
        std::printf("MMDeviceEnumerator failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    IMMDevice* device = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || device == nullptr) {
        std::printf("GetDefaultAudioEndpoint failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    IAudioClient* client = nullptr;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(&client));
    if (FAILED(hr) || client == nullptr) {
        std::printf("IAudioClient activate failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }
    WAVEFORMATEX* fmt = nullptr;
    hr = client->GetMixFormat(&fmt);
    if (SUCCEEDED(hr) && fmt != nullptr) {
        std::printf("mix format: %u Hz, %u ch, %u bits, tag=%u\n", fmt->nSamplesPerSec,
                    fmt->nChannels, fmt->wBitsPerSample, fmt->wFormatTag);
        CoTaskMemFree(fmt);
    }
    client->Release();
    device->Release();
    enumerator->Release();
    CoUninitialize();
    return 0;
}
