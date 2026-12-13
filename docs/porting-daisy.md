# 移植到硬件（Daisy Seed 优先）与自画板方向

本工程所有 DSP/引擎代码不依赖硬件，移植只需要写一个很薄的 BSP 适配层。推荐先用 **Electro-Smith Daisy Seed**（STM32H750 @480MHz + 板载 WM8731 codec + 64MB SDRAM + 8MB Flash）跑通，再考虑自画板。

> 注意：下面的 libDaisy API 以常见版本为例；不同版本签名/枚举可能略有差异，以你实际的 `daisy_seed.h` / `audio.h` 为准。

## 1. 硬件准备

| 物品 | 说明 |
|---|---|
| Daisy Seed | 核心板 |
| 输入缓冲板 | 1MΩ 输入阻抗 + 运放增益（Daisy Seed 的 3.5mm 输入是线路电平，接吉他需要缓冲/放大） |
| 9V 电源 + 5V/3.3V 转换 | Daisy Seed 可用 USB 供电调试，最终产品用 9V |
| 6.35mm 转 3.5mm 转接头 / 音频线 | 吉他、音箱连接 |
| 踩钉、编码器、OLED（可选） | UI |
| 示波器 / USB 声卡 | 测延迟、噪声、CPU 负载 |

## 2. 最小移植代码

```cpp
#include "daisy_seed.h"
#include "audio/audio_engine.h"   // 本工程头文件

using namespace daisy;

static DaisySeed hw;
static fx::AudioEngine engine;

// libDaisy 的“交错（interleaved）”音频回调：
// in/out 是 { L0, R0, L1, R1, ... }，size 是“总采样点数”（= 帧数 × 2）
static void AudioCallback(AudioHandle::InterleavingInputBuffer in,
                          AudioHandle::InterleavingOutputBuffer out,
                          size_t size) {
    // libDaisy 的 size 是“交错采样总数”（= 帧数 × 声道数），
    // 本工程 processInterleaved 的参数是“每声道帧数”，所以要除以声道数
    engine.processInterleaved(in, out, size / fx::kNumChannels);
}

int main(void) {
    hw.Init();

    // 48kHz、48 帧一块 => 1ms 一块；块越小延迟越低、CPU 峰值越高
    hw.SetAudioBlockSize(48);
    hw.SetAudioSampleRate(SaiHandle::Config::SampleRate::SAI_48KHZ);

    // 返回 false 表示有内存分配失败：效果链会降级运行（失败槽位旁路），
    // 产品固件应上报错误或稍后重试 prepare()
    if (!engine.prepare(48000.0f, 48)) {
        // 例如：点亮错误 LED / 串口打印 / 延迟重试
    }

    hw.StartAudio(AudioCallback);

    while (1) {
        // 主循环：UI、踩钉、MIDI、预设切换都放这里（不要放进音频回调）
        // 例：按下踩钉 -> engine.setPedalBypass(true); 或 engine.queuePreset(p);
        System::Delay(1);
    }
}
```

要点：

- **音频回调里只调用 `engine.processInterleaved()`**，其他全部放主循环。
- 回调里不要有 `printf`、Flash 写、动态分配、阻塞等待。
- 块大小 48（1ms）是延迟与 CPU 的平衡点；可以先从 64 帧开始，稳定后再降。
- 采样率固定 48kHz；96kHz 会翻倍 CPU 并增加 codec 延迟，多效果器通常没必要。

## 3. 内存分配（大块内存放 SDRAM）

本工程的大内存需求：

| 模块 | 内存（48kHz 立体声） |
|---|---|
| DelayFx（1350ms 上限） | ~520KB |
| Reverb | ~150KB |
| CabIr（512 taps） | ~8KB |
| 其他 | <10KB |
| **合计** | **约 700KB** |

Daisy Seed 内部 SRAM 只有 1MB 左右（且分 DTCM/AXI 等区域，DMA 缓冲还要占一部分），所以延迟/混响缓冲必须放 **SDRAM**。

Daisy Seed 的 SDRAM 映射在 `0xC0000000` 起（64MB）。两种放法：

### 方法 A：链接脚本 section（推荐）

在链接脚本里加一个 SDRAM section，然后：

```cpp
// 把大缓冲区静态放到 SDRAM（section 名称以你的链接脚本为准）
__attribute__((section(".sdram_bss"), aligned(32)))
static float g_delayLeft[65000];

// 使用本工程 DelayLine 的“外部存储”接口
fx::DelayLine line;
line.prepareWithStorage(g_delayLeft, 65000);
```

对应的 `DelayFx::prepare()` / `Reverb::prepare()` 需要改成使用外部缓冲区（把内部的 `new float[]` 换成传入 SDRAM 指针）。本工程已给 `DelayLine` 提供 `prepareWithStorage()` 接口，改造工作量很小。

### 方法 B：直接用 SDRAM 指针

```cpp
float* sdram = reinterpret_cast<float*>(0xC0000000);
line.prepareWithStorage(sdram, 65000);
```

