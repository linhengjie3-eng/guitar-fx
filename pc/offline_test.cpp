// ============================================================================
// PC 离线测试 / 试听工具（不依赖任何音频硬件）
//
// 做的事情：
//   1. 单元测试：预设序列化、SPSC 队列、EQ 增益、2x 过采样器、失真谐波、
//      引擎延迟与整机旁路
//   2. 渲染演示音频：out/demo_clean.wav / demo_crunch.wav / demo_lead.wav
//   3. 性能基准：各效果器在 PC 上的实时率（仅作为算法成本的相对参考）
//
// 编译：在项目根目录运行 build_pc.bat，然后运行 out\fx_test.exe
// 输出：out/*.wav
// ============================================================================
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#include "audio/audio_engine.h"
#include "audio/param.h"
#include "audio/param_ids.h"
#include "audio/spsc_queue.h"
#include "dsp/cab_ir.h"
#include "dsp/chorus.h"
#include "dsp/delay.h"
#include "dsp/delay_line.h"
#include "dsp/drive.h"
#include "dsp/eq.h"
#include "dsp/gate.h"
#include "dsp/oversampler.h"
#include "dsp/reverb.h"
#include "pc/wav_writer.h"
#include "preset/preset.h"

using namespace fx;
using Clock = std::chrono::steady_clock;

