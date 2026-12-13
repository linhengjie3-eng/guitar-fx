// ============================================================================
// 用 Windows 自带 Microsoft GS Wavetable Synth（真实电吉他采样）演奏一段布鲁斯，
// 通过 WASAPI loopback 录成 WAV：out/gm_guitar_dry.wav
//
// 原理：
//   1. midiOutOpen 打开 MIDI 输出设备（GS Wavetable Synth），发 Program Change
//      选电吉他音色，按时间表发 Note On/Off、Pitch Bend（推弦）。
//   2. WASAPI 以 loopback 模式录制默认播放设备的混音（系统内部声音），
//      也就是 GS 合成器的输出。
//   3. 归一化后存成 48kHz 16bit 立体声 WAV。
//
// 编译：cl /std:c++17 /EHsc gm_guitar_render.cpp winmm.lib ole32.lib
// ============================================================================
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kSampleRate = 48000;

std::atomic<bool> g_capturing{true};
std::vector<float> g_left;
std::vector<float> g_right;
uint32_t g_channels = 2;
uint32_t g_captureRate = kSampleRate;

void writeWav(const char* path, const std::vector<float>& left, const std::vector<float>& right,
              uint32_t sampleRate) {
    const size_t frames = std::min(left.size(), right.size());
    uint32_t peak = 0;
    // 归一化到 -6dB 左右，方便后续效果器处理
    float maxAbs = 0.0f;
    for (size_t i = 0; i < frames; ++i) {
        maxAbs = std::max(maxAbs, std::max(std::fabs(left[i]), std::fabs(right[i])));
    }
    const float gain = (maxAbs > 1e-6f) ? (0.5f / maxAbs) : 1.0f;

    std::FILE* f = std::fopen(path, "wb");
    if (f == nullptr) {
        std::printf("无法写文件 %s\n", path);
        return;
    }
    auto writeU32 = [&](uint32_t v) {
        uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
        std::fwrite(b, 1, 4, f);
    };
    auto writeU16 = [&](uint16_t v) {
        uint8_t b[2] = {uint8_t(v), uint8_t(v >> 8)};
        std::fwrite(b, 1, 2, f);
    };
    const uint32_t dataBytes = static_cast<uint32_t>(frames * 2 * 2);
    std::fwrite("RIFF", 1, 4, f);
    writeU32(36 + dataBytes);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f);
    writeU32(16);
    writeU16(1);
    writeU16(2);
    writeU32(sampleRate);
    writeU32(sampleRate * 2 * 2);
    writeU16(4);
    writeU16(16);
    std::fwrite("data", 1, 4, f);
    writeU32(dataBytes);
    for (size_t i = 0; i < frames; ++i) {
        const int16_t l = static_cast<int16_t>(std::lrintf(std::clamp(left[i] * gain, -1.0f, 1.0f) * 32767.0f));
        const int16_t r = static_cast<int16_t>(std::lrintf(std::clamp(right[i] * gain, -1.0f, 1.0f) * 32767.0f));
        std::fwrite(&l, 2, 1, f);
        std::fwrite(&r, 2, 1, f);
    }
    std::fclose(f);
    std::printf("wrote %s: %zu frames (%.2f s), peak=%.3f, gain=%.2f\n", path, frames,
                static_cast<double>(frames) / sampleRate, maxAbs, gain);
    (void)peak;
}

