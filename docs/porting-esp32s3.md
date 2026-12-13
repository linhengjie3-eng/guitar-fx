# 移植到 ESP32-S3（原型验证路线）

> 结论：**ESP32-S3 适合做“验证板/学习板”**——跑通 I2S 音频链路、2~4 个效果、单块或双效果原型。
> 它**不适合直接承载** 7 效果全开 + 512 抽头箱体 IR + 2x 过采样的产品级综合效果器（算力和内存都不够）。
> 产品级建议 Daisy Seed / STM32H7 + 独立 codec（见 [porting-daisy.md](porting-daisy.md)）。

> **工程骨架已经写好**：`bsp/esp32s3/` 是可直接用 ESP-IDF 构建的工程
> （单声道引擎 + PCM1808/PCM5102A I2S 全双工 + ILI9341/LVGL 深色 UI + XPT2046 触摸）。
> 接线、构建、调参、性能预期见 [bsp/esp32s3/README.md](../bsp/esp32s3/README.md)。
> 本文档保留为设计说明和裁剪思路。

---

## 0. 关键优化：单声道 + 可配置内存

- `FX_MONO=1`：引擎/效果器按 1 声道编译，CPU 和内存直接减半（吉他是单声道，够用）。
- `FX_DELAY_MAX_MS=600`：延迟缓冲从 1350ms 降到 600ms，节省约 2/3 内存。
- `FX_CAB_DEFAULT_TAPS=128`：箱体 IR 从 512 降到 128 抽头，大幅降低卷积开销。

PC 上验证：`build_pc.bat` 会同时编译立体声测试（默认）和单声道冒烟测试（`/DFX_MONO=1`）。


---

## 1. 为什么 ESP32-S3 必须外接 ADC/DAC

- ESP32-S3 **没有音频 DAC**（ESP32 经典款才有 8-bit DAC），片内只有 12-bit SAR ADC，噪声和带宽都不适合吉他音频。
- 所以音频链路 = **ESP32-S3 + 外置 I2S ADC + 外置 I2S DAC**。
- ESP32-S3 有 I2S 控制器，支持**单控制器全双工**：TX/RX 共用 BCLK/WS/MCLK，DIN/DOUT 分开。

## 2. 推荐硬件清单（国内好买、便宜）

| 器件 | 作用 | 参考价 | 备注 |
|---|---|---|---|
| ESP32-S3 系统板（已有） | 主控 | — | DevKitC-1 或普通 S3 模块 |
| PCM1808 模块 | 立体声 ADC，I2S 从模式 | 约 10~20 元 | **必须提供 SCKI/MCLK**，256/384/512×fs 自动检测 |
| PCM5102A 模块 | 立体声 DAC，I2S | 约 10~15 元 | **内部 PLL，可不接 MCLK**（三线 I2S 即可） |
| OPA1642 / TL072 / MCP6002 | 输入缓冲运放 | 几元 | 1MΩ 输入阻抗 + 2~4 倍增益 |
| 电阻电容、6.35mm 插座、洞洞板 | 输入缓冲/接线 | — | 见 [hardware-primer.md](hardware-primer.md) 第 2 节 |
| 5V 电源（USB 即可） | 供电 | — | 运放和 PCM1808 用 5V，逻辑 3.3V |

> 如果嫌接线麻烦，也可以买“ESP32-S3 + ES8388/ES8311 音频开发板”（带 3.5mm 口），但吉他输入仍需要 1MΩ 缓冲前级。

### 最小系统连接图

```
吉他 → [1MΩ 输入缓冲 + 运放增益] → PCM1808(AIN) ──I2S DOUT──► ESP32-S3
                                                               │
音箱 ← [输出缓冲/音量] ← PCM5102A(AOUT) ◄──I2S DIN──────────────┘
```

## 3. 接线表（ESP32-S3 ↔ PCM1808/PCM5102A）

建议引脚（避开 GPIO0/3/45/46 启动 strapping、GPIO19/20 USB、GPIO26~37 Flash/PSRAM；具体以你的板子丝印为准）：

| 信号 | ESP32-S3 | PCM1808 | PCM5102A |
|---|---|---|---|
| MCLK / SCKI | GPIO15 | MCLK/SCKI | （可不接；模块 SCK 按丝印接 GND 或 MCLK） |
| BCLK | GPIO4 | BCK | BCK |
| LRCK/WS | GPIO5 | LRCK | LRCK |
| ESP 输出 → DAC | GPIO6 (DOUT) | — | DIN |
| ADC 输出 → ESP | GPIO7 (DIN) | DOUT | — |
| 电源 | 3.3V / 5V / GND | 5V（模拟） | 3.3V 或 5V（看模块） |

