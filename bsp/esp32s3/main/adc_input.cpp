#include "adc_input.h"

#include <algorithm>
#include <cstdint>

#include "esp_adc/adc_continuous.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace {
constexpr const char* TAG = "fx_adc";
constexpr size_t kMaxFrames = 256;
constexpr size_t kBytesPerSample = 4; // 驱动实际输出 4 字节/样本（type1 布局）
constexpr float kInputGain = 1.0f;    // 10k/10k 低阻偏置后电平已经够，先不放大

// 固定用 ADC1 通道 0，即 GPIO1。
constexpr adc_unit_t kUnit = ADC_UNIT_1;
constexpr int kChannel = 0;

adc_continuous_handle_t s_handle = nullptr;
uint8_t s_raw[kMaxFrames * kBytesPerSample];

// 自适应直流中心：不管偏置实际是 1.4V 还是 1.6V，慢慢跟上去，
// 这样输入信号始终以 0 为中心，不会因为偏置偏差而削顶。
float s_dc = 2048.0f;
constexpr float kDcFollow = 0.0005f; // 约 4Hz 的高通转折，跟随偏置漂移
} // namespace

bool adc_input_init(uint32_t sampleRate, size_t framesPerBlock) {
    // 先用 oneshot 读一次，确认引脚电平并把 ADC 硬件唤醒（否则连续模式会读到全 0）。
    adc_oneshot_unit_handle_t oneshot = nullptr;
    adc_oneshot_unit_init_cfg_t oneshot_cfg = {};
    oneshot_cfg.unit_id = kUnit;
    if (adc_oneshot_new_unit(&oneshot_cfg, &oneshot) == ESP_OK) {
        adc_oneshot_chan_cfg_t chan_cfg = {};
        chan_cfg.atten = ADC_ATTEN_DB_11;
        chan_cfg.bitwidth = ADC_BITWIDTH_12;
        adc_oneshot_config_channel(oneshot, static_cast<adc_channel_t>(kChannel), &chan_cfg);
        int raw = 0;
        if (adc_oneshot_read(oneshot, static_cast<adc_channel_t>(kChannel), &raw) == ESP_OK) {
            ESP_LOGI(TAG, "GPIO1 raw=%d", raw);
        }
        adc_oneshot_del_unit(oneshot);
    }

    adc_continuous_handle_cfg_t handle_cfg = {};
    handle_cfg.max_store_buf_size = framesPerBlock * kBytesPerSample * 8;
    handle_cfg.conv_frame_size = framesPerBlock * kBytesPerSample;

    esp_err_t err = adc_continuous_new_handle(&handle_cfg, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_new_handle failed: %s", esp_err_to_name(err));
        return false;
    }

    adc_digi_pattern_config_t pattern = {};
    pattern.atten = ADC_ATTEN_DB_11;
    pattern.channel = static_cast<uint8_t>(kChannel);
    pattern.unit = static_cast<uint8_t>(kUnit);
    pattern.bit_width = SOC_ADC_DIGI_MAX_BITWIDTH;

    adc_continuous_config_t cfg = {};
    cfg.pattern_num = 1;
    cfg.adc_pattern = &pattern;
    cfg.sample_freq_hz = sampleRate;
    cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
    // ESP32-S3 只接受 TYPE2；但 DMA 里每个样本实际占 4 字节（2 字节数据 + 2 字节填充），
    // 所以下面按 4 字节步进解析，取低 12 位。
    cfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;

    err = adc_continuous_config(s_handle, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_config failed: %s", esp_err_to_name(err));
        return false;
    }

    err = adc_continuous_start(s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_start failed: %s", esp_err_to_name(err));
        return false;
    }

    ESP_LOGI(TAG, "ADC input ready: GPIO1, %u Hz, gain=%.1f",
             static_cast<unsigned>(sampleRate), static_cast<double>(kInputGain));
    return true;
}

bool adc_input_read(float* dst, size_t frames, uint32_t timeoutMs) {
    if (s_handle == nullptr || dst == nullptr || frames > kMaxFrames) return false;

    const size_t want = frames * kBytesPerSample;
    uint32_t got = 0;
    const esp_err_t err = adc_continuous_read(s_handle, s_raw, want, &got, timeoutMs);
    if (err != ESP_OK || got < want) {
        static int64_t lastWarnUs = 0;
        const int64_t nowUs = esp_timer_get_time();
        if (nowUs - lastWarnUs > 1000000) {
            lastWarnUs = nowUs;
            ESP_LOGW(TAG, "read err=%s got=%u want=%u", esp_err_to_name(err),
                     static_cast<unsigned>(got), static_cast<unsigned>(want));
        }
        return false;
    }

    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* p = &s_raw[i * kBytesPerSample];
        const uint32_t word =
            static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
            (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        const int value = static_cast<int>(word & 0x0FFF); // 低 12 位是数据
        const float v = static_cast<float>(value);
        s_dc += (v - s_dc) * kDcFollow;
        const float x = (v - s_dc) * (kInputGain / 2048.0f);
        dst[i] = std::clamp(x, -1.0f, 1.0f);
    }

    static int64_t lastLogUs = 0;
    const int64_t nowUs = esp_timer_get_time();
    if (nowUs - lastLogUs > 5000000) {
        lastLogUs = nowUs;
        ESP_LOGI(TAG, "dc=%.0f", static_cast<double>(s_dc));
    }
    return true;
}