namespace {

constexpr float kSampleRate = 48000.0f;
constexpr size_t kBlock = 48; // 模拟 MCU 上 1ms 左右的块大小

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

double goertzelPower(const float* x, size_t n, double freq, double sampleRate) {
    const double w = 2.0 * 3.14159265358979323846 * freq / sampleRate;
    const double coeff = 2.0 * std::cos(w);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (size_t i = 0; i < n; ++i) {
        s0 = static_cast<double>(x[i]) + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - coeff * s1 * s2;
}

bool allFinite(const std::vector<float>& v) {
    for (float x : v) {
        if (!std::isfinite(x)) return false;
    }
    return true;
}

// 演示音色构造函数在后面定义，这里先声明
Preset makeCleanPreset();
Preset makeCrunchPreset();
Preset makeLeadPreset();

// ---------------------------------------------------------------------------
// 测试 1：预设序列化 / CRC / 版本校验
// ---------------------------------------------------------------------------
void testPresetRoundtrip() {
    std::printf("\n== 预设序列化 ==\n");
    Preset p;
    p.init();
    p.setSlotEnabled(kSlotDelay, true);
    p.setParam(kSlotDrive, drive::kDrive, 0.77f);
    p.setParam(kSlotReverb, reverb::kMix, 0.42f);
    std::memcpy(p.name, "TestA", 6);
    p.masterGain = 0.66f;
    p.tempoBpm = 96.0f;

    uint8_t buf[Preset::kSerializedSize + 16];
    const size_t n = p.serialize(buf, sizeof(buf));
    check(n == Preset::kSerializedSize, "序列化长度正确");

    Preset q;
    check(q.deserialize(buf, n), "反序列化成功");
    check(q.param(kSlotDrive, drive::kDrive) == 0.77f, "参数往返一致");
    check(q.slotEnabled(kSlotDelay) && !q.slotEnabled(kSlotReverb), "插槽开关往返一致");
    check(std::memcmp(q.name, "TestA", 6) == 0, "预设名往返一致");
    check(q.masterGain == 0.66f && q.tempoBpm == 96.0f, "主音量/速度往返一致");

    buf[20] ^= 0xFFu;
    Preset r;
    check(!r.deserialize(buf, n), "CRC 校验能发现数据损坏");
    check(p.serialize(buf, 10) == 0, "缓冲区不足时拒绝序列化");

    // NaN/Inf 防护：含非法浮点的预设既不能写出，也不能读入
    Preset bad = p;
    bad.params[kSlotDrive][drive::kDrive] = std::nanf("");
    check(bad.serialize(buf, sizeof(buf)) == 0, "含 NaN 的预设拒绝序列化");

    Preset good;
    good.init();
    const size_t len = good.serialize(buf, sizeof(buf));
    const float nan = std::nanf("");
    std::memcpy(buf + 28, &nan, 4); // 偏移 28 = 第一个参数
    const uint32_t crc = crc32(buf, Preset::kSerializedSize - 4);
    std::memcpy(buf + Preset::kSerializedSize - 4, &crc, 4);
    Preset r2;
    check(!r2.deserialize(buf, len), "CRC 合法但含 NaN 的预设仍被拒绝");
}

// ---------------------------------------------------------------------------
// 测试 2：SPSC 队列
// ---------------------------------------------------------------------------
void testSpscQueue() {
    std::printf("\n== SPSC 队列 ==\n");
    SpscQueue<int, 4> q;
    check(q.push(1) && q.push(2) && q.push(3), "写入 3 个元素");
    check(!q.push(4), "容量满时写入返回 false（不阻塞）");
    int v = 0;
    check(q.pop(v) && v == 1, "先进先出 1");
    check(q.pop(v) && v == 2, "先进先出 2");
    check(q.push(4), "消费后可以继续写");
    check(q.pop(v) && v == 3, "先进先出 3");
    check(q.pop(v) && v == 4, "先进先出 4");
    check(!q.pop(v) && q.empty(), "队列空时 pop 返回 false");
}

// ---------------------------------------------------------------------------
// 测试 3：EQ 的低架增益是否正确（参数 0.9 -> +12dB，用直流精确验证）
// 说明：架式滤波器的“架频率”是增益中点（+6dB），不能拿接近架频率的
//       正弦去测满增益；直流处的增益才严格等于 ±15dB 映射值。
// ---------------------------------------------------------------------------
void testEqGain() {
    std::printf("\n== EQ 增益 ==\n");
    ParametricEq eq;
    eq.prepare(kSampleRate, 128);
    eq.setParam(eq::kLowGain, 0.9f); // -15..+15dB -> +12dB

    const size_t total = static_cast<size_t>(kSampleRate * 2.0f);
    std::vector<float> l(total, 0.5f), r(total, 0.5f); // 直流输入
    for (size_t off = 0; off < total; off += 128) {
        const size_t n = std::min<size_t>(128, total - off);
        float* bufs[2] = {l.data() + off, r.data() + off};
        eq.process(bufs, n);
    }

    double avg = 0.0;
    const size_t measure = 1000;
    for (size_t i = total - measure; i < total; ++i) avg += l[i];
    avg /= static_cast<double>(measure);
    const double gainDb = 20.0 * std::log10(avg / 0.5);
    std::printf("       直流实测增益: %.2f dB (期望 +12dB)\n", gainDb);
    check(std::fabs(gainDb - 12.0) < 0.3, "低架 EQ 增益正确");
    check(allFinite(l), "EQ 输出无 NaN/Inf");
}

// ---------------------------------------------------------------------------
// 测试 4：2x 过采样器延迟与通带增益
// ---------------------------------------------------------------------------
void testOversampler() {
    std::printf("\n== 2x 过采样器 ==\n");
    Oversampler2x os;
    os.prepare();

    std::vector<float> buf(512, 0.0f);
    buf[0] = 1.0f;
    os.process(buf.data(), buf.size(), [](float x) { return x; });

    size_t peakIdx = 0;
    float peak = 0.0f;
    for (size_t i = 0; i < buf.size(); ++i) {
        if (std::fabs(buf[i]) > peak) {
            peak = std::fabs(buf[i]);
            peakIdx = i;
        }
    }
    std::printf("       冲激峰值: %.3f @ index %zu (报告延迟 %d)\n", peak, peakIdx, Oversampler2x::latencySamples());
    check(static_cast<int>(peakIdx) == Oversampler2x::latencySamples(), "过采样器延迟与报告精确一致");
    check(peak > 0.7f && peak < 1.3f, "过采样器通带增益正常（约 1.0）");

    Oversampler2x os2;
    os2.prepare();
    std::vector<float> dc(4096, 1.0f);
    os2.process(dc.data(), dc.size(), [](float x) { return x; });
    double avg = 0.0;
    for (size_t i = 2048; i < 4096; ++i) avg += dc[i];
    avg /= 2048.0;
    std::printf("       直流增益: %.4f (期望 1.0)\n", avg);
    check(std::fabs(avg - 1.0) < 0.02, "过采样器直流增益为 1");
}

// ---------------------------------------------------------------------------
// 测试 5：失真效果产生谐波且输出稳定
// ---------------------------------------------------------------------------
void testDriveThd() {
    std::printf("\n== 失真与谐波 ==\n");
    Overdrive od;
    od.prepare(kSampleRate, 128);
    od.setParam(drive::kDrive, 0.6f);
    od.setParam(drive::kTone, 0.7f);
    od.setParam(drive::kLevel, 0.5f);

    const size_t total = static_cast<size_t>(kSampleRate * 2.0f);
    std::vector<float> l(total, 0.0f), r(total, 0.0f);
    for (size_t i = 0; i < total; ++i) {
        const float v = 0.2f * std::sin(2.0f * kPi * 440.0f * static_cast<float>(i) / kSampleRate);
        l[i] = r[i] = v;
    }
    for (size_t off = 0; off < total; off += 128) {
        const size_t n = std::min<size_t>(128, total - off);
        float* bufs[2] = {l.data() + off, r.data() + off};
        od.process(bufs, n);
    }

    const size_t measure = total / 2;
    const float* tail = l.data() + (total - measure);
    const double p1 = goertzelPower(tail, measure, 440.0, kSampleRate);
    const double p3 = goertzelPower(tail, measure, 1320.0, kSampleRate);
    const double p5 = goertzelPower(tail, measure, 2200.0, kSampleRate);
    const double thd = std::sqrt((p3 + p5) / (p1 + 1e-12));
    std::printf("       三次谐波 THD 估计: %.1f%%\n", thd * 100.0);
    check(thd > 0.05, "tanh 削波产生明显谐波");
    check(allFinite(l), "失真输出无 NaN/Inf");

    float peak = 0.0f;
    for (float x : l) peak = std::max(peak, std::fabs(x));
    check(peak < 1.5f, "失真输出电平稳定（不会发散）");
}

// ---------------------------------------------------------------------------
// 测试 6：引擎延迟 / 旁路延迟补偿 / 整机旁路
// ---------------------------------------------------------------------------
void testEngineLatencyAndBypass() {
    std::printf("\n== 引擎延迟与旁路 ==\n");
    AudioEngine engine;
    check(engine.prepare(kSampleRate, kBlock), "引擎初始化成功");
    std::printf("       整链延迟: %zu 采样 (%.2f ms)\n", engine.latencySamples(),
                engine.latencySamples() * 1000.0f / kSampleRate);
    check(engine.latencySamples() == static_cast<size_t>(Oversampler2x::latencySamples()),
          "整链延迟 = 2x 过采样器延迟");

    // 只开驱动，注入冲激，验证输出峰值位置 = 报告延迟
    auto impulsePeak = [&](bool driveOn) -> size_t {
        Preset p;
        p.init();
        p.enabledMask = 0;
        p.setSlotEnabled(kSlotDrive, driveOn);
        p.masterGain = 1.0f;
        engine.applyPresetImmediate(p);
        engine.reset();

        const size_t total = 256;
        std::vector<float> inL(total, 0.0f), inR(total, 0.0f), outL(total, 0.0f), outR(total, 0.0f);
        inL[0] = inR[0] = 0.5f;
        for (size_t off = 0; off < total; off += kBlock) {
            const size_t n = std::min(kBlock, total - off);
            const float* in[2] = {inL.data() + off, inR.data() + off};
            float* out[2] = {outL.data() + off, outR.data() + off};
            engine.processBlock(in, out, n);
        }
        size_t idx = 0;
        float peak = 0.0f;
        for (size_t i = 0; i < total; ++i) {
            if (std::fabs(outL[i]) > peak) {
                peak = std::fabs(outL[i]);
                idx = i;
            }
        }
        return idx;
    };

    const size_t onIdx = impulsePeak(true);
    std::printf("       驱动开启时冲激峰值位置: %zu\n", onIdx);
    check(std::abs(static_cast<int>(onIdx) - Oversampler2x::latencySamples()) <= 2, "驱动开启延迟正确");

    const size_t offIdx = impulsePeak(false);
    std::printf("       驱动旁路时冲激峰值位置: %zu\n", offIdx);
    check(static_cast<int>(offIdx) == Oversampler2x::latencySamples(),
          "驱动旁路后整链延迟不变（延迟补偿精确对齐）");

    // 更严格的旁路对齐检查：直接测效果链（绕开引擎的主音量/DC 阻断），
    // 只开驱动再旁路它，链输出应严格等于输入延迟整链延迟
    {
        Preset p2;
        p2.init();
        p2.enabledMask = 0;
        p2.setSlotEnabled(kSlotDrive, true);
        p2.masterGain = 1.0f;
        engine.applyPresetImmediate(p2);
        engine.setSlotEnabled(kSlotDrive, false);
        engine.reset();

        const size_t total = 512;
        std::vector<float> inL(total, 0.0f), inR(total, 0.0f), outL(total, 0.0f), outR(total, 0.0f);
        for (size_t i = 0; i < total; ++i) {
            const float v = 0.1f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(i) / kSampleRate);
            inL[i] = inR[i] = v;
        }
        outL = inL;
        outR = inR;
        for (size_t off = 0; off < total; off += kBlock) {
            const size_t n = std::min(kBlock, total - off);
            float* bufs[2] = {outL.data() + off, outR.data() + off};
            engine.chain().process(bufs, n);
        }
        const size_t lat = engine.chain().latencySamples();
        double maxErr = 0.0;
        for (size_t i = lat + 4; i < total; ++i) {
            maxErr = std::max(maxErr, static_cast<double>(std::fabs(outL[i] - inL[i - lat])));
        }
        std::printf("       单插槽旁路延迟对齐误差: %.2e\n", maxErr);
        check(maxErr < 1.0e-6, "单插槽旁路干声延迟精确对齐");
    }

    // 整机旁路：输出应等于输入延迟整链延迟后的信号（主音量设为 1 便于精确比较）
    Preset p;
    p.init();
    p.masterGain = 1.0f;
    engine.applyPresetImmediate(p);
    engine.setPedalBypass(true);
    engine.reset();

    const size_t total = 512;
    std::vector<float> inL(total, 0.0f), inR(total, 0.0f), outL(total, 0.0f), outR(total, 0.0f);
    for (size_t i = 0; i < total; ++i) {
        const float v = 0.1f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(i) / kSampleRate);
        inL[i] = inR[i] = v;
    }
    for (size_t off = 0; off < total; off += kBlock) {
        const size_t n = std::min(kBlock, total - off);
        const float* in[2] = {inL.data() + off, inR.data() + off};
        float* out[2] = {outL.data() + off, outR.data() + off};
        engine.processBlock(in, out, n);
    }
    const size_t lat = engine.latencySamples();
    double maxErr = 0.0;
    for (size_t i = lat + 8; i < total; ++i) {
        maxErr = std::max(maxErr, static_cast<double>(std::fabs(outL[i] - inL[i - lat])));
    }
    std::printf("       整机旁路与输入延迟信号的最大误差: %.2e\n", maxErr);
    check(maxErr < 1.0e-5, "整机旁路输出 = 输入（保持恒定延迟）");
}

