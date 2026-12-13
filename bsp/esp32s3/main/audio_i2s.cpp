#include "audio_i2s.h"

#include "driver/i2s_std.h"
#include "esp_err.h"
#include "esp_log.h"

namespace {
constexpr const char* TAG = "fx_i2s";
i2s_chan_handle_t s_tx = nullptr;
} // namespace

bool audio_i2s_init(uint32_t sampleRate, size_t framesPerBlock) {
    // 只开 TX：把处理结果送到 DAC（UDA1334A / PCM5102A）。
    // 输入改走 ESP32-S3 内置 ADC，不再需要 PCM1808、MCLK 和 I2S 全双工。
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = framesPerBlock;

    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return false;
    }

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg =
        I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);

    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = FX_I2S_BCLK;
    std_cfg.gpio_cfg.ws = FX_I2S_WS;
    std_cfg.gpio_cfg.dout = FX_I2S_DOUT;
    std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.invert_flags.mclk_inv = false;
    std_cfg.gpio_cfg.invert_flags.bclk_inv = false;
    std_cfg.gpio_cfg.invert_flags.ws_inv = false;

    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init tx failed: %s", esp_err_to_name(err));
        return false;
    }

    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "enable tx failed: %s", esp_err_to_name(err));
        return false;
    }

    ESP_LOGI(TAG, "I2S TX ready: %u Hz, block=%u frames, BCLK=GPIO4 WS=GPIO5 DOUT=GPIO6",
             static_cast<unsigned>(sampleRate), static_cast<unsigned>(framesPerBlock));
    return true;
}

bool audio_i2s_write(const int32_t* src, size_t frames, TickType_t timeout) {
    if (s_tx == nullptr || src == nullptr) return false;
    const size_t want = frames * 2 * sizeof(int32_t);
    size_t sent = 0;
    const esp_err_t err = i2s_channel_write(s_tx, src, want, &sent, timeout);
    return err == ESP_OK && sent == want;
}