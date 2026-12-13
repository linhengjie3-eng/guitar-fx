# 架构与工程约定

本文档解释“为什么这样写”。代码里所有关键设计都能在这里找到原因和约束。

## 1. 设计目标与硬约束

综合效果器的软件必须在**硬实时**条件下同时满足三件事：

| 约束 | 目标值 | 说明 |
|---|---|---|
| 延迟 | 整链 < 5ms（本工程算法延迟 0.31ms） | 超过 8~10ms 弹奏时会明显“手感和声音对不上” |
| 音质 | 无爆音、无拉链噪声、失真不混叠、本底噪声低 | 一半靠 DSP，一半靠模拟电路和电源 |
| 交互 | 切换预设/旁路/参数时不断音、不爆音 | 靠 crossfade、参数平滑、无锁通信 |

对应到工程约束：

- 音频回调**最坏情况必须在一个块的时长内完成**（48kHz / 48 帧 = 1ms）。
- 音频线程**绝不**：`new/delete`、`malloc`、互斥锁、`printf`、写 Flash、等待。
- 所有可能阻塞的操作（分配内存、读 Flash、解析预设、加载 IR）必须放在初始化或控制线程。

## 2. 分层

```
┌─────────────────────────────────────────────┐
│ pc/offline_test.cpp   测试 / 试听 / 基准      │  ← 产品固件里换成 main + UI
├─────────────────────────────────────────────┤
│ audio/AudioEngine     音频回调入口、整机旁路  │
│ audio/EffectChain     效果链、插槽旁路/延迟补偿│
│ audio/Effect          统一效果器接口 + 参数存储│
│ dsp/*                 纯 DSP 算法（不依赖硬件）│
├─────────────────────────────────────────────┤
│ audio/param.h         参数映射/平滑            │
│ audio/spsc_queue.h    无锁控制队列             │
│ preset/*              预设格式与校验           │
├─────────────────────────────────────────────┤
│ （待移植）BSP：codec 初始化、I2S DMA、GPIO、显示 │
└─────────────────────────────────────────────┘
```

原则：**DSP 代码不 include 任何硬件头文件**，所以能在 PC 上原样编译、原样测试。硬件相关代码只出现在未来的 BSP 层和一个很薄的音频回调适配层。

## 3. 线程模型

只有两个角色：

### 音频线程（I2S DMA 半满/满中断、或 RTOS 最高优先级任务）

调用 `AudioEngine::processBlock()`，每块一次。只读原子量、只写自己的 DSP 状态。

### 控制线程（主循环 / UI 任务 / MIDI 解析任务）

调用 `setSlotParam()`、`setSlotEnabled()`、`setPedalBypass()`、`setMasterGain()`、`queuePreset()`。这些接口内部只写原子量或往无锁队列 push，不会阻塞音频线程。

**重要约定：所有控制 API 必须由同一个控制线程调用。** 预设队列是单生产者队列，`uiPreset_` 也不是多生产者安全的。如果产品里确实有多个控制任务（UI 任务 + MIDI 任务），应在控制侧加一把普通互斥锁串行化——控制线程可以阻塞，音频线程不受影响。

`queuePreset()` 在队列满或预设含非法浮点时返回 false，且**不会**更新 UI 镜像状态；调用方需要重试或提示用户。音频线程每块最多应用 2 个预设，避免异常频率的切换拖慢音频处理。

### 为什么用“原子量 + 无锁队列”而不是互斥锁

- 互斥锁有优先级反转风险：音频线程被低优先级 UI 线程挡住 → 必然爆音。
- 单个 32 位 float 的原子读写本身就是无锁的（Cortex-M7 上 `std::atomic<float>` 是单指令）。
- 预设这种较大结构体通过 SPSC 队列传递，音频线程在回调开头一次性取走，不等待。

## 4. 音频回调时序

```c
void AudioCallback(AudioHandle::InterleavingInputBuffer in,
                   AudioHandle::InterleavingOutputBuffer out,
                   size_t size)  // Daisy Seed 的签名（交错格式）
{
    // 注意：libDaisy 的 size 是“交错采样总数”= 帧数 × 声道数，
    // 本工程 processInterleaved 的参数是“每声道帧数”，所以这里要除以声道数
    engine.processInterleaved(in, out, size / fx::kNumChannels);
}
```

`processBlock()` 内部：