// ---------------------------------------------------------------------------
// 测试 7：数值健壮性（NaN/Inf 防护）
// ---------------------------------------------------------------------------
void testNumericRobustness() {
    std::printf("\n== 数值健壮性 ==\n");
    check(clamp01(std::nanf("")) == 0.0f, "clamp01 拦截 NaN");
    check(clampf(std::nanf(""), 40.0f, 240.0f) == 40.0f, "clampf 拦截 NaN");

    Overdrive od;
    od.prepare(kSampleRate, kBlock);
    od.setParam(drive::kDrive, std::nanf(""));
    check(od.getParam(drive::kDrive) == 0.0f, "NaN 参数被拒绝（回到安全值）");

    DelayLine line;
    check(line.prepare(100), "延迟线分配成功");
    check(line.read(std::nanf("")) == 0.0f, "DelayLine 拒绝 NaN 延迟（避免 UB）");
    line.write(1.0f);
    check(std::isfinite(line.read(1.0f)), "延迟线正常读取");

    // CabIr 拒绝含 NaN 的 IR
    CabIr cab;
    cab.prepare(kSampleRate, kBlock);
    cab.setParam(cab::kMix, 0.8f);
    std::vector<float> ir(64, 0.0f);
    ir[0] = 1.0f;
    ir[5] = std::nanf("");
    cab.loadIr(ir.data(), ir.size());
    std::vector<float> l(64, 0.1f), r(64, 0.1f);
    float* bufs[2] = {l.data(), r.data()};
    cab.process(bufs, 64);
    check(allFinite(l) && allFinite(r), "含 NaN 的 IR 被拒绝后输出正常");
}