模块跳线（**按丝印确认，不同模块默认值不同**）：

- PCM1808：`MD1/MD0` 选**从模式**（slave），`FMT` 选 **I2S**（24bit）。
- PCM5102A：`FMT` 选 I2S，`XSMT` 拉高解除静音，`DEMP/FLT` 默认即可。

**时钟关系**：ESP32-S3 做主（master），输出 BCLK=64×fs、WS=fs，并给 PCM1808 提供 256×fs MCLK（12.288MHz@48k）。PCM5102A 由 BCK 内部 PLL 恢复时钟，不需要 MCLK。

## 4. ESP-IDF 5.x 参考 BSP（未在本机编译，按你模块的丝印微调）

思路：**一个音频任务**循环执行“读一块 ADC → 转 float → `engine.processInterleaved()` → 转 int32 → 写一块 DAC”。

```cpp
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "audio/audio_engine.h"
#include "fx_config.h"

static i2s_chan_handle_t s_tx = nullptr;
static i2s_chan_handle_t s_rx = nullptr;
static fx::AudioEngine s_engine;

static constexpr size_t kFrames = 64; // 每声道 64 帧 = 1.33ms@48k

static void audio_task(void*) {
    static int32_t rx_buf[kFrames * fx::kNumChannels];
    static int32_t tx_buf[kFrames * fx::kNumChannels];
    static float in_l[kFrames], in_r[kFrames], out_l[kFrames], out_r[kFrames];

    while (true) {
        size_t bytes = 0;
        i2s_channel_read(s_rx, rx_buf, sizeof(rx_buf), &bytes, portMAX_DELAY);
        const size_t frames = bytes / sizeof(int32_t) / fx::kNumChannels;
        if (frames == 0) continue;

        // PCM1808：24bit 数据在 32bit slot 内左对齐（若格式不对，声音会很小或全是噪声）
        for (size_t i = 0; i < frames; ++i) {
            in_l[i] = static_cast<float>(rx_buf[i * 2 + 0] >> 8) / 8388608.0f;
            in_r[i] = static_cast<float>(rx_buf[i * 2 + 1] >> 8) / 8388608.0f;
        }

        const float* in[2] = {in_l, in_r};
        float* out[2] = {out_l, out_r};
        s_engine.processBlock(in, out, frames);

        for (size_t i = 0; i < frames; ++i) {
            const int32_t l = static_cast<int32_t>(out_l[i] * 8388607.0f);
            const int32_t r = static_cast<int32_t>(out_r[i] * 8388607.0f);
            tx_buf[i * 2 + 0] = l << 8;
            tx_buf[i * 2 + 1] = r << 8;
        }
        size_t written = 0;
        i2s_channel_write(s_tx, tx_buf, frames * fx::kNumChannels * sizeof(int32_t), &written,
                          portMAX_DELAY);
    }
}

static void init_i2s_full_duplex() {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = kFrames;
    i2s_new_channel(&chan_cfg, &s_tx, &s_rx); // 同时申请 TX/RX => 全双工

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                       I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = GPIO_NUM_15, // 给 PCM1808 的 256fs 时钟
            .bclk = GPIO_NUM_4,
            .ws = GPIO_NUM_5,
            .dout = GPIO_NUM_6,
            .din = GPIO_NUM_7,
            .invert_flags = {false, false, false},
        },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;

    // 全双工：两个通道的 BCLK/WS/帧格式必须一致
    i2s_channel_init_std_mode(s_tx, std_cfg);
    i2s_channel_init_std_mode(s_rx, std_cfg);
    i2s_channel_enable(s_tx);
    i2s_channel_enable(s_rx);
}

extern "C" void app_main() {
    init_i2s_full_duplex();

    if (!s_engine.prepare(48000.0f, kFrames)) {
        // 资源不足：降级运行，建议点灯/打印上报
    }

    // 音频任务固定到 core 1，高优先级；WiFi/BT 建议关闭或固定在 core 0
    xTaskCreatePinnedToCore(audio_task, "audio", 4096, nullptr, configMAX_PRIORITIES - 1, nullptr, 1);
}
```

编译（ESP-IDF 5.x）：