```
1. drainControl()         // 弹出预设队列（最多几项），应用参数
2. 按 maxBlockFrames 分块 // 块大小 = codec/DMA 配置，通常 48~64
3. 每块：
   a. 读原子控制量（主音量、整机旁路、tempo）
   b. 干声写入延迟线并读出“整链延迟对齐后”的干声
   c. EffectChain::process() 原地处理湿声
   d. 主音量平滑 + DC 阻断
   e. 整机干湿 crossfade
4. 结束（不分配、不等待）
```

## 5. Effect 接口契约

```cpp
class Effect {
    const char* name() const;                       // 调试/UI 显示
    bool prepare(float sr, size_t maxBlock);        // 非音频线程：分配内存、算系数
    void reset();                                   // 清空延迟线/滤波器历史
    void process(float* const* buf, size_t frames); // 音频线程：原地处理
    uint8_t paramCount() const;
    size_t latencySamples() const;                  // 1x 采样率下的延迟
    void setTempoBpm(float bpm);                    // 预留：需要节拍同步的效果器覆盖
};
```

- 参数存储和线程安全的 `setParam/getParam` 已经在基类实现，子类只读 `paramTarget(id)`。
- 参数 ID 统一定义在 `param_ids.h`，预设默认值在 `preset.cpp` 里引用同一套 ID。
- `process()` 允许原地（in-place）处理，不允许改采样率、不允许分配。
- 有延迟的效果器必须如实返回 `latencySamples()`，引擎靠它做旁路补偿。
- **`prepare()` 返回 bool**：内存分配失败必须返回 false。失败的效果器会被效果链标记为
  “not ready”，process 时按旁路处理（绝不读空指针）。下次 `prepare()` 会重试分配，
  适用于上电时堆/SDRAM 尚未就绪的场景。

## 6. 参数系统

### 归一化

预设、UI、MIDI 全部使用 0..1。效果器内部用 `mapLin/mapExp` 映射到物理量：

- 增益：线性 dB 区间
- 频率/时间：指数映射（听感均匀）
- 比例（feedback/mix）：线性

好处：预设格式与具体参数范围解耦；换算法、改范围不需要迁移预设格式。

### 平滑

- **逐采样平滑参数**（增益、mix、delay time 等）：`SmoothedParam`（one-pole，默认 20ms）逐采样推进 → 消除 zipper noise。
- **系数类参数**（EQ 增益/频率、drive/delay tone、reverb size/damp、cab high-cut/low-cut、gate 阈值）：按“块速率”做一阶平滑（`prepareBlockRate`），再重算系数，避免 1ms 一跳的阶梯噪声。
- **旁路切换**：`LinearRamp`（15ms）做 dry/wet crossfade → 消除波形不连续造成的爆音。
- **主音量**：在整机 crossfade 之后统一施加，旁路/生效切换时音量不跳变。

> 已知缺口：预设切换目前只更新参数目标值（由上面的平滑收敛），**没有做整链 crossfade**，
> 也没有重置延迟/混响尾音。快速连续切预设时仍可能出现尾音突变。v0.3 建议加“预设切换
> 期间整链 15ms crossfade + spillover 策略”。

### 更新速率

音频线程每块只读一次目标值，昂贵计算（biquad 系数、指数映射）放在块开头；便宜的乘法（增益、mix）逐采样平滑。滤波器系数用“块速率平滑器”过渡，兼顾音质与 CPU。

## 7. 旁路设计（重点）

### 三种常见旁路

| 方案 | 成本 | 优点 | 缺点 |
|---|---|---|---|
| 机械 3PDT 真旁路 | 低 | 断电直通、绝对干净 | 切换爆音（DC 突变）、寿命、踩钉噪声 |
| 继电器真旁路 | 中 | 真旁路、可用软开关控制 | 需要驱动电路、切换有机械延迟 |
| 数字旁路（本工程） | 零硬件 | 无爆音、可 crossfade、可做 spillover | 信号永远过 ADC/DAC，有转换延迟/噪声 |

产品常见做法：**效果器工作时数字旁路 + 继电器做硬件真旁路（断电/无需供电时直通）**。

### 本工程的数字旁路

1. 每个插槽一个 `LinearRamp`（0=旁路，1=生效），切换时 15ms crossfade。
2. 完全旁路且该效果器没有延迟时，**直接跳过处理**（省 CPU）。
3. **有延迟的效果器**（2x 过采样失真延迟 15 采样）：旁路时让干声也延迟 15 采样，保证整链延迟恒定。
   - 否则切换瞬间会听到 0.3ms 的时间跳变（对高增益音色是可闻的“咔”）。