// ---------------------------------------------------------------------------
// 测试 8：交错接口 / 原地处理 与 planar 接口一致性
// ---------------------------------------------------------------------------
void testInterleavedAndInPlace() {
    std::printf("\n== 交错与原地处理 ==\n");
    const Preset preset = makeLeadPreset();
    const size_t frames = 4800;
    std::vector<float> mono(frames);
    for (size_t i = 0; i < frames; ++i) {
        mono[i] = 0.2f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(i) / kSampleRate) +
                  0.1f * std::sin(2.0f * kPi * 440.0f * static_cast<float>(i) / kSampleRate);
    }

    auto setupEngine = [&](AudioEngine& e) {
        const bool ok = e.prepare(kSampleRate, kBlock);
        e.applyPresetImmediate(preset);
        e.reset();
        return ok;
    };

    // 基准：planar 输入输出
    AudioEngine e1;
    check(setupEngine(e1), "基准引擎初始化成功");
    std::vector<float> refL(frames, 0.0f), refR(frames, 0.0f);
    for (size_t off = 0; off < frames; off += kBlock) {
        const size_t n = std::min(kBlock, frames - off);
        const float* in[2] = {mono.data() + off, mono.data() + off};
        float* out[2] = {refL.data() + off, refR.data() + off};
        e1.processBlock(in, out, n);
    }

    // 交错接口
    AudioEngine e2;
    check(setupEngine(e2), "交错引擎初始化成功");
    std::vector<float> interIn(frames * 2, 0.0f), interOut(frames * 2, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        interIn[2 * i] = mono[i];
        interIn[2 * i + 1] = mono[i];
    }
    for (size_t off = 0; off < frames; off += kBlock) {
        const size_t n = std::min(kBlock, frames - off);
        e2.processInterleaved(interIn.data() + off * 2, interOut.data() + off * 2, n);
    }
    double maxErr = 0.0;
    for (size_t i = 0; i < frames; ++i) {
        maxErr = std::max(maxErr, static_cast<double>(std::fabs(interOut[2 * i] - refL[i])));
        maxErr = std::max(maxErr, static_cast<double>(std::fabs(interOut[2 * i + 1] - refR[i])));
    }
    std::printf("       交错 vs planar 最大误差: %.2e\n", maxErr);
    check(maxErr < 1.0e-6, "交错接口与 planar 接口输出一致");

    // 原地处理（in == out）
    AudioEngine e3;
    check(setupEngine(e3), "原地引擎初始化成功");
    std::vector<float> inPlaceL = mono;
    std::vector<float> inPlaceR = mono;
    for (size_t off = 0; off < frames; off += kBlock) {
        const size_t n = std::min(kBlock, frames - off);
        const float* in[2] = {inPlaceL.data() + off, inPlaceR.data() + off};
        float* out[2] = {inPlaceL.data() + off, inPlaceR.data() + off};
        e3.processBlock(in, out, n);
    }
    maxErr = 0.0;
    for (size_t i = 0; i < frames; ++i) {
        maxErr = std::max(maxErr, static_cast<double>(std::fabs(inPlaceL[i] - refL[i])));
        maxErr = std::max(maxErr, static_cast<double>(std::fabs(inPlaceR[i] - refR[i])));
    }
    std::printf("       原地 vs 分离缓冲最大误差: %.2e\n", maxErr);
    check(maxErr < 1.0e-6, "原地处理与分离缓冲输出一致");
}

