// ============================================================================
// PC 试听工具：读取一个 WAV（手机/声卡录的吉他），过一遍效果器，写成新 WAV。
//
// 用法：
//   out\render_wav.exe 输入.wav 输出.wav [clean|crunch|lead]
//
// 支持：PCM 8/16/24/32bit、32bit float、单/双声道、任意采样率
//       （内部线性重采样到 48kHz；单声道会自动复制到左右声道）
//
// 例：
//   out\render_wav.exe my_guitar.wav my_tone.wav crunch
// 然后用任意播放器听 my_tone.wav。
// ============================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "audio/audio_engine.h"
#include "dsp/cab_ir.h"
#include "pc/demo_presets.h"
#include "pc/wav_writer.h"
#include "preset/preset.h"

namespace {

constexpr uint32_t kSampleRate = 48000;
constexpr size_t kBlock = 64;

struct WavData {
    std::vector<float> left;
    std::vector<float> right;
    uint32_t sampleRate = 0;
    uint16_t channels = 0;
};

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

float decodeSample(const uint8_t* p, uint16_t bits, uint16_t format) {
    if (format == 3 && bits == 32) { // IEEE float
        float v = 0.0f;
        std::memcpy(&v, p, 4);
        return v;
    }
    switch (bits) {
    case 8:
        return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
    case 16: {
        int16_t v = 0;
        std::memcpy(&v, p, 2);
        return static_cast<float>(v) / 32768.0f;
    }
    case 24: {
        int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) |
                    (static_cast<int32_t>(p[2]) << 16);
        if (v & 0x800000) v |= 0xFF000000; // 符号扩展
        return static_cast<float>(v) / 8388608.0f;
    }
    case 32: {
        int32_t v = 0;
        std::memcpy(&v, p, 4);
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    default:
        return 0.0f;
    }
}

bool loadWav(const char* path, WavData& out) {
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        std::printf("无法打开输入文件: %s\n", path);
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < 44) {
        std::fclose(f);
        std::printf("不是有效的 WAV 文件\n");
        return false;
    }
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (std::fread(data.data(), 1, data.size(), f) != data.size()) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);

    if (std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        std::printf("不是有效的 WAV 文件（缺少 RIFF/WAVE）\n");
        return false;
    }

    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t sampleRate = 0;
    const uint8_t* samples = nullptr;
    size_t sampleBytes = 0;

    size_t pos = 12;
    while (pos + 8 <= data.size()) {
        const uint8_t* chunk = data.data() + pos;
        const uint32_t chunkSize = readU32(chunk + 4);
        const uint8_t* body = chunk + 8;
        if (pos + 8 + chunkSize > data.size()) break;

        if (std::memcmp(chunk, "fmt ", 4) == 0 && chunkSize >= 16) {
            format = readU16(body);
            channels = readU16(body + 2);
            sampleRate = readU32(body + 4);
            bits = readU16(body + 14);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            samples = body;
            sampleBytes = chunkSize;
        }
        pos += 8 + chunkSize + (chunkSize & 1u); // chunk 按 2 字节对齐
    }

    if (samples == nullptr || sampleRate == 0 || channels == 0 || bits == 0) {
        std::printf("WAV 中找不到 fmt/data 块\n");
        return false;
    }
    if (format != 1 && format != 3) {
        std::printf("不支持的 WAV 格式（format=%u），请另存为 PCM 或 float WAV\n",
                    static_cast<unsigned>(format));
        return false;
    }

    const size_t bytesPerSample = bits / 8u;
    const size_t frameBytes = bytesPerSample * channels;
    const size_t frames = frameBytes ? sampleBytes / frameBytes : 0;
    if (frames == 0) {
        std::printf("WAV 没有音频数据\n");
        return false;
    }

    out.left.resize(frames);
    out.right.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* frame = samples + i * frameBytes;
        const float l = decodeSample(frame, bits, format);
        const float r = (channels >= 2) ? decodeSample(frame + bytesPerSample, bits, format) : l;
        out.left[i] = l;
        out.right[i] = r;
    }
    out.sampleRate = sampleRate;
    out.channels = channels;

    std::printf("输入: %s\n", path);
    std::printf("  %u Hz, %u 声道, %u bit, %.2f 秒\n", static_cast<unsigned>(sampleRate),
                static_cast<unsigned>(channels), static_cast<unsigned>(bits),
                static_cast<double>(frames) / static_cast<double>(sampleRate));
    return true;
}