4. 整机旁路同理：输出干声，但延迟整链延迟。

### 延迟补偿的数学

设效果器延迟 L 采样，输入 x[n]：

- 湿声 `y_wet[n] = f(x[n-L])`（效果器输出已经晚了 L）
- 干声必须对齐：`y_dry[n] = x[n-L]`
- crossfade：`y[n] = (1-g)·y_dry[n] + g·y_wet[n]`，两路时间对齐才不会有 comb filter 效应

实现用 `DelayLine`：先 `read(L)` 再 `write(x[n])`（`read` 语义是“读取 d 次写入之前的采样”）。

## 8. 延迟预算

| 环节 | 典型值 @48kHz |
|---|---|
| ADC 群延迟 | 0.3~1ms（codec 不同） |
| 块缓冲 | 48 帧 = 1ms（或 32 帧 = 0.67ms） |
| DSP 算法延迟 | 本工程 15 采样 = 0.31ms（过采样 FIR） |
| DAC 群延迟 | 0.3~1ms |
| **合计** | **约 2~3.5ms** |

目标 <5ms。如果上板实测超过，优先减小块大小（代价：中断更频繁、CPU 峰值压力更大），再检查 codec 的滤波器配置。

## 9. 预设格式

`Preset::serialize()` 输出固定 208 字节（小端），不用 `memcpy` 整个结构体，避免编译器填充/版本差异：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 4 | magic `0x31584647`（"GFX1"） |
| 4 | 2 | version = 1 |
| 6 | 2 | 总长度 = 208 |
| 8 | 16 | name（以 0 结尾） |
| 24 | 4 | enabledMask（bit i = 插槽 i 生效） |
| 28 | 168 | 7 槽 × 6 参数 × float32 |
| 196 | 4 | masterGain |
| 200 | 4 | tempoBpm |
| 204 | 4 | CRC32（覆盖前 204 字节） |

Flash 存储建议：

- 双备份（A/B 区）+ 序号，写坏一个还能回滚。
- 写入顺序：擦除 → 写 → 校验 CRC → 更新序号。
- 掉电保护：写失败时保持旧预设有效。
- 版本升级：`deserialize()` 遇到未知 version 返回 false，固件可加载“出厂默认”或做迁移。
- 数值安全：`serialize()/deserialize()` 都拒绝 NaN/Inf，避免“CRC 正确但内容非法”的预设污染反馈链。

## 10. CPU 预算与测量

### 预算

以 1ms 块（48 帧 @48kHz）为例：目标处理时间 **< 0.5ms**，留 50% 余量应对最坏情况（温度、cache miss、SDRAM 争用）。

### PC 实测（仅相对参考）

见 README 第 6 节：完整效果链约 18x 实时率。**不要直接用这个数字推算 MCU**，上板必须实测。

### MCU 上怎么测

1. 音频回调开头把一个空闲 GPIO 拉高，结尾拉低，示波器看占空比 → 直接就是 CPU 负载。
2. 统计“处理时间超过块时长”的次数（overrun counter），这个值必须为 0。
3. 用 `DWT->CYCCNT`（Cortex-M7）记录每块周期数，串口打印统计（打印不能在音频线程里做，用数组缓存后主循环打印）。

### 优化顺序

1. 编译选项 `-O2`、FPU 打开、把热点缓冲区放 DTCM/AXI SRAM（不要放 SDRAM）。
2. 用 CMSIS-DSP 替换手写 FIR/biquad（`arm_fir_f32`、`arm_biquad_cascade_df1_f32`），M7 的 SIMD/双发射能快数倍。
3. 把每采样调用的 `tanh`（失真）和 `sin`（合唱 LFO）换成查表/多项式近似——M7 没有硬件超越函数，这是两个最大热点。
4. Cab IR 从 512 抽头直接卷积换成 **分区 FFT 卷积**，或先降到 256 抽头。
5. 降低过采样倍数（2x → 关闭），但要接受混叠。
6. 只在需要时处理（例如 Cab/Reverb 在 mix=0 时会跳过处理，本工程已实现；延迟/合唱为了保持延迟线状态暂不跳过）。

## 11. 如何新增一个效果器

以“颤音（Tremolo）”为例：