// ---------------------------------------------------------------------------
// 测试 9：参数连续扫描时输出稳定（无爆音/无发散）
// ---------------------------------------------------------------------------
void testParameterSweep() {
    std::printf("\n== 参数扫描稳定性 ==\n");
    AudioEngine engine;
    check(engine.prepare(kSampleRate, kBlock), "扫描引擎初始化成功");

    Preset p = makeLeadPreset();
    p.enabledMask = 0; // 关掉高增益失真，专注测试平滑链路
    p.setSlotEnabled(kSlotEq, true);
    p.setSlotEnabled(kSlotDelay, true);
    p.setSlotEnabled(kSlotReverb, true);
    p.setSlotEnabled(kSlotCab, true);
    engine.applyPresetImmediate(p);
    engine.reset();

    const size_t frames = 48000; // 1 秒
    std::vector<float> outL(kBlock, 0.0f), outR(kBlock, 0.0f);
    std::vector<float> blockIn(kBlock, 0.0f);
    bool finite = true;
    float peak = 0.0f;
    float prev = 0.0f;
    int bigJumps = 0;

    for (size_t off = 0; off < frames; off += kBlock) {
        const size_t n = std::min(kBlock, frames - off);
        const float t = static_cast<float>(off) / static_cast<float>(frames);
        const float lfo = std::sin(2.0f * kPi * t);

        engine.setSlotParam(kSlotReverb, reverb::kPreDelay, 0.5f + 0.5f * lfo);
        engine.setSlotParam(kSlotReverb, reverb::kSize, 0.5f + 0.4f * lfo);
        engine.setSlotParam(kSlotEq, eq::kMidFreq, 0.5f + 0.45f * lfo);
        engine.setSlotParam(kSlotDelay, delay::kTone, 0.5f + 0.45f * lfo);
        engine.setSlotParam(kSlotDelay, delay::kTime, 0.3f + 0.2f * lfo);
        engine.setSlotParam(kSlotCab, cab::kHighCut, 0.4f + 0.3f * lfo);

        for (size_t i = 0; i < n; ++i) {
            const size_t idx = off + i;
            blockIn[i] = 0.25f * std::sin(2.0f * kPi * 220.0f * static_cast<float>(idx) / kSampleRate);
        }
        const float* in[2] = {blockIn.data(), blockIn.data()};
        float* out[2] = {outL.data(), outR.data()};
        engine.processBlock(in, out, n);

        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finite = false;
            peak = std::max(peak, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
            if (off > 0) {
                if (std::fabs(outL[i] - prev) > 0.5f) ++bigJumps;
                prev = outL[i];
            }
        }
    }
    std::printf("       峰值 %.2f，大幅跳变 %d 次\n", peak, bigJumps);
    check(finite, "参数扫描输出无 NaN/Inf");
    check(peak < 2.0f, "参数扫描输出不发散");
    check(bigJumps < 10, "参数扫描无爆音（无大幅跳变）");
}

