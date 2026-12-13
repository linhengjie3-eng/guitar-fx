// ============================================================================
// ESP32-S3 验证板主程序
//
// 任务划分：
//   core 1（最高优先级）：audio_task     读 ADC → engine.processBlock → 写 I2S
//   core 0：control_task  唯一的控制线程，串行处理 UI/按钮命令
//   core 0：monitor_task  按钮扫描、CPU/内存统计、刷新 UI
//   core 0：LVGL 任务（esp_lvgl_port 创建，低优先级）
//
// 硬件：ESP32-S3 + 内置 ADC 输入 + I2S DAC(UDA1334A) + ILI9341(LVGL) + XPT2046(触摸)
// ============================================================================
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "audio/audio_engine.h"
#include "audio/param_ids.h"
#include "dsp/cab_ir.h"
#include "fx_config.h"
#include "preset/preset.h"

#include "adc_input.h"
#include "audio_i2s.h"
#include "bsp_pins.h"
#include "fx_presets.h"
#include "ota.h"
#include "ui.h"
#include "webui.h"

#ifndef FX_UI_ONLY
#define FX_UI_ONLY 0
#endif

namespace {

constexpr const char* TAG = "guitar_fx";
constexpr size_t kBlockFrames = 64;
constexpr float kSampleRate = 48000.0f;
constexpr size_t kNumPresets = 4;
constexpr uint32_t kBlockUs = static_cast<uint32_t>(
    (static_cast<uint64_t>(kBlockFrames) * 1000000ULL) / static_cast<uint64_t>(kSampleRate));

fx::AudioEngine s_engine;
fx::Preset s_presets[kNumPresets];

volatile uint8_t s_presetIndex = 0;
volatile bool s_bypass = false;
volatile float s_master = 0.8f;
volatile uint32_t s_blockUsLast = 0;
volatile uint32_t s_blockUsMax = 0;
volatile uint32_t s_overruns = 0;
volatile float s_inputPeak = 0.0f; // 500ms 内 ADC 输入峰值，用来判断 PCM1808 有没有信号
int64_t s_testToneEndUs = 0;      // 开机自检音结束时间（0 = 不播放）

// 预设持久化：改动后 1 秒无新操作才写 NVS，避免拖动滑条时频繁擦写
constexpr const char* kNvsNamespace = "gfx";
volatile bool s_dirty = false;
volatile int64_t s_lastChangeUs = 0;

// 固件里带了比 NVS 更新的出厂音色时置 true，UI 会提示用户去 FW 面板手动恢复。
// 策略：升级绝不自动覆盖用户预设，必须用户确认后才恢复出厂音色。
volatile bool s_toneUpdateAvailable = false;

// TAP 打点状态
int64_t s_lastTapUs = 0;
float s_tapIntervalMs = 0.0f;

void mark_dirty() {
    s_dirty = true;
    s_lastChangeUs = esp_timer_get_time();
}

bool save_state() {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;

    bool ok = true;
    uint8_t buf[fx::Preset::kSerializedSize];
    for (size_t i = 0; i < kNumPresets; ++i) {
        const size_t len = s_presets[i].serialize(buf, sizeof(buf));
        char key[4];
        std::snprintf(key, sizeof(key), "p%u", static_cast<unsigned>(i));
        if (len == 0 || nvs_set_blob(h, key, buf, len) != ESP_OK) ok = false;
    }
    if (nvs_set_u8(h, "idx", s_presetIndex) != ESP_OK) ok = false;
    if (nvs_commit(h) != ESP_OK) ok = false;
    nvs_close(h);
    return ok;
}

// 出厂音色版本号：OTA 把新音色编译进固件后，靠这个版本号决定是否覆盖 NVS。
// 详见 fx_presets.h 里的 kFactoryPresetRevision。
uint32_t load_factory_revision() {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) return 0;
    uint32_t rev = 0;
    nvs_get_u32(h, "frev", &rev);
    nvs_close(h);
    return rev;
}