// WASAPI loopback 采集线程
void captureThread(IMMDevice* device) {
    IAudioClient* client = nullptr;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(&client));
    if (FAILED(hr) || client == nullptr) {
        std::printf("capture: Activate failed 0x%08lX\n", static_cast<unsigned long>(hr));
        g_capturing = false;
        return;
    }

    WAVEFORMATEX* fmt = nullptr;
    hr = client->GetMixFormat(&fmt);
    if (FAILED(hr) || fmt == nullptr) {
        std::printf("capture: GetMixFormat failed\n");
        g_capturing = false;
        return;
    }
    g_channels = fmt->nChannels;
    g_captureRate = fmt->nSamplesPerSec;
    bool isFloat = (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) || (fmt->wBitsPerSample == 32);
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(fmt);
        isFloat = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    }
    std::printf("capture: %u Hz, %u ch, %u bit, float=%d\n", fmt->nSamplesPerSec, fmt->nChannels,
                fmt->wBitsPerSample, isFloat ? 1 : 0);

    // loopback：录制默认播放设备的混音
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 1000000, 0,
                            fmt, nullptr);
    if (FAILED(hr)) {
        std::printf("capture: Initialize(loopback) failed 0x%08lX\n", static_cast<unsigned long>(hr));
        g_capturing = false;
        CoTaskMemFree(fmt);
        client->Release();
        return;
    }

    IAudioCaptureClient* capture = nullptr;
    hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture));
    if (FAILED(hr) || capture == nullptr) {
        std::printf("capture: GetService failed 0x%08lX\n", static_cast<unsigned long>(hr));
        g_capturing = false;
        CoTaskMemFree(fmt);
        client->Release();
        return;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        std::printf("capture: Start failed 0x%08lX\n", static_cast<unsigned long>(hr));
        g_capturing = false;
        capture->Release();
        CoTaskMemFree(fmt);
        client->Release();
        return;
    }

    while (g_capturing.load()) {
        Sleep(10);
        UINT32 packet = 0;
        while (capture->GetNextPacketSize(&packet) == S_OK && packet > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr) != S_OK) break;

            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                for (UINT32 i = 0; i < frames; ++i) {
                    g_left.push_back(0.0f);
                    g_right.push_back(0.0f);
                }
            } else if (isFloat && g_channels >= 1) {
                const float* src = reinterpret_cast<const float*>(data);
                for (UINT32 i = 0; i < frames; ++i) {
                    const float l = src[i * g_channels];
                    const float r = (g_channels >= 2) ? src[i * g_channels + 1] : l;
                    g_left.push_back(l);
                    g_right.push_back(r);
                }
            }
            capture->ReleaseBuffer(frames);
        }
    }

    client->Stop();
    capture->Release();
    CoTaskMemFree(fmt);
    client->Release();
}

// ---- MIDI 事件表 ----
struct MidiEvent {
    uint32_t atMs;
    DWORD msg;
};

void addNote(std::vector<MidiEvent>& ev, uint32_t atMs, uint32_t durMs, int note, int vel) {
    ev.push_back({atMs, static_cast<DWORD>(0x90 | (note << 8) | (vel << 16))});
    ev.push_back({atMs + durMs, static_cast<DWORD>(0x80 | (note << 8))});
}

void addBend(std::vector<MidiEvent>& ev, uint32_t atMs, int value14) {
    value14 = std::clamp(value14, 0, 16383);
    const DWORD lsb = static_cast<DWORD>(value14 & 0x7F);
    const DWORD msb = static_cast<DWORD>((value14 >> 7) & 0x7F);
    ev.push_back({atMs, static_cast<DWORD>(0xE0 | (lsb << 8) | (msb << 16))});
}

void addCc(std::vector<MidiEvent>& ev, uint32_t atMs, int cc, int value) {
    ev.push_back({atMs, static_cast<DWORD>(0xB0 | (cc << 8) | (value << 16))});
}