// ---------------------------------------------------------------------------
// 测试 10：初始化参数校验
// ---------------------------------------------------------------------------
void testPrepareValidation() {
    std::printf("\n== 初始化参数校验 ==\n");
    AudioEngine e;
    check(!e.prepare(0.0f, kBlock), "采样率为 0 时拒绝初始化");
    check(!e.prepare(400000.0f, kBlock), "采样率超出范围时拒绝初始化");
    check(!e.prepare(kSampleRate, 0), "块大小为 0 时拒绝初始化");
    check(e.prepare(kSampleRate, kBlock), "合法参数初始化成功");
}

// ---------------------------------------------------------------------------
// 演示音色
// ---------------------------------------------------------------------------
Preset makeCleanPreset() {
    Preset p;
    p.init();
    std::memcpy(p.name, "Clean", 6);
    p.enabledMask = 0;
    p.setSlotEnabled(kSlotEq, true);
    p.setParam(kSlotEq, eq::kLowGain, 0.52f);
    p.setParam(kSlotEq, eq::kMidGain, 0.5f);
    p.setParam(kSlotEq, eq::kMidFreq, 0.55f);
    p.setParam(kSlotEq, eq::kHighGain, 0.56f);
    p.setSlotEnabled(kSlotDelay, true);
    p.setParam(kSlotDelay, delay::kTime, 0.32f);
    p.setParam(kSlotDelay, delay::kFeedback, 0.2f);
    p.setParam(kSlotDelay, delay::kTone, 0.5f);
    p.setParam(kSlotDelay, delay::kMix, 0.08f);
    p.setSlotEnabled(kSlotReverb, true);
    p.setParam(kSlotReverb, reverb::kSize, 0.45f);
    p.setParam(kSlotReverb, reverb::kDamping, 0.55f);
    p.setParam(kSlotReverb, reverb::kMix, 0.12f);
    p.setParam(kSlotReverb, reverb::kPreDelay, 0.3f);
    p.setSlotEnabled(kSlotCab, true);
    p.setParam(kSlotCab, cab::kMix, 0.75f);
    p.setParam(kSlotCab, cab::kHighCut, 0.55f);
    p.setParam(kSlotCab, cab::kLowCut, 0.3f);
    p.masterGain = 0.85f;
    return p;
}

Preset makeCrunchPreset() {
    Preset p;
    p.init();
    std::memcpy(p.name, "Crunch", 7);
    p.enabledMask = 0;
    p.setSlotEnabled(kSlotGate, true);
    p.setParam(kSlotGate, gate::kThreshold, 0.2f);
    p.setParam(kSlotGate, gate::kRelease, 0.35f);
    p.setSlotEnabled(kSlotEq, true);
    p.setParam(kSlotEq, eq::kLowGain, 0.6f);
    p.setParam(kSlotEq, eq::kMidGain, 0.54f);
    p.setParam(kSlotEq, eq::kMidFreq, 0.45f);
    p.setParam(kSlotEq, eq::kHighGain, 0.56f);
    p.setSlotEnabled(kSlotDrive, true);
    p.setParam(kSlotDrive, drive::kDrive, 0.5f);
    p.setParam(kSlotDrive, drive::kTone, 0.55f);
    p.setParam(kSlotDrive, drive::kLevel, 0.5f);
    p.setSlotEnabled(kSlotReverb, true);
    p.setParam(kSlotReverb, reverb::kSize, 0.35f);
    p.setParam(kSlotReverb, reverb::kDamping, 0.6f);
    p.setParam(kSlotReverb, reverb::kMix, 0.1f);
    p.setSlotEnabled(kSlotCab, true);
    p.setParam(kSlotCab, cab::kMix, 0.85f);
    p.setParam(kSlotCab, cab::kHighCut, 0.5f);
    p.setParam(kSlotCab, cab::kLowCut, 0.3f);
    p.masterGain = 0.8f;
    return p;
}