bool save_factory_revision(uint32_t rev) {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_u32(h, "frev", rev) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool load_state() {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) return false;

    bool any = false;
    uint8_t buf[fx::Preset::kSerializedSize];
    for (size_t i = 0; i < kNumPresets; ++i) {
        char key[4];
        std::snprintf(key, sizeof(key), "p%u", static_cast<unsigned>(i));
        size_t len = sizeof(buf);
        if (nvs_get_blob(h, key, buf, &len) == ESP_OK &&
            len == fx::Preset::kSerializedSize &&
            s_presets[i].deserialize(buf, len)) {
            any = true;
        }
    }
    uint8_t idx = 0;
    if (nvs_get_u8(h, "idx", &idx) == ESP_OK && idx < kNumPresets) s_presetIndex = idx;
    nvs_close(h);
    return any;
}

// ---------------------------------------------------------------------------
// 真实箱体 IR：从 SPIFFS 读取 48kHz PCM WAV（16/24bit，单/双声道）
// ---------------------------------------------------------------------------
uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool mount_storage() {
    esp_vfs_spiffs_conf_t conf = {};
    conf.base_path = "/spiffs";
    conf.partition_label = "storage";
    conf.max_files = 2;
    conf.format_if_mount_failed = true;
    const esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(ret));
        return false;
    }
    size_t total = 0;
    size_t used = 0;
    if (esp_spiffs_info("storage", &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS mounted: %u/%u bytes used", static_cast<unsigned>(used),
                 static_cast<unsigned>(total));
    }
    return true;
}

// 解析 WAV 并归一化到峰值 1.0；失败返回 false，调用方继续用演示 IR
bool load_ir_wav(const char* path, float* out, size_t cap, size_t* tapsOut) {
    FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        ESP_LOGW(TAG, "IR file not found: %s", path);
        return false;
    }

    uint8_t riff[12];
    if (std::fread(riff, 1, sizeof(riff), f) != sizeof(riff) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        ESP_LOGW(TAG, "IR: not a RIFF/WAVE file");
        std::fclose(f);
        return false;
    }

    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bits = 0;
    uint32_t sampleRate = 0;
    bool haveFmt = false;

    uint8_t chunk[8];
    while (std::fread(chunk, 1, sizeof(chunk), f) == sizeof(chunk)) {
        const uint32_t size = read_le32(chunk + 4);
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16 || size > 64) break;
            uint8_t fmt[64];
            if (std::fread(fmt, 1, size, f) != size) break;
            format = read_le16(fmt);
            channels = read_le16(fmt + 2);
            sampleRate = read_le32(fmt + 4);
            bits = read_le16(fmt + 14);
            haveFmt = true;
            if (size & 1u) std::fseek(f, 1, SEEK_CUR);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (!haveFmt || format != 1 || channels < 1 || channels > 2 ||
                (bits != 16 && bits != 24) || sampleRate != 48000) {
                ESP_LOGW(TAG, "IR: need PCM 16/24bit 48kHz mono/stereo (fmt=%u ch=%u bits=%u sr=%u)",
                         format, channels, bits, static_cast<unsigned>(sampleRate));
                break;
            }

            const size_t bytesPerSample = bits / 8;
            const size_t frameBytes = bytesPerSample * channels;
            size_t frames = size / frameBytes;
            if (frames > cap) frames = cap;

            uint8_t sample[4];
            bool readOk = true;
            for (size_t i = 0; i < frames; ++i) {
                float sum = 0.0f;
                for (uint16_t ch = 0; ch < channels; ++ch) {
                    if (std::fread(sample, 1, bytesPerSample, f) != bytesPerSample) {
                        readOk = false;
                        break;
                    }
                    int32_t v = 0;
                    if (bits == 16) {
                        v = static_cast<int16_t>(read_le16(sample));
                    } else {
                        v = static_cast<int32_t>(sample[0]) |
                            (static_cast<int32_t>(sample[1]) << 8) |
                            (static_cast<int32_t>(sample[2]) << 16);
                        if (v & 0x00800000) v |= ~0x00FFFFFF;
                    }
                    sum += (bits == 16) ? static_cast<float>(v) / 32768.0f
                                        : static_cast<float>(v) / 8388608.0f;
                }
                if (!readOk) {
                    frames = i;
                    break;
                }
                out[i] = sum / static_cast<float>(channels);
            }

            if (frames < 8) break;

            float peak = 0.0f;
            for (size_t i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(out[i]));
            if (peak < 1.0e-6f) break;
            const float norm = 1.0f / peak;
            for (size_t i = 0; i < frames; ++i) out[i] *= norm;

            // CPU 预算：只保留前 128 抽头（约 2.7ms），截断处做 32 点淡出；
            // 直接卷积的抽头数直接决定每块耗时，256 抽头实测 1.4ms 仍超预算。
            constexpr size_t kIrMaxTaps = 128;
            if (frames > kIrMaxTaps) {
                for (size_t i = 0; i < 32; ++i) {
                    out[kIrMaxTaps - 1 - i] *= static_cast<float>(i) / 32.0f;
                }
                frames = kIrMaxTaps;
            }

            // 尾部 16 点淡出，避免截断产生咔嗒声
            if (frames > 32) {
                for (size_t i = 0; i < 16; ++i) {
                    out[frames - 1 - i] *= static_cast<float>(i) / 16.0f;
                }
            }

            *tapsOut = frames;
            std::fclose(f);
            ESP_LOGI(TAG, "IR loaded: %s, %u taps, %u ch, %u bit, %u Hz", path,
                     static_cast<unsigned>(frames), channels, bits,
                     static_cast<unsigned>(sampleRate));
            return true;
        } else {
            if (std::fseek(f, static_cast<long>(size + (size & 1u)), SEEK_CUR) != 0) break;
        }
    }

    std::fclose(f);
    ESP_LOGW(TAG, "IR: no usable data chunk");
    return false;
}