void resampleTo48k(const WavData& in, std::vector<float>& outL, std::vector<float>& outR) {
    if (in.sampleRate == kSampleRate) {
        outL = in.left;
        outR = in.right;
        return;
    }
    const double ratio = static_cast<double>(kSampleRate) / static_cast<double>(in.sampleRate);
    const size_t outFrames = static_cast<size_t>(static_cast<double>(in.left.size()) * ratio);
    outL.resize(outFrames);
    outR.resize(outFrames);

    // 线性插值（试听足够；若要高保真可换 sinc 重采样）
    for (size_t i = 0; i < outFrames; ++i) {
        const double srcPos = static_cast<double>(i) / ratio;
        const size_t i0 = static_cast<size_t>(srcPos);
        const size_t i1 = std::min(i0 + 1, in.left.size() - 1);
        const float frac = static_cast<float>(srcPos - static_cast<double>(i0));
        outL[i] = in.left[i0] + (in.left[i1] - in.left[i0]) * frac;
        outR[i] = in.right[i0] + (in.right[i1] - in.right[i0]) * frac;
    }
    std::printf("  重采样 %.2f kHz -> 48 kHz, %.2f 秒\n",
                static_cast<double>(in.sampleRate) / 1000.0,
                static_cast<double>(outFrames) / static_cast<double>(kSampleRate));
}

bool makePreset(const std::string& name, fx::Preset& preset) {
    if (name == "dry") {
        preset = demopresets::makeDry();
    } else if (name == "clean") {
        preset = demopresets::makeClean();
    } else if (name == "crunch") {
        preset = demopresets::makeCrunch();
    } else if (name == "lead") {
        preset = demopresets::makeLead();
    } else if (name == "gdd") {
        preset = demopresets::makeGateDriveDelay();
    } else if (name == "gddw") {
        preset = demopresets::makeGateDriveDelayWet();
    } else {
        return false;
    }
    return true;
}