Preset makeLeadPreset() {
    Preset p;
    p.init();
    std::memcpy(p.name, "Lead", 5);
    p.enabledMask = 0;
    p.setSlotEnabled(kSlotGate, true);
    p.setParam(kSlotGate, gate::kThreshold, 0.25f);
    p.setParam(kSlotGate, gate::kRelease, 0.4f);
    p.setSlotEnabled(kSlotEq, true);
    p.setParam(kSlotEq, eq::kLowGain, 0.55f);
    p.setParam(kSlotEq, eq::kMidGain, 0.6f);
    p.setParam(kSlotEq, eq::kMidFreq, 0.55f);
    p.setParam(kSlotEq, eq::kHighGain, 0.53f);
    p.setSlotEnabled(kSlotDrive, true);
    p.setParam(kSlotDrive, drive::kDrive, 0.62f);
    p.setParam(kSlotDrive, drive::kTone, 0.5f);
    p.setParam(kSlotDrive, drive::kLevel, 0.55f);
    p.setSlotEnabled(kSlotChorus, true);
    p.setParam(kSlotChorus, chorus::kRate, 0.3f);
    p.setParam(kSlotChorus, chorus::kDepth, 0.35f);
    p.setParam(kSlotChorus, chorus::kMix, 0.18f);
    p.setSlotEnabled(kSlotDelay, true);
    p.setParam(kSlotDelay, delay::kTime, 0.36f);
    p.setParam(kSlotDelay, delay::kFeedback, 0.4f);
    p.setParam(kSlotDelay, delay::kTone, 0.55f);
    p.setParam(kSlotDelay, delay::kMix, 0.28f);
    p.setSlotEnabled(kSlotReverb, true);
    p.setParam(kSlotReverb, reverb::kSize, 0.55f);
    p.setParam(kSlotReverb, reverb::kDamping, 0.5f);
    p.setParam(kSlotReverb, reverb::kMix, 0.16f);
    p.setParam(kSlotReverb, reverb::kPreDelay, 0.25f);
    p.setSlotEnabled(kSlotCab, true);
    p.setParam(kSlotCab, cab::kMix, 0.85f);
    p.setParam(kSlotCab, cab::kHighCut, 0.52f);
    p.setParam(kSlotCab, cab::kLowCut, 0.32f);
    p.masterGain = 0.8f;
    return p;
}

// 生成一段“吉他感”的演示音频：基频 + 谐波 + 拨弦包络，节拍序列
std::vector<float> makeGuitarRiff(float seconds) {
    const size_t total = static_cast<size_t>(kSampleRate * seconds);
    std::vector<float> out(total, 0.0f);
    const float notes[] = {82.41f, 110.00f, 146.83f, 196.00f, 146.83f, 110.00f, 82.41f, 196.00f};
    const float segSec = 0.75f;

    for (size_t seg = 0; seg * segSec < seconds; ++seg) {
        const size_t start = static_cast<size_t>(seg * segSec * kSampleRate);
        if (start >= total) break;
        const size_t len = std::min(static_cast<size_t>(segSec * kSampleRate), total - start);
        const float f0 = notes[seg % 8];
        const bool palm = (seg % 3) == 2;
        const float tau = palm ? 0.12f : 0.38f;

        for (size_t i = 0; i < len; ++i) {
            const float t = static_cast<float>(i) / kSampleRate;
            const float attack = std::min(1.0f, t / 0.004f);
            const float env = attack * std::exp(-t / tau);
            float s = 0.0f;
            for (int h = 1; h <= 10; ++h) {
                const float phase = 0.7f * static_cast<float>(h);
                s += std::sin(2.0f * kPi * f0 * static_cast<float>(h) * t + phase) /
                     std::pow(static_cast<float>(h), 1.3f);
            }
            out[start + i] += s * env * 0.3f;
        }
    }

    float peak = 0.0f;
    for (float v : out) peak = std::max(peak, std::fabs(v));
    if (peak > 1.0e-6f) {
        const float norm = 0.5f / peak;
        for (float& v : out) v *= norm;
    }
    return out;
}

void renderToWav(const char* path, const Preset& preset, const std::vector<float>& input) {
    AudioEngine engine;
    engine.prepare(kSampleRate, kBlock);
    engine.applyPresetImmediate(preset);
    engine.reset();

    pc::WavWriter wav;
    if (!wav.open(path, static_cast<uint32_t>(kSampleRate), 2)) {
        std::printf("       无法写入 %s\n", path);
        ++g_failures;
        return;
    }

    std::vector<float> outL(kBlock, 0.0f), outR(kBlock, 0.0f);
    float peak = 0.0f;
    double sumSq = 0.0;
    size_t count = 0;
    bool finite = true;

    for (size_t off = 0; off < input.size(); off += kBlock) {
        const size_t n = std::min(kBlock, input.size() - off);
        const float* in[2] = {input.data() + off, input.data() + off};
        float* out[2] = {outL.data(), outR.data()};
        engine.processBlock(in, out, n);
        wav.writePlanar(out, n);
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finite = false;
            peak = std::max(peak, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
            sumSq += static_cast<double>(outL[i]) * outL[i] + static_cast<double>(outR[i]) * outR[i];
            count += 2;
        }
    }
    wav.close();
    const double rms = std::sqrt(sumSq / static_cast<double>(std::max<size_t>(count, 1)));
    std::printf("       %-28s 峰值 %.2f  RMS %.3f\n", path, peak, rms);
    if (!finite) {
        std::printf("       [FAIL] %s 输出含 NaN/Inf\n", path);
        ++g_failures;
    }
}