enum class Cmd : uint8_t {
    kToggleBypass,
    kNextPreset,
    kPrevPreset,
    kSetMaster,
    kToggleSlot,
    kSetSlotParam,
    kTapTempo,
    kSelectPreset,   // Web App：直接选中第 N 个预设
    kSetBypass,      // Web App：显式设置旁路状态
    kSetSlotEnabled, // Web App：显式设置某个效果槽开关
    kResetTones, // 用户确认：用固件里的出厂音色覆盖 4 个预设
};
struct ControlMsg {
    Cmd cmd;
    float value;
    uint8_t index; // 效果槽编号
    uint8_t param; // 参数编号
};
QueueHandle_t s_ctrlQueue = nullptr;

// ---------------------------------------------------------------------------
// 音频线程（core 1）
// ---------------------------------------------------------------------------
#if !FX_UI_ONLY
void audio_task(void*) {
    static_assert(fx::kNumChannels == 1,
                  "ESP32-S3 骨架按单声道编译（FX_MONO=1），双声道请改 CMake 定义");

    static int32_t tx[kBlockFrames * 2];
    static float in[kBlockFrames];
    static float out[kBlockFrames];

    while (true) {
        // 吉他输入：ESP32-S3 内置 ADC（GPIO1），不再经过 PCM1808
        if (!adc_input_read(in, kBlockFrames, 100)) {
            s_overruns = s_overruns + 1;
            vTaskDelay(1);
            continue;
        }

        float peak = 0.0f;
        for (size_t i = 0; i < kBlockFrames; ++i) {
            const float a = std::fabs(in[i]);
            if (a > peak) peak = a;
        }
        if (peak > s_inputPeak) s_inputPeak = peak;

        const int64_t t0 = esp_timer_get_time();
        const float* pin[fx::kNumChannels] = {in};
        float* pout[fx::kNumChannels] = {out};
        s_engine.processBlock(pin, pout, kBlockFrames);
        const uint32_t usedUs = static_cast<uint32_t>(esp_timer_get_time() - t0);

        s_blockUsLast = usedUs;
        if (usedUs > s_blockUsMax) s_blockUsMax = usedUs;

        // 开机自检音：绕过效果链直接送 DAC，用来单独验证 PCM5102A/耳机这段
        if (esp_timer_get_time() < s_testToneEndUs) {
            static float tonePhase = 0.0f;
            constexpr float kToneAmp = 0.35f;
            const float inc = 2.0f * fx::kPi * 440.0f / kSampleRate;
            for (size_t i = 0; i < kBlockFrames; ++i) {
                out[i] = kToneAmp * std::sin(tonePhase);
                tonePhase += inc;
                if (tonePhase >= 2.0f * fx::kPi) tonePhase -= 2.0f * fx::kPi;
            }
        }

        for (size_t i = 0; i < kBlockFrames; ++i) {
            float v = out[i];
            if (v > 0.999f) v = 0.999f;
            if (v < -0.999f) v = -0.999f;
            const int32_t s24 = static_cast<int32_t>(v * 8388607.0f);
            tx[i * 2] = s24 << 8;     // 左声道：处理结果
            tx[i * 2 + 1] = s24 << 8; // 右声道：复制一份，方便任一输出口试听
        }
        if (!audio_i2s_write(tx, kBlockFrames, portMAX_DELAY)) s_overruns = s_overruns + 1;

        // 调试：每秒打印一次发送/接收样本与自检音状态，确认 I2S 收发是否真的在工作
        static int64_t dbgLogUs = 0;
        const int64_t nowUs = esp_timer_get_time();
        if (nowUs - dbgLogUs > 1000000) {
            dbgLogUs = nowUs;
            ESP_LOGI(TAG, "dbg tx0=%d blockPeak=%.3f tone=%d",
                     static_cast<int>(tx[0] >> 8), static_cast<double>(peak),
                     (nowUs < s_testToneEndUs) ? 1 : 0);
        }
    }
}
#endif