1. `src/dsp/tremolo.h`：继承 `Effect`，实现 `name/prepare/reset/process/paramCount`，参数 ID 加到 `param_ids.h`。
2. `fx_config.h`：在 `Slot` 里加插槽（注意会改变预设的 enabledMask 位含义 → 属于格式变更，要升 version）。
3. `effect_chain.cpp`：在 `prepare()` 里 `new Tremolo`，在 `applyPreset` 里自动覆盖参数。
4. `preset.cpp`：补默认参数，必要时写迁移逻辑。
5. `pc/offline_test.cpp`：加单元测试（输出无 NaN、参数有效果、延迟正确）。
6. 文档参数表同步更新。

## 12. PC 端编译（Linux/macOS）

```bash
g++ -std=c++17 -O2 -Wall -Wextra -I src -I . \
    pc/offline_test.cpp src/audio/effect_chain.cpp \
    src/audio/audio_engine.cpp src/preset/preset.cpp \
    -o out/fx_test
./out/fx_test          # 在项目根目录运行，生成 out/*.wav
```

MSVC 版本见 `build_pc.bat`（必须 `/utf-8`）。

## 13. 常见坑

| 现象 | 原因 | 处理 |
|---|---|---|
| 周期性“咔哒” | 音频线程里有 printf/锁/分配 | 全部移到控制线程 |
| 旋钮一转就“沙沙” | 参数跳变无平滑 | `SmoothedParam` |
| 切换效果爆音 | 波形不连续 | crossfade + 延迟补偿 |
| 失真“发毛/发砂” | 非线性混叠 | 过采样 + 抗混叠 FIR |
| 底噪大、有开关频率啸叫 | DC-DC 纹波进模拟地 | 电源分区、LDO、地线 |
| 低频“嗡嗡” | 地环路 / 电源纹波 | 单点接地、屏蔽 |
| 声音有直流偏移 | 非线性/IIR 累积直流 | 输出 DC 阻断（已实现） |
| CPU 偶尔过载 | 最坏情况没留余量 | 负载 <60%，overrun 计数为 0 |
| 延迟线内存申请失败 | 放进了内部 RAM | 大数据放 SDRAM（见移植文档） |

## 14. 后续扩展点

- **效果链顺序可配置**：把 `EffectChain` 的固定数组改成“插槽索引表”，预设里保存顺序。
- **USB Audio**：Daisy Seed 有 USB，可用作音频接口；需要 USB 描述符和主机驱动，建议 v0.3 再做。
- **MIDI**：DIN MIDI 或 USB-MIDI，映射到 `setSlotParam` / `queuePreset`。
- **Tap Tempo**：实现 `setTempoBpm`，延迟效果器内部按 BPM 计算时间（时间参数从毫秒改为音符时值）。
- **Spillover**：切换预设时不 reset 延迟/混响，让尾音自然衰减（需要参数过渡策略）。
- **IR 分区卷积**：FFT 卷积支持 1024~2048 抽头 IR，CPU 远低于直接卷积。

## 15. 已知取舍与限制

这些是当前 v0.1 骨架有意接受的限制，产品化前需要处理：

| 限制 | 说明 | 建议 |
|---|---|---|
| 预设切换无整链 crossfade | 参数会平滑收敛，但尾音/反馈状态不重置，快速切换可能突变 | v0.3 加整链 crossfade + spillover |
| 整机旁路冻结效果链 | 旁路时跳过 `chain_.process()`，延迟/混响尾音不推进，退出旁路可能带出旧尾音 | 产品定义旁路行为（静音尾音/继续处理 N 秒） |
| Tempo 是预留接口 | `setTempoBpm` 暂无效果器消费，Tap Tempo 未实现 | v0.3 实现 Delay 的 BPM 同步 |
| 固定 2 声道 | 各效果器内部写死双声道 | 若改单声道/多声道需统一用 `kNumChannels` |
| 2x 过采样 + 31 抽头 | 24~30kHz 谐波衰减有限，是音质/CPU 折中 | 需要更高指标可用 4x 或 63 抽头 |
| 运行中不能切换 IR | `CabIr::loadIr` 非线程安全，只适用于音频停止时 | v0.2 做双缓冲 + 原子发布 |
| IR 为直接卷积 | 512 抽头立体声约 49M MAC/s，M7 上偏重 | 分区 FFT 卷积 |
| PC 基准不代表 MCU | x86 与 Cortex-M7 差异大 | 上板用 GPIO/DWT 实测 CPU 负载 |