注意不要和 libDaisy 自己的 SDRAM 使用冲突，具体以 libDaisy 的 SDRAM 示例为准。

### 缓存注意事项

- SDRAM 走 FMC，访问比内部 SRAM 慢；**热点数据（FIR 系数、状态变量）放 DTCM/AXI SRAM**，别放 SDRAM。
- 如果 SDRAM 区域开了 D-Cache，而 DMA 也要访问它，必须做 cache clean/invalidate（本工程的延迟线只被 CPU 访问，不涉及 DMA，问题不大）。
- 上电初始化顺序：`hw.Init()` 会初始化 SDRAM，之后才能访问 0xC0000000。

## 4. 实测 CPU 负载

**GPIO 翻转法**（最直观）：

```cpp
static void AudioCallback(...) {
    dsy_gpio_write(&debugPin, 1);     // 回调开始拉高
    engine.processInterleaved(in, out, size / 2);
    dsy_gpio_write(&debugPin, 0);     // 结束拉低
}
```

用示波器测高电平占空比 = CPU 负载。**目标 < 60%**，并且最坏情况（所有效果全开 + 最大参数）不能超过 90%，否则会偶发 overrun（爆音/死机）。

如果超过预算，按顺序优化：

1. `-O2`、FPU、把系数/状态放内部 SRAM
2. 用 CMSIS-DSP 替换手写卷积/滤波（`arm_fir_f32`、`arm_biquad_cascade_df1_f32`）
3. 把每采样调用的 `tanh`（失真）和 `sin`（合唱 LFO）换成查表/多项式近似
4. Cab IR 换分区 FFT 卷积，或先降到 256 抽头
5. 降低过采样倍数
6. 减少同时启用的效果器（产品 UI 也应该限制）

## 5. 实测整链延迟

方法：**输出接输入的回环**（DAC 输出用线接回 ADC 输入）：

1. 固件里生成一个冲激（单采样脉冲）或短促的 click，从输出通道送出。
2. 同时从输入通道采集回环信号。
3. 比较输入/输出时间戳，得到“DAC + ADC + 块缓冲 + DSP”总延迟。

没有硬件回环时，也可以先在 PC 上用声卡回环测 DAC/ADC 部分，再叠加算法延迟（本工程 15 采样 = 0.31ms）。

目标：**总延迟 < 5ms**。吉他手能感知的阈值大约 5~10ms，高增益音色更敏感。

## 6. 常见上板问题

| 现象 | 排查方向 |
|---|---|
| 完全没声音 | 回调没被调用、codec 未初始化、I2S 主从配错、块大小设置错误 |
| 声音全是噪声/破音 | 采样率/时钟配置不一致、缓冲区长度不对、size 参数理解错（交错 vs 非交错） |
| 声音很小 | Daisy 输入是线路电平，吉他需要输入缓冲放大；输入增益/偏置 |
| 声音断断续续 | CPU 过载（overrun）、块太大或中断优先级被抢占 |
| 底噪大 | Daisy Seed 板载 codec 底噪、USB 供电干扰、输入缓冲噪声、地线 |
| 延迟大 | 块大小太大、codec 滤波器延迟、采样率太低 |
| 切效果爆音 | 没走 crossfade / 参数跳变 / 延迟未补偿 |

## 7. 下一步：自画板方向

Daisy Seed 验证完软件后，产品化自画板建议：

```
MCU: STM32H750VBT6 / STM32H743 (480MHz, 外挂 SDRAM + QSPI Flash)
Codec: CS4272 / WM8731 / AK4556（24bit, 48kHz, I2S）
模拟: 输入缓冲 (1MΩ, OPA1642) + 输出缓冲 + 抗混叠/重建滤波
电源: 9V -> 5V buck -> 3.3V 数字 LDO + 3.3V 模拟 LDO
旁路: 继电器真旁路 + 数字 crossfade
存储: QSPI Flash 存预设/IR/固件
UI: OLED + 编码器 + 踩钉 + LED
调试: SWD 接口 + UART
```

先做 **v0.2 核心板 + 现成输入缓冲模块** 验证固件，再迭代到完整产品板。硬件设计建议参考 Daisy Seed / freeDSP 的开源原理图，避免从零画模拟部分。

## 8. 移植验收清单

- [ ] 音频回调稳定运行 1 小时，无 overrun
- [ ] 整链延迟实测 < 5ms
- [ ] 满幅输入不削顶（检查 ADC 前信号）
- [ ] 旁路切换 100 次无爆音、无断音
- [ ] 预设切换无爆音（tail 是否保留按产品定义）
- [ ] 所有效果器同时开启时 CPU < 60%
- [ ] 本底噪声达标（输入短路测输出）
- [ ] 9V 电源反接/过压保护有效
- [ ] 断电后预设不丢失（Flash 双备份 + CRC）
- [ ] 长时间运行内存稳定（无堆碎片、无泄漏）