// ---------------------------------------------------------------------------
// 唯一控制线程（core 0）：所有 engine 控制 API 都从这里调用
// ---------------------------------------------------------------------------
void apply_preset(uint8_t index) {
    if (index >= kNumPresets) return;
    s_presetIndex = index;
    s_master = s_presets[index].masterGain;
#if !FX_UI_ONLY
    if (!s_engine.queuePreset(s_presets[index])) {
        ESP_LOGW(TAG, "preset queue full, dropping preset change");
        return;
    }
#endif
    mark_dirty();
    ESP_LOGI(TAG, "preset -> %s", s_presets[index].name);
}

void control_task(void*) {
    ControlMsg msg;
    for (;;) {
        if (xQueueReceive(s_ctrlQueue, &msg, pdMS_TO_TICKS(200)) != pdTRUE) {
            // 空闲 1 秒后把改动写入 NVS
            if (s_dirty && esp_timer_get_time() - s_lastChangeUs > 1000000) {
                if (save_state()) {
                    s_dirty = false;
                    ESP_LOGI(TAG, "presets saved to NVS");
                } else {
                    s_lastChangeUs = esp_timer_get_time();
                    ESP_LOGW(TAG, "preset save failed, will retry");
                }
            }
            continue;
        }
        switch (msg.cmd) {
        case Cmd::kToggleBypass:
            s_bypass = !s_bypass;
#if !FX_UI_ONLY
            s_engine.setPedalBypass(s_bypass);
#endif
            ESP_LOGI(TAG, "bypass -> %d", s_bypass ? 1 : 0);
            break;
        case Cmd::kSetBypass: {
            const bool bypassed = msg.value > 0.5f;
            if (bypassed == s_bypass) break;
            s_bypass = bypassed;
#if !FX_UI_ONLY
            s_engine.setPedalBypass(s_bypass);
#endif
            ESP_LOGI(TAG, "bypass -> %d", s_bypass ? 1 : 0);
            break;
        }
        case Cmd::kSelectPreset:
            if (msg.index < kNumPresets && msg.index != s_presetIndex) apply_preset(msg.index);
            break;
        case Cmd::kSetSlotEnabled: {
            if (msg.index >= fx::kNumSlots) break;
            const bool on = msg.value > 0.5f;
            if (s_presets[s_presetIndex].slotEnabled(msg.index) == on) break;
            s_presets[s_presetIndex].setSlotEnabled(msg.index, on);
#if !FX_UI_ONLY
            s_engine.setSlotEnabled(msg.index, on);
#endif
            mark_dirty();
            break;
        }
        case Cmd::kNextPreset:
            apply_preset(static_cast<uint8_t>((s_presetIndex + 1) % kNumPresets));
            break;
        case Cmd::kPrevPreset:
            apply_preset(static_cast<uint8_t>((s_presetIndex + kNumPresets - 1) % kNumPresets));
            break;
        case Cmd::kSetMaster:
            s_master = msg.value;
            s_presets[s_presetIndex].masterGain = msg.value;
#if !FX_UI_ONLY
            s_engine.setMasterGain(msg.value);
#endif
            mark_dirty();
            break;
        case Cmd::kToggleSlot: {
            if (msg.index >= fx::kNumSlots) break;
            const bool on = !s_presets[s_presetIndex].slotEnabled(msg.index);
            s_presets[s_presetIndex].setSlotEnabled(msg.index, on);
#if !FX_UI_ONLY
            s_engine.setSlotEnabled(msg.index, on);
#endif
            mark_dirty();
            ESP_LOGI(TAG, "slot %u -> %d", static_cast<unsigned>(msg.index), on ? 1 : 0);
            break;
        }
        case Cmd::kSetSlotParam: {
            if (msg.index >= fx::kNumSlots || msg.param >= fx::kMaxParamsPerSlot) break;
            const float v = fx::clamp01(msg.value);
            s_presets[s_presetIndex].setParam(msg.index, msg.param, v);
#if !FX_UI_ONLY
            s_engine.setSlotParam(msg.index, msg.param, v);
#endif
            mark_dirty();
            break;
        }
        case Cmd::kTapTempo: {
            const int64_t now = esp_timer_get_time();
            if (s_lastTapUs > 0) {
                const float intervalMs = static_cast<float>(now - s_lastTapUs) / 1000.0f;
                if (intervalMs >= 150.0f && intervalMs <= 2000.0f) {
                    s_tapIntervalMs = (s_tapIntervalMs <= 0.0f)
                                          ? intervalMs
                                          : (s_tapIntervalMs * 0.6f + intervalMs * 0.4f);
                    const float bpm = 60000.0f / s_tapIntervalMs;
                    const float ms = std::clamp(s_tapIntervalMs, 20.0f, 1200.0f);
                    const float norm = std::log(ms / 20.0f) / std::log(1200.0f / 20.0f);
                    s_presets[s_presetIndex].tempoBpm = bpm;
                    s_presets[s_presetIndex].setParam(fx::kSlotDelay, fx::delay::kTime, norm);
#if !FX_UI_ONLY
                    s_engine.setSlotParam(fx::kSlotDelay, fx::delay::kTime, norm);
                    s_engine.setTempoBpm(bpm);
#endif
                    mark_dirty();
                    ui_refresh_params();
                    ESP_LOGI(TAG, "tap: %.1f BPM, delay=%.0f ms", bpm, ms);
                }
            }
            s_lastTapUs = now;
            break;
        }
        case Cmd::kResetTones: {
            // 用户确认后，才用固件包里的新出厂音色覆盖用户预设
            s_presets[0] = s3fx::makeRock();
            s_presets[1] = s3fx::makeClean();
            s_presets[2] = s3fx::makeMetal();
            s_presets[3] = s3fx::makePunk();
            s_presetIndex = 0;
            s_toneUpdateAvailable = false;
            save_state();
            save_factory_revision(s3fx::kFactoryPresetRevision);
            apply_preset(0);
            ui_refresh_params();
            ESP_LOGI(TAG, "factory tones restored to rev %u",
                     static_cast<unsigned>(s3fx::kFactoryPresetRevision));
            break;
        }
        }
    }
}