// E 小调布鲁斯乐句（MIDI 音高：E3=52, G3=55, A3=57, Bb3=58, B3=59, D4=62）
std::vector<MidiEvent> buildBluesPhrase() {
    std::vector<MidiEvent> ev;
    // 初始化：音量、混响/合唱关掉（保持干声）、弯音归零
    addCc(ev, 0, 7, 105);
    addCc(ev, 0, 91, 0);
    addCc(ev, 0, 93, 0);
    addBend(ev, 0, 8192);

    // 前奏：E 小调布鲁斯上行
    addNote(ev, 120, 380, 52, 100);   // E3
    addNote(ev, 560, 300, 55, 95);    // G3
    addNote(ev, 900, 280, 57, 95);    // A3
    addNote(ev, 1220, 260, 58, 92);   // Bb3（蓝调音）

    // B3 推全音到 C#4（保持）
    addNote(ev, 1520, 950, 59, 105);  // B3
    addBend(ev, 1800, 12000);         // 推弦
    addBend(ev, 2250, 8192);          // 回位

    addNote(ev, 2600, 300, 57, 95);   // A3
    addNote(ev, 2930, 300, 55, 95);   // G3
    addNote(ev, 3260, 780, 52, 100);  // E3（长音）
    // 揉弦（微弯音）
    addBend(ev, 3500, 8600);
    addBend(ev, 3600, 7800);
    addBend(ev, 3700, 8600);
    addBend(ev, 3800, 7800);
    addBend(ev, 3900, 8192);

    // 第二句
    addNote(ev, 4150, 480, 57, 95);   // A3
    addNote(ev, 4700, 480, 62, 100);  // D4
    addNote(ev, 5250, 300, 59, 95);   // B3
    addNote(ev, 5580, 300, 57, 95);   // A3
    addNote(ev, 5910, 300, 55, 95);   // G3
    addNote(ev, 6240, 1100, 52, 100); // E3 长音 + 揉弦
    addBend(ev, 6600, 8700);
    addBend(ev, 6720, 7700);
    addBend(ev, 6840, 8700);
    addBend(ev, 6960, 7700);
    addBend(ev, 7080, 8192);

    addNote(ev, 7450, 900, 59, 100);  // B3 收尾（推弦）
    addBend(ev, 7700, 12000);
    addBend(ev, 8100, 8192);

    std::stable_sort(ev.begin(), ev.end(), [](const MidiEvent& a, const MidiEvent& b) {
        return a.atMs < b.atMs;
    });
    return ev;
}

} // namespace

int main() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::printf("CoInitialize failed\n");
        return 1;
    }

    // 枚举 MIDI 设备
    const UINT midiCount = midiOutGetNumDevs();
    if (midiCount == 0) {
        std::printf("没有 MIDI 输出设备（需要 Microsoft GS Wavetable Synth）\n");
        return 1;
    }
    for (UINT i = 0; i < midiCount; ++i) {
        MIDIOUTCAPSA caps = {};
        midiOutGetDevCapsA(i, &caps, sizeof(caps));
        std::printf("MIDI [%u] %s\n", i, caps.szPname);
    }

    HMIDIOUT midi = nullptr;
    MMRESULT mr = midiOutOpen(&midi, 0, 0, 0, CALLBACK_NULL); // 0 = GS Wavetable Synth
    if (mr != MMSYSERR_NOERROR) {
        std::printf("midiOutOpen failed: %u\n", static_cast<unsigned>(mr));
        return 1;
    }

    // 默认播放设备
    IMMDeviceEnumerator* enumerator = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                     __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (enumerator == nullptr) {
        std::printf("MMDeviceEnumerator 创建失败\n");
        midiOutClose(midi);
        return 1;
    }
    IMMDevice* device = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || device == nullptr) {
        std::printf("找不到默认播放设备\n");
        enumerator->Release();
        midiOutClose(midi);
        return 1;
    }

    // 先启动采集线程，再开始演奏（多录 0.3s 预滚 + 2.5s 尾音）
    std::thread cap(captureThread, device);
    Sleep(300);

    mr = midiOutShortMsg(midi, 0xC0 | (27 << 8)); // Program 28（1-based）= Electric Guitar (clean)
    if (mr != MMSYSERR_NOERROR) std::printf("program change failed: %u\n", static_cast<unsigned>(mr));

    const auto events = buildBluesPhrase();
    const uint32_t totalMs = events.empty() ? 0 : events.back().atMs + 2500;
    const uint32_t startTick = GetTickCount();
    size_t next = 0;
    while (true) {
        const uint32_t elapsed = GetTickCount() - startTick;
        while (next < events.size() && events[next].atMs <= elapsed) {
            midiOutShortMsg(midi, events[next].msg);
            ++next;
        }
        if (elapsed >= totalMs) break;
        Sleep(5);
    }

    g_capturing = false;
    cap.join();

    midiOutReset(midi);
    midiOutClose(midi);
    device->Release();
    enumerator->Release();
    CoUninitialize();

    if (g_captureRate != kSampleRate) {
        std::printf("注意：设备采样率 %u，不是 48000；render_wav 会自动重采样\n",
                    g_captureRate);
    }
    writeWav("out/gm_guitar_dry.wav", g_left, g_right, g_captureRate);
    return 0;
}