// ---------------------------------------------------------------------------
// 性能基准（PC），仅用于比较各算法相对开销
// ---------------------------------------------------------------------------
template <typename Fx>
void benchEffect(const char* name, Fx& fx) {
    fx.prepare(kSampleRate, kBlock);
    fx.reset();
    std::vector<float> l(kBlock, 0.0f), r(kBlock, 0.0f);
    const double audioSec = 5.0;
    const size_t blocks = static_cast<size_t>(kSampleRate * audioSec / kBlock);
    float phase = 0.0f;
    const float phaseInc = 2.0f * kPi * 220.0f / kSampleRate;

    const auto t0 = Clock::now();
    for (size_t b = 0; b < blocks; ++b) {
        for (size_t i = 0; i < kBlock; ++i) {
            phase += phaseInc;
            if (phase > 2.0f * kPi) phase -= 2.0f * kPi;
            const float v = 0.3f * std::sin(phase);
            l[i] = v;
            r[i] = v;
        }
        float* bufs[2] = {l.data(), r.data()};
        fx.process(bufs, kBlock);
    }
    const auto t1 = Clock::now();
    const double wall = std::chrono::duration<double>(t1 - t0).count();
    std::printf("       %-8s 实时率 %6.1fx   (5s 音频耗时 %.3fs)\n", name, audioSec / wall, wall);
}

void benchChain(const Preset& preset) {
    AudioEngine engine;
    engine.prepare(kSampleRate, kBlock);
    engine.applyPresetImmediate(preset);
    engine.reset();

    const double audioSec = 5.0;
    const size_t blocks = static_cast<size_t>(kSampleRate * audioSec / kBlock);
    std::vector<float> in(kBlock, 0.0f), outL(kBlock, 0.0f), outR(kBlock, 0.0f);
    float phase = 0.0f;
    const float phaseInc = 2.0f * kPi * 220.0f / kSampleRate;

    const auto t0 = Clock::now();
    for (size_t b = 0; b < blocks; ++b) {
        for (size_t i = 0; i < kBlock; ++i) {
            phase += phaseInc;
            if (phase > 2.0f * kPi) phase -= 2.0f * kPi;
            in[i] = 0.3f * std::sin(phase);
        }
        const float* pin[2] = {in.data(), in.data()};
        float* pout[2] = {outL.data(), outR.data()};
        engine.processBlock(pin, pout, kBlock);
    }
    const auto t1 = Clock::now();
    const double wall = std::chrono::duration<double>(t1 - t0).count();
    std::printf("       完整效果链   实时率 %6.1fx   (5s 音频耗时 %.3fs)\n", audioSec / wall, wall);
}

} // namespace

int main() {
    std::printf("=== 电吉他综合效果器 DSP 骨架 · PC 离线测试 ===\n");
    std::printf("采样率 %.0f Hz, 块大小 %zu 采样\n", kSampleRate, kBlock);

    testPresetRoundtrip();
    testSpscQueue();
    testEqGain();
    testOversampler();
    testDriveThd();
    testEngineLatencyAndBypass();
    testNumericRobustness();
    testInterleavedAndInPlace();
    testParameterSweep();
    testPrepareValidation();

    std::printf("\n== 渲染演示音频 ==\n");
    std::error_code ec;
    std::filesystem::create_directories("out", ec);
    const std::vector<float> riff = makeGuitarRiff(8.0f);
    renderToWav("out/demo_test_clean.wav", makeCleanPreset(), riff);
    renderToWav("out/demo_test_crunch.wav", makeCrunchPreset(), riff);
    renderToWav("out/demo_test_lead.wav", makeLeadPreset(), riff);

    std::printf("\n== 算法开销参考（PC x86，不是 MCU 数据）==\n");
    {
        NoiseGate gate;
        gate.setParam(gate::kThreshold, 0.3f);
        benchEffect("Gate", gate);
    }
    {
        ParametricEq eq;
        eq.setParam(eq::kLowGain, 0.6f);
        eq.setParam(eq::kHighGain, 0.6f);
        benchEffect("EQ", eq);
    }
    {
        Overdrive od;
        od.setParam(drive::kDrive, 0.6f);
        benchEffect("Drive", od);
    }
    {
        Chorus ch;
        ch.setParam(chorus::kMix, 0.5f);
        benchEffect("Chorus", ch);
    }
    {
        DelayFx dl;
        dl.setParam(delay::kMix, 0.3f);
        benchEffect("Delay", dl);
    }
    {
        Reverb rv;
        rv.setParam(reverb::kMix, 0.3f);
        benchEffect("Reverb", rv);
    }
    {
        CabIr cab;
        cab.setParam(cab::kMix, 0.8f);
        benchEffect("Cab", cab);
    }
    benchChain(makeLeadPreset());

    std::printf("\n=== 结果: %s（失败 %d 项）===\n", g_failures == 0 ? "全部通过" : "有失败项", g_failures);
    return g_failures == 0 ? 0 : 1;
}