// ---------------------------------------------------------------------------
// 监控线程（core 0）：按钮、统计、UI 刷新
// ---------------------------------------------------------------------------
void monitor_task(void*) {
    // BOOT 键：短按旁路，长按切预设
    gpio_config_t btnCfg = {};
    btnCfg.pin_bit_mask = 1ULL << FX_BOOT_BUTTON;
    btnCfg.mode = GPIO_MODE_INPUT;
    btnCfg.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&btnCfg);

    bool btnDown = false;
    int64_t pressStart = 0;
    uint32_t lastStatsMs = 0;

    for (;;) {
        const bool pressed = gpio_get_level(FX_BOOT_BUTTON) == 0;
        const int64_t nowUs = esp_timer_get_time();

        if (pressed && !btnDown) {
            btnDown = true;
            pressStart = nowUs;
        } else if (!pressed && btnDown) {
            btnDown = false;
            const int64_t durUs = nowUs - pressStart;
            ControlMsg msg = {};
            msg.cmd = (durUs > 800000) ? Cmd::kNextPreset : Cmd::kToggleBypass;
            xQueueSend(s_ctrlQueue, &msg, 0);
        }

        const uint32_t nowMs = static_cast<uint32_t>(nowUs / 1000);
        if (nowMs - lastStatsMs >= 500) {
            lastStatsMs = nowMs;

            const uint32_t blockMax = s_blockUsMax;
            s_blockUsMax = 0;
            const uint32_t cpuPermille =
                (kBlockUs > 0) ? static_cast<uint32_t>((static_cast<uint64_t>(blockMax) * 1000ULL) / kBlockUs) : 0;

            uint32_t heapKb = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
#if CONFIG_SPIRAM
            heapKb += static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
#endif

            char name[16];
            std::memcpy(name, s_presets[s_presetIndex].name, 16);
            name[15] = '\0';

            uint32_t clipCount = 0;
#if !FX_UI_ONLY
            clipCount = s_engine.clipCount();
#endif

            const UiState state = {
                name,
                s_bypass,
                cpuPermille,
                heapKb,
                s_overruns,
                s_master,
                static_cast<uint8_t>(s_presets[s_presetIndex].enabledMask & 0xFFu),
                s_presetIndex,
                static_cast<uint8_t>(kNumPresets),
                &s_presets[s_presetIndex].params[0][0],
                clipCount,
                s_toneUpdateAvailable,
            };
            ui_poll(state);

            // 手机 Web App 的只读快照：HTTP 任务只读这份数据，不直接碰 s_presets
            WebStateView web = {};
            std::snprintf(web.fw_version, sizeof(web.fw_version), "%s", ota_fw_version());
            web.preset_index = s_presetIndex;
            web.preset_count = static_cast<uint8_t>(kNumPresets);
            web.bypassed = s_bypass;
            web.master = s_master;
            web.cpu_permille = cpuPermille;
            web.heap_kb = heapKb;
            web.overruns = s_overruns;
            web.clip_count = clipCount;
            web.tone_update = s_toneUpdateAvailable;
            for (size_t i = 0; i < kNumPresets && i < kWebMaxPresets; ++i) {
                std::memcpy(web.presets[i].name, s_presets[i].name, sizeof(web.presets[i].name));
                web.presets[i].name[sizeof(web.presets[i].name) - 1] = '\0';
                web.presets[i].enabled_mask =
                    static_cast<uint8_t>(s_presets[i].enabledMask & 0xFFu);
            }
            std::memcpy(web.params, s_presets[s_presetIndex].params, sizeof(web.params));
            webui_publish_state(web);

            // 串口统计（每 2 秒一行，方便不看屏时调试）
            static uint32_t logDiv = 0;
            if (++logDiv >= 4) {
                logDiv = 0;
                const float inPeak = s_inputPeak;
                s_inputPeak = 0.0f;
                ESP_LOGI(TAG, "cpu=%u.%u%% block=%uus heap=%uKB overruns=%u in=%.3f",
                         static_cast<unsigned>(cpuPermille / 10),
                         static_cast<unsigned>(cpuPermille % 10),
                         static_cast<unsigned>(s_blockUsLast),
                         static_cast<unsigned>(heapKb),
                         static_cast<unsigned>(s_overruns),
                         static_cast<double>(inPeak));
#if !FX_UI_ONLY
                const auto& ch = s_engine.chain();
                ESP_LOGI(TAG, "prof us: gate=%u eq=%u drive=%u chorus=%u delay=%u rev=%u cab=%u",
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotGate)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotEq)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotDrive)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotChorus)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotDelay)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotReverb)),
                         static_cast<unsigned>(ch.slotMicros(fx::kSlotCab)));