// 加载真实箱体 IR（WAV），截断到引擎上限（默认 512/可配 1024 抽头），并按频响峰值归一化
bool loadCabIr(const char* path, std::vector<float>& ir) {
    WavData wav;
    if (!loadWav(path, wav)) return false;
    std::vector<float> l, r;
    resampleTo48k(wav, l, r);
    const size_t n = std::min<size_t>(l.size(), fx::CabIr::kMaxTaps);
    if (n < 16) {
        std::printf("IR 太短（%zu 抽头），至少需要 16\n", n);
        return false;
    }
    ir.resize(n);
    for (size_t i = 0; i < n; ++i) ir[i] = 0.5f * (l[i] + r[i]);

    const double twoPi = 2.0 * 3.14159265358979323846;
    double maxMag = 0.0;
    for (int p = 0; p < 64; ++p) {
        const double f = 40.0 * std::pow(12000.0 / 40.0, p / 63.0);
        const double w = twoPi * f / static_cast<double>(kSampleRate);
        double re = 0.0, im = 0.0;
        for (size_t k = 0; k < n; ++k) {
            const double ph = w * static_cast<double>(k);
            re += static_cast<double>(ir[k]) * std::cos(ph);
            im -= static_cast<double>(ir[k]) * std::sin(ph);
        }
        maxMag = std::max(maxMag, std::sqrt(re * re + im * im));
    }
    if (maxMag > 1.0e-9) {
        const float norm = static_cast<float>(1.0 / maxMag);
        for (float& v : ir) v *= norm;
    }
    std::printf("IR: %s, %zu 抽头（原始 %zu，超出部分已截断）\n", path, n,
                static_cast<size_t>(l.size()));
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("用法: %s <输入.wav> <输出.wav> [dry|clean|crunch|lead|gdd|gddw] [--ir 箱体IR.wav]\n", argv[0]);
        std::printf("例:   %s my_guitar.wav my_tone.wav crunch\n", argv[0]);
        std::printf("例:   %s my_guitar.wav my_tone.wav lead --ir 4x12_sm57.wav\n", argv[0]);
        return 1;
    }

    WavData input;
    if (!loadWav(argv[1], input)) return 1;

    std::vector<float> left, right;
    resampleTo48k(input, left, right);
    if (left.empty()) {
        std::printf("音频为空\n");
        return 1;
    }

    fx::Preset preset;
    const std::string presetName = (argc > 3) ? argv[3] : "lead";
    if (!makePreset(presetName, preset)) {
        std::printf("未知预设: %s（可用: dry / clean / crunch / lead / gdd / gddw）\n", presetName.c_str());
        return 1;
    }
    std::printf("使用预设: %s\n", preset.name);

    // 可选：--ir path 加载真实箱体 IR
    std::string irPath;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ir") == 0 && i + 1 < argc) {
            irPath = argv[++i];
        } else {
            std::printf("未知参数: %s\n", argv[i]);
            return 1;
        }
    }

    fx::AudioEngine engine;
    if (!engine.prepare(static_cast<float>(kSampleRate), kBlock)) {
        std::printf("引擎初始化失败（内存不足？）\n");
        return 1;
    }
    engine.applyPresetImmediate(preset);
    engine.reset();

    if (!irPath.empty()) {
        std::vector<float> ir;
        if (!loadCabIr(irPath.c_str(), ir)) return 1;
        auto* cab = dynamic_cast<fx::CabIr*>(engine.chain().effect(fx::kSlotCab));
        if (cab == nullptr) {
            std::printf("加载 IR 失败：Cab 效果器不可用\n");
            return 1;
        }
        cab->loadIr(ir.data(), ir.size());
    }

    std::printf("整链算法延迟: %zu 采样 (%.2f ms)\n", engine.latencySamples(),
                static_cast<double>(engine.latencySamples()) * 1000.0 / kSampleRate);

    pc::WavWriter writer;
    if (!writer.open(argv[2], kSampleRate, 2)) {
        std::printf("无法写入输出文件: %s\n", argv[2]);
        return 1;
    }

    std::vector<float> outL(kBlock, 0.0f), outR(kBlock, 0.0f);
    float peak = 0.0f;
    double sumSq = 0.0;
    size_t count = 0;
    bool finite = true;

    for (size_t off = 0; off < left.size(); off += kBlock) {
        const size_t n = std::min(kBlock, left.size() - off);
        const float* in[2] = {left.data() + off, right.data() + off};
        float* out[2] = {outL.data(), outR.data()};
        engine.processBlock(in, out, n);
        writer.writePlanar(out, n);
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finite = false;
            peak = std::max(peak, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
            sumSq += static_cast<double>(outL[i]) * outL[i] + static_cast<double>(outR[i]) * outR[i];
            count += 2;
        }
    }
    writer.close();

    const double rms = std::sqrt(sumSq / static_cast<double>(std::max<size_t>(count, 1)));
    std::printf("输出: %s\n", argv[2]);
    std::printf("  峰值 %.3f  RMS %.3f  %s\n", peak, rms, finite ? "正常" : "含 NaN/Inf！");
    if (!finite) return 1;
    if (peak > 0.999f) {
        std::printf("  提示：输出接近满幅，播放时如有削波感可适当降低录音电平或主音量\n");
    }
    std::printf("完成，用任意播放器打开输出 WAV 试听。\n");
    return 0;
}