```bash
idf.py set-target esp32s3
idf.py menuconfig   # Component config -> ESP PSRAM 打开；WiFi/BT 可先关闭
idf.py build flash monitor
```

### 上板第一次调试顺序

1. **先跑 passthrough**：效果链全旁路（Init 预设），输入正弦/手机音乐，听输出。不对就查 I2S 格式/时钟。
2. **用 1kHz 正弦标定**：声卡/信号源输出 0.5Vrms 进输入缓冲，示波器看 ADC 前波形不削顶。
3. **测延迟**：DAC 输出用线接回 ADC 输入，发一个脉冲，测回环延迟（目标 <5ms）。
4. **逐个开效果**：每开一个，测 CPU 占用（下面第 6 节）。
5. **再上踩钉/编码器/OLED**。

## 5. ESP32-S3 上怎么“跑得动”：资源裁剪

先给预期（以实测为准）：

| 配置 | 估算 | 说明 |
|---|---|---|
| 全 7 效果 + 512tap Cab + 2x 过采样 | **跑不动** | PC 实测完整链约 18x 实时率，S3 大约慢 30~50 倍 |
| 7 效果，Cab 降到 128~256 tap | 可能接近实时 | 需关掉不必要的效果，实测 CPU |
| Gate+EQ+Drive+Delay | 大概率可以 | 建议的第一阶段目标 |
| Gate+EQ+Drive+Delay+轻量 Reverb | 临界 | 降低 Reverb 复杂度/采样率 |

具体裁剪手段：

- **Cab IR**：512 → 128/256 抽头，或换分区 FFT 卷积。
- **过采样**：失真先关掉 2x（接受混音毛刺）或只在低价单块上使用。
- **延迟时间**：1350ms → 600~800ms。
- **单声道化**：吉他本来就是单声道。当前工程是立体声（`kNumChannels=2`），S3 上建议改成单声道引擎（CPU/内存直接减半）——这是需要改代码的一步。
- **采样率**：48kHz 优先；若 CPU 实在不够，可降到 32kHz（牺牲高频）。
- **内存**：Delay/Reverb 大缓冲放 **PSRAM**（`heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`），
  热点数据（FIR 系数、滤波器状态）留内部 SRAM。工程里的 `DelayLine::prepareWithStorage()`
  就是为此准备的。注意 ESP32-S3 的 PSRAM 访问比内部 SRAM 慢，延迟线随机读会掉性能。
- **WiFi/BT**：做音频时关掉或固定到另一个核，避免射频中断造成爆音。

## 6. CPU / 延迟实测方法

- **CPU**：音频任务进入 `processBlock()` 前拉高一个 GPIO，返回后拉低，示波器看占空比；
  或读 `esp_timer_get_time()` 统计每块耗时（目标 < 块时长的 60%）。
- **延迟**：DAC 输出线接回 ADC 输入，固件里发一个脉冲，统计回环采样数。
- **爆音**：统计 `i2s_channel_read` 超时/`i2s_channel_write` 返回值，非 ESP_OK 时计数。

## 7. ESP32-S3 vs 其他平台

| 平台 | 算力 | 内存 | 开发速度 | 适合 |
|---|---|---|---|---|
| ESP32-S3 | 240MHz LX7 双核，单精度 FPU | 512KB SRAM + 8MB PSRAM | 快（ESP-IDF/Arduino） | 学习/原型/轻量效果 |
| Daisy Seed (STM32H750) | 480MHz M7，大 SRAM | 1MB SRAM + 64MB SDRAM | 中（C++，codec 板载） | 多效果原型、可做产品 |
| STM32H7 自画板 + codec | 最强 MCU 路线 | 可扩展 | 慢（硬件设计） | 产品 |
| ADAU1466/ADAU1701 | 专用 SigmaDSP | 片内 | 图形化编程最快 | 快速产品化/轻量算法 |

## 8. 需要确认的信息（用于把 BSP 写进工程）

要让代码真正跑在你的板子上，需要确认：

1. 音频模块型号：PCM1808+PCM5102A？ES8388？ES8311？还是带 codec 的音频开发板？
2. 框架：ESP-IDF 5.x 还是 Arduino-ESP32 3.x？
3. 板子型号/可用引脚（不同 S3 模块的 PSRAM/Flash 占用引脚不同）。

确认后可以把 BSP（I2S 初始化 + 音频任务 + 内存分配 + 踩钉/编码器）直接加进 `src/bsp/esp32s3/`。