#endif
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// ---------------------------------------------------------------------------
// UI 回调：只发命令，不直接碰 engine（保证单一控制线程）
// ---------------------------------------------------------------------------
void ui_send(Cmd cmd, float value = 0.0f, uint8_t index = 0, uint8_t param = 0) {
    if (s_ctrlQueue == nullptr) return;
    const ControlMsg msg = {cmd, value, index, param};
    xQueueSend(s_ctrlQueue, &msg, 0);
}
void ui_on_prev() { ui_send(Cmd::kPrevPreset); }
void ui_on_next() { ui_send(Cmd::kNextPreset); }
void ui_on_bypass() { ui_send(Cmd::kToggleBypass); }
void ui_on_master(float normalized) { ui_send(Cmd::kSetMaster, normalized); }
void ui_on_slot(uint8_t slot) { ui_send(Cmd::kToggleSlot, 0.0f, slot); }
void ui_on_param(uint8_t slot, uint8_t param, float normalized) {
    ui_send(Cmd::kSetSlotParam, normalized, slot, param);
}
void ui_on_tap() { ui_send(Cmd::kTapTempo); }
void ui_on_ota_check() { ota_start(); }
void ui_on_ota_config() { ota_start_portal(); }

// Web App 写操作：与触摸 UI 共用同一条控制队列
void web_on_select_preset(uint8_t index) { ui_send(Cmd::kSelectPreset, 0.0f, index); }
void web_on_bypass(bool bypassed) { ui_send(Cmd::kSetBypass, bypassed ? 1.0f : 0.0f); }
void web_on_master(float normalized) { ui_send(Cmd::kSetMaster, normalized); }
void web_on_slot_enabled(uint8_t slot, bool enabled) {
    ui_send(Cmd::kSetSlotEnabled, enabled ? 1.0f : 0.0f, slot);
}
void web_on_param(uint8_t slot, uint8_t param, float normalized) {
    ui_send(Cmd::kSetSlotParam, normalized, slot, param);
}
void web_on_reset_tones() { ui_send(Cmd::kResetTones); }

} // namespace

