# 电吉他综合效果器 · 嵌入式 DSP 软件骨架

这是一个**可以直接编译、运行、试听**的电吉他综合效果器软件骨架，面向“会嵌入式开发、但 DSP 和模拟电路经验不多”的开发者。

它不是一个成品产品，而是把综合效果器固件里最难、最容易踩坑的那一层——**实时音频引擎 + DSP 效果链 + 预设系统**——先搭对，再逐步往上加硬件、UI 和产品化。

---

## 1. 现在能做什么

- **7 个可用效果器**：噪声门、三段 EQ、过载失真（2x 过采样）、合唱、延迟、混响、箱体 IR 卷积
- **完整音频引擎**：块处理、无锁控制、参数平滑、整机旁路、旁路延迟补偿、DC 阻断、主音量
- **工程健壮性**：内存分配失败可降级运行、NaN/Inf 防护、支持交错与 in-place 两种音频接口
- **预设系统**：版本化 + CRC32 校验的序列化格式（可安全写入 Flash）
- **PC 离线测试**：不接任何硬件就能跑 DSP 和试听
- **52 项自动检查全部通过**（见第 6 节实测数据）
- **文档**：DSP 入门、模拟电路入门、Daisy Seed 移植指南

暂时**没有**：硬件 PCB、屏幕/编码器 UI、Flash 存储实现、USB Audio、MIDI 实现。这些在 [路线图](#8-路线图)里。

---

## 2. 快速开始（Windows + Visual Studio 2022）

```bat
REM 1) 编译
build_pc.bat

REM 2) 跑测试并渲染演示音频（out\demo_*.wav）
out\fx_test.exe

REM 3) 试听自己的吉他录音（先录成 WAV，手机/声卡都行）
out\render_wav.exe my_guitar.wav my_tone.wav crunch

REM 4) 分析渲染结果（可选，需要 numpy）
python pc\analyze_wav.py
```

`render_wav.exe` 支持 PCM 8/16/24/32bit、32bit float、单/双声道、任意采样率（内部重采样到 48kHz），
可选预设 `dry` / `clean` / `crunch` / `lead`，还可以加载**真实箱体 IR**：

```bat
REM 用真实箱体 IR（强烈推荐；wav 格式，48kHz 最佳，超过 1024 抽头会截断）
out\render_wav.exe my_guitar.wav my_tone.wav crunch --ir my_cab_ir.wav
```

生成文件：

| 文件 | 说明 |
|---|---|
| `out/demo_dry.wav` | 干声参考（未染色，用于 A/B） |
| `out/demo_v2_arp_clean.wav` | 分解和弦清音（合成 DI，相对好听一些） |
| `out/demo_v2_crunch.wav` | 过载节奏 |
| `out/demo_v2_lead.wav` | 主音（失真 + 合唱 + 延迟 + 混响 + 箱体） |
| `out/demo_v2_di.wav` | 物理建模拨弦 DI（未过效果） |
| `out/tone_gdd_arp.wav` | **Gate → Drive → Delay** 组合（分解和弦，推荐先听） |
| `out/tone_gdd_riff.wav` | Gate → Drive → Delay 组合（闷音节奏） |
| `out/tone_gdd_arp_wet.wav` | 上面组合 + 轻混响（更湿版） |
| `out/tone_gdd_preset.txt` | 上述预设的完整参数（0..1 归一化值） |
| `out/blues_di.wav` | 布鲁斯乐句干声 DI（E 小调，带推弦/揉弦） |
| `out/blues_gdd.wav` | 布鲁斯乐句过 **Gate → Drive → Delay**（推荐） |
| `out/blues_gdd_wet.wav` | 同上 + 轻混响（更湿版） |
| `out/blues_clean.wav` | 布鲁斯乐句清音参考 |
| `out/gm_guitar_dry.wav` | **真实采样吉他 DI**：Windows GS Wavetable Synth 演奏的布鲁斯（带推弦），WASAPI 环回录制 |
| `out/gm_gdd.wav` | 上述真实采样 DI 过 **Gate → Drive → Delay**（推荐先听） |
| `out/gm_gdd_wet.wav` | 同上 + 混响 |
| `out/gm_clean.wav` / `gm_crunch.wav` / `gm_lead.wav` | 真实采样 DI 的清音/过载/主音参考 |

用任意播放器/DAW 打开即可试听；`pc/analyze_wav.py` 会打印峰值、RMS、直流偏移和频段能量分布。
`pc/make_guitar_demo.py` 可重新生成合成 DI（需要 numpy）。

## 用真实录音试听（强烈推荐）

> **合成 demo 只能验证算法链路，不能代表音色。** 想判断音色好坏，必须用真实吉他 DI + 真实箱体 IR。

### 1) 准备真实吉他 DI（二选一）

- **最佳：自己录一段**——电吉他 → 声卡/综合效果器 USB 录音，录**干声**（不要过音箱/效果器），
  峰值 -12~-6dB，44.1kHz/48kHz 都行，保存为 `out/real_guitar.wav`。
- **或下载现成的真实吉他 DI**：NAM（Neural Amp Modeler）项目的 example_audio/input.wav（约 288KB）：
  <https://github.com/sdatkinson/NeuralAmpModelerCore/blob/main/example_audio/input.wav>
  打开页面点右上角 **Download raw file**，另存为 `out/real_guitar.wav`。
  （仅本地测试用；商用请确认音频授权）
- 更多 CC0 真实电吉他采样：<https://freepats.zenvoid.org/ElectricGuitar/clean-electric-guitar.html>

### 2) 真实箱体 IR（可选，但音色提升最大）

- Science Amps 免费 4x12 IR：<https://www.scienceamps.com/irs.html>
- 下载一个 `.wav` IR，保存为 `out/cab_ir.wav`（48kHz 最佳；超过 1024 抽头会截断）
- 注意 IR 版权：本地测试可以，产品化需要授权

### 3) 一键渲染

```bat
pc\render_real_demo.bat
```

会生成 `out/real_dry.wav`（干声）、`real_clean.wav`、`real_crunch.wav`、`real_lead.wav`、
`real_gdd.wav`（你的 Gate+Drive+Delay 链）、`real_gdd_wet.wav`（+混响）。
把文件放进 `out/` 后告诉我，我可以按你的琴/听感继续调参数。

> **关于合成 demo 音色（务必先看）：**
> 这些 demo 是**程序合成的“假吉他”（Karplus-Strong 拨弦模型）+ 程序合成的箱体 IR**，
> 只用于验证效果器算法和链路，**不代表真实音色**。真实音色 80% 取决于：
> 真实吉他 DI 信号、真实箱体 IR（话筒/摆位）、模拟输入前级、增益级。
> 想判断音色，请用声卡/综合效果器录一段**干声 DI**（不要过任何效果），
> 再用 `render_wav --ir <真实IR.wav>` 处理——和合成 demo 不是一个东西。
> 免费/授权 IR 可在网上找（注意版权），或从箱体模拟插件导出。

> Linux / macOS 也可以用 g++ 编译，命令见 [文档](docs/architecture.md#12-pc-端编译linuxmacos)，需要 C++17。

**重要：代码源文件是 UTF-8 中文注释，MSVC 必须加 `/utf-8` 编译选项**（`build_pc.bat` 已带）。

---

## 3. 目录结构

```
guitar-fx/
├─ build_pc.bat              # Windows/MSVC 构建脚本
├─ README.md
├─ bsp/
│  └─ esp32s3/               # ESP32-S3 验证板工程（ESP-IDF + PCM1808/5102A + ILI9341/LVGL UI）
├─ docs/
│  ├─ architecture.md        # 架构、线程模型、实时规则、预设格式、如何加效果器
│  ├─ dsp-primer.md          # 零基础 DSP 入门（对照本工程代码）
│  ├─ hardware-primer.md     # 模拟电路/电源/旁路/测量入门
│  ├─ porting-daisy.md       # 移植到 Daisy Seed（STM32H750）及自画板方向
│  └─ porting-esp32s3.md     # ESP32-S3 路线与裁剪思路
├─ pc/
│  ├─ offline_test.cpp       # 离线测试 + 测试信号渲染 + 性能基准
│  ├─ render_wav.cpp         # 试听工具：WAV -> 效果器 -> WAV（支持 --ir 真实箱体 IR）
│  ├─ demo_presets.h         # PC 试听用预设（dry/clean/crunch/lead）
│  ├─ make_guitar_demo.py    # Karplus-Strong 合成吉他 DI（试听素材）
│  ├─ mono_smoke.cpp         # FX_MONO=1 单声道冒烟测试
│  ├─ wav_writer.h           # 极简 WAV 写入
│  └─ analyze_wav.py         # 渲染结果频谱分析
├─ src/
│  ├─ fx_config.h            # 声道/块大小/插槽顺序
│  ├─ audio/
│  │  ├─ effect.h            # 所有效果器统一接口（线程模型写在这里）
│  │  ├─ effect_chain.h/.cpp # 效果链 + 旁路 crossfade + 延迟补偿
│  │  ├─ audio_engine.h/.cpp # 音频线程入口、整机旁路、预设队列
│  │  ├─ param.h             # 参数映射/平滑/线性斜坡
│  │  ├─ param_ids.h         # 各效果器参数 ID
│  │  └─ spsc_queue.h        # 无锁单生产者/单消费者队列
│  ├─ dsp/
│  │  ├─ gate.h  eq.h  drive.h  chorus.h  delay.h  reverb.h  cab_ir.h
│  │  ├─ biquad.h            # RBJ Audio EQ Cookbook 二阶滤波器
│  │  ├─ delay_line.h        # 延迟线（支持小数延迟插值）
│  │  └─ oversampler.h       # 2x 过采样（31 抽头窗函数 sinc）
│  └─ preset/
│     └─ preset.h/.cpp       # 预设结构 + 序列化 + CRC32
└─ out/                      # 构建产物 + 演示 wav
```

---

## 4. 架构一图

```
   音频线程（I2S DMA 中断 / 回调）                        控制线程（UI / MIDI）
 ┌───────────────────────────────────────┐          ┌──────────────────────────┐
 │ AudioEngine::processBlock()           │          │ 旋钮/踩钉/编码器          │
 │  ├─ drainControl()  预设队列(无锁)     │  <────   │ setSlotParam()           │
 │  ├─ 干声对齐延迟（整链延迟补偿）        │  原子量  │ setSlotEnabled()         │
 │  ├─ EffectChain::process()            │          │ setPedalBypass()         │
 │  │   Gate → EQ → Drive → Chorus →     │          │ queuePreset()            │
 │  │   Delay → Reverb → Cab              │          └──────────────────────────┘
 │  ├─ 主音量 + DC 阻断                    │
 │  └─ 整机 dry/wet crossfade             │
 └───────────────────────────────────────┘
            │                                    ▲
            ▼                                    │
        I2S / codec                        参数目标值（atomic）
```

关键点（细节见 [docs/architecture.md](docs/architecture.md)）：

1. **音频线程绝不分配内存、不加锁、不打印**；所有大内存在 `prepare()` 阶段分配。
2. **参数统一 0..1 归一化**，UI/预设/MIDI 只传归一化值，效果器内部映射物理量。
3. **参数平滑**：旋钮变化用 one-pole 平滑，旁路切换用 15ms 线性 crossfade，避免“拉链噪声”和“咔哒声”。
4. **旁路延迟补偿**：2x 过采样的失真会引入 15 采样延迟；旁路它时干声也延迟 15 采样，保证**整链延迟恒定**。
5. **整机旁路保持恒定延迟**，切换时只有音色变化、没有时间跳变。

---

## 5. 效果器与参数表

参数值全部是 0..1 归一化，引擎/预设只存归一化值。

| 插槽 | 效果器 | 参数（ID 顺序） | 映射 | Init 默认 |
|---|---|---|---|---|
| Gate | 噪声门 | 0 threshold / 1 release | -60..-10dB / 20..500ms | 0.15 / 0.5 |
| EQ | 三段 EQ | 0 lowGain / 1 midGain / 2 midFreq / 3 highGain | ±15dB @120Hz / ±15dB / 200..5000Hz / ±15dB @4kHz | 全 0.5（0dB） |
| Drive | 过载 | 0 drive / 1 tone / 2 level | 1..80x / 500..9000Hz / 0..2x | 0.2 / 0.6 / 0.5 |
| Chorus | 合唱 | 0 rate / 1 depth / 2 mix | 0.1..6Hz / 0..7ms / 0..1 | 0.3 / 0.4 / 0 |
| Delay | 延迟 | 0 time / 1 feedback / 2 tone / 3 mix | 20..1200ms / 0..0.95 / 400..9000Hz / 0..1 | 0.4 / 0.35 / 0.6 / 0 |
| Reverb | 混响 | 0 size / 1 damping / 2 mix / 3 preDelay | 房间反馈 0.70..0.98 / 0..1 / 0..1 / 0..120ms | 0.5 / 0.5 / 0 / 0.2 |
| Cab | 箱体模拟 | 0 mix / 1 highCut / 2 lowCut | 0..1 / 3..12kHz / 60..250Hz | 0 / 0.6 / 0.3 |

> 信号链顺序固定为 Gate → EQ → Drive → Chorus → Delay → Reverb → Cab（`fx_config.h` 里可改）。

---

## 6. 实测数据（PC 离线测试，2026-12）

```
整链延迟            15 采样 @48kHz = 0.31ms（不含 ADC/DAC 硬件延迟）
2x 过采样器延迟     15 采样精确匹配；冲激峰值 0.951 @15，直流增益 1.0000
失真 THD 估计       22.2%（440Hz 基频，drive=0.6）
EQ 低架验证         +11.99dB（期望 +12dB）
单插槽旁路误差      0.00e+00（延迟补偿精确对齐）
整机旁路误差        0.00e+00（输出严格等于输入延迟信号）
交错 vs planar      0.00e+00（两种音频接口逐样本一致）
原地 vs 分离缓冲    0.00e+00（支持 in == out 处理）
参数扫描            0 次大幅跳变（无爆音），输出无 NaN/Inf
演示音频峰值/RMS    clean 0.411/0.047  crunch 0.887/0.175  lead 0.707/0.138
PC 实时率参考       完整效果链约 18x，Cab(512tap) 约 25x，Drive 约 90x（x86，仅相对参考）
```

52 项自动检查全部通过：预设序列化/CRC/NaN 拒绝、无锁队列、EQ 增益、过采样器、
失真谐波、引擎延迟与旁路、数值健壮性、交错/原地接口一致性、参数扫描稳定性、初始化校验。

> **注意**：以上是 PC x86 数据。Cortex-M7 @480MHz 大约比 PC 慢 10~20 倍（浮点标量场景），上板后必须实测 CPU 负载，见 [移植文档](docs/porting-daisy.md)。

---

## 7. 第一次读代码建议顺序

1. `src/fx_config.h` → 全局约定（插槽顺序、块大小）
2. `src/audio/effect.h` → 效果器接口和线程规则
3. `src/audio/param.h` → 参数映射与平滑
4. `src/dsp/eq.h` + `src/dsp/biquad.h` → 最简单的完整效果器
5. `src/dsp/drive.h` + `src/dsp/oversampler.h` → 失真与抗混叠
6. `src/dsp/delay_line.h` → 延迟线，然后看 chorus/delay/reverb
7. `src/audio/effect_chain.cpp` → 旁路 crossfade 与延迟补偿
8. `src/audio/audio_engine.cpp` → 音频线程入口与整机旁路

---

## 8. 路线图

| 版本 | 目标 | 关键任务 |
|---|---|---|
| **v0.1（当前）** | 软件骨架验证 | 7 效果 + 引擎 + 预设 + PC 离线测试 |
| **v0.1.5** | ESP32-S3 验证板 | 单声道优化、单声道冒烟测试、ESP-IDF BSP、PCM1808/PCM5102A I2S、ILI9341/LVGL 触摸 UI |
| **v0.2** | 上板跑起来 | Daisy Seed 移植、脚踏/编码器/OLED、Flash 预设存储、CPU/延迟实测、加载真实 IR |
| **v0.3** | 可用的综合效果器 | 效果链顺序可配、MIDI PC/CC、Tap Tempo、USB Audio、输出限幅、预设库 |
| **v1.0** | 产品化 | 自画 STM32H7 + 独立 codec 板、继电器真旁路、EMC/认证、量产测试治具 |

---

## 9. 文档索引

- **[docs/architecture.md](docs/architecture.md)**：线程模型、接口契约、旁路与延迟设计、预设格式、CPU 预算、新增效果器步骤
- **[docs/dsp-primer.md](docs/dsp-primer.md)**：给嵌入式工程师的 DSP 入门（采样、dB、biquad、过采样、延迟线、卷积、参数平滑）
- **[docs/hardware-primer.md](docs/hardware-primer.md)**：模拟电路入门（输入缓冲、电源、codec、旁路、地线、测量）
- **[docs/porting-daisy.md](docs/porting-daisy.md)**：Daisy Seed 移植代码、SDRAM 分配、CPU 负载测量、自画板方向
- **[docs/porting-esp32s3.md](docs/porting-esp32s3.md)**：ESP32-S3 路线（外挂 PCM1808/PCM5102A、I2S 全双工 BSP、资源裁剪、实测方法）

---

## 10. 许可与说明

- 本工程为教学/原型骨架，可自由修改使用。
- 演示用箱体 IR 由程序合成（`generateDemoIr()`）；正式产品请使用获得授权的测量 IR。
- 真实电吉他效果器的音色很大程度取决于模拟前端（输入阻抗、增益结构、电源）和箱体 IR，软件只是其中一半。