extern "C" void app_main() {
    // 看门狗：新固件初始化 60 秒还没确认成功就重启，让 bootloader 回滚
    ota_boot_guard_start();

    ESP_LOGI(TAG, "boot: ESP32-S3 guitar fx, mono=%d", FX_MONO);

    s_presets[0] = s3fx::makeRock();
    s_presets[1] = s3fx::makeClean();
    s_presets[2] = s3fx::makeMetal();
    s_presets[3] = s3fx::makePunk();

    // 初始化 NVS 并加载上次保存的预设；首次启动写入默认值
    esp_err_t nvsErr = nvs_flash_init();
    if (nvsErr == ESP_ERR_NVS_NO_FREE_PAGES || nvsErr == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erase, reformatting");
        nvs_flash_erase();
        nvsErr = nvs_flash_init();
    }
    if (nvsErr == ESP_OK) {
        const uint32_t storedRev = load_factory_revision();
        if (!load_state()) {
            // 首次启动：写入固件里的出厂音色
            ESP_LOGI(TAG, "no saved presets, writing factory defaults");
            save_state();
            save_factory_revision(s3fx::kFactoryPresetRevision);
        } else if (storedRev != s3fx::kFactoryPresetRevision) {
            // 策略：升级绝不自动覆盖用户预设，只提示用户在 Web App 里确认恢复。
            s_toneUpdateAvailable = true;
            ESP_LOGI(TAG,
                     "factory tones rev %u -> %u available; user confirmation required "
                     "(web app / FW panel)",
                     static_cast<unsigned>(storedRev),
                     static_cast<unsigned>(s3fx::kFactoryPresetRevision));
        } else {
            ESP_LOGI(TAG, "presets loaded from NVS, index=%u", static_cast<unsigned>(s_presetIndex));
        }
    } else {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(nvsErr));
    }
    s_master = s_presets[s_presetIndex].masterGain;

const UiHandlers handlers = {ui_on_prev,         ui_on_next,       ui_on_bypass,
                                 ui_on_master,       ui_on_slot,       ui_on_param,
                                 ui_on_tap,          ui_on_ota_check,  ui_on_ota_config};
    ui_set_handlers(handlers);

    const WebHandlers webHandlers = {web_on_select_preset, web_on_bypass,
                                     web_on_master,        web_on_slot_enabled,
                                     web_on_param,         web_on_reset_tones};
    webui_set_handlers(webHandlers);

    // 先初始化屏幕/LVGL：让 LVGL 任务和绘制缓冲先拿到内部 RAM；
    // 音频缓冲随后分配，避免音频把堆吃光后 UI 创建失败。
    ui_init();

#if FX_UI_ONLY
    ESP_LOGW(TAG, "UI-only mode: audio disabled. Set FX_UI_ONLY=0 in main/CMakeLists.txt after wiring PCM1808/PCM5102A.");
#else
    if (!audio_i2s_init(static_cast<uint32_t>(kSampleRate), kBlockFrames)) {
        ESP_LOGE(TAG, "I2S init failed: check DAC wiring and bsp_pins.h");
    }
    if (!adc_input_init(static_cast<uint32_t>(kSampleRate), kBlockFrames)) {
        ESP_LOGE(TAG, "ADC input init failed: check GPIO1 bias network");
    }
    ESP_LOGI(TAG, "heap before engine prepare: %u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    if (!s_engine.prepare(kSampleRate, kBlockFrames)) {
        ESP_LOGE(TAG, "engine prepare failed: low memory, running degraded (heap=%u KB)",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    } else {
        s_engine.applyPresetImmediate(s_presets[s_presetIndex]);
        s_engine.reset();
    }
    ESP_LOGI(TAG, "heap after engine prepare: %u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
#endif

    // 挂载 SPIFFS 并解析 IR：UI-only 也执行，方便先验证文件系统/解析；
    // 只有音频模式才真正灌进 CabIr（loadIr 不能在音频运行中切换）。
    if (mount_storage()) {
        static float irTaps[fx::CabIr::kMaxTaps];
        size_t taps = 0;
        if (load_ir_wav("/spiffs/ir.wav", irTaps, fx::CabIr::kMaxTaps, &taps)) {
#if !FX_UI_ONLY
            auto* cab = static_cast<fx::CabIr*>(s_engine.chain().effect(fx::kSlotCab));
            if (cab != nullptr) {
                cab->loadIr(irTaps, taps);
                ESP_LOGI(TAG, "cab IR applied (%u taps)", static_cast<unsigned>(taps));
            }
#endif
        }
    }

    s_ctrlQueue = xQueueCreate(16, sizeof(ControlMsg));
    if (s_ctrlQueue == nullptr) {
        ESP_LOGE(TAG, "control queue create failed");
    } else {
        xTaskCreatePinnedToCore(control_task, "fx_ctrl", 4096, nullptr, 5, nullptr, 0);
    }

    // 启动后 3 秒自检音（440Hz），确认 PCM5102A/耳机输出通路正常
    // 开机自检音：3 秒 440Hz，用来确认 DAC/功放链路。调音时不需要可以设为 0。
    s_testToneEndUs = esp_timer_get_time() + 3000000;

    // 先把音频跑起来：出声是这个阶段的第一优先，WiFi/Web/OTA 随后再启动
#if !FX_UI_ONLY
    xTaskCreatePinnedToCore(audio_task, "fx_audio", 8192, nullptr, configMAX_PRIORITIES - 1, nullptr, 1);
#endif
    xTaskCreatePinnedToCore(monitor_task, "fx_mon", 4096, nullptr, 4, nullptr, 0);

    // 联网升级：后台起 Wi-Fi（常开配网热点），不阻塞 UI。
    // Wi-Fi 初始化需要约 60KB 内部 RAM；放不下时先跳过（esp_wifi_init 里的
    // ESP_ERROR_CHECK 会直接 abort，导致整机重启），保证音频/UI 能正常用。
    const uint32_t freeKb = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    if (freeKb >= 100) {
        ota_init();
    } else {
        ESP_LOGW(TAG, "only %u KB heap, skip WiFi/Web/OTA to keep audio alive",
                 static_cast<unsigned>(freeKb));
    }

    ESP_LOGI(TAG, "internal heap free: %u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
#if CONFIG_SPIRAM
    ESP_LOGI(TAG, "PSRAM free: %u KB",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
#endif

    // 走到这里说明显示/音频/UI 都初始化完了，新固件才算“启动成功”，取消回滚。
    // 如果新固件在前面任何一步崩溃，bootloader 会在重启后自动回滚到旧固件。
    ota_mark_valid();
}
