# ESP32-S3 吉他综合效果器：架构、DSP 实现与学习手册

> 适用读者：会一点 C/C++、玩过单片机，但没做过实时音频 DSP 的同学。
> 本文既是项目文档，也是一份"数字音频效果器"入门教材，最后附简历写法与面试追问。

---

## 0. 先建立一张全局图

这个项目解决的问题是：

> 把一把电吉他的模拟信号，实时地变成"带失真、延迟、混响、箱体模拟"的数字音色，延迟低到手指拨弦和耳朵听到之间感觉不出间隔。

一句话概括系统分工：

| 角色 | 器件 | 职责 |
|---|---|---|
| 主控 | ESP32-S3-WROOM-2（双核 240MHz，32MB Flash，内部 512KB SRAM） | 跑 FreeRTOS + LVGL + 音频 DSP + Web 服务 + OTA |
| 输入 | 6.35 输入座 + 100nF + 2×10k | 把吉他高阻信号耦合、偏置到 ADC 量程中点 |
| 输出 | UDA1334A（I2S DAC） | 把数字音频还原成模拟线路电平，送音箱/功放 |
| 显示 | ILI9341 320×240 SPI TFT | 参数界面、预设、调音表、OTA 进度 |
| 触摸 | XPT2046 电阻触摸 | 操作界面 |
| 手机端 | 浏览器访问 `http://192.168.4.1` | 无 App 的 Web 控制台、固件升级 |

系统数据流：

```
吉他 ──▶ 6.35 ──▶ 100nF ──▶ GPIO1(ADC) ──▶ 效果链(DSP) ──▶ I2S ──▶ UDA1334A ──▶ 6.35 ──▶ 音箱
                                              ▲
                                     LVGL 界面 / 手机 Web / 按键
```

> 关键设计：**音频路径上没有任何动态内存分配、没有锁、没有文件 IO**。所有"重活"都在初始化阶段做完，音频线程只做纯计算。这是实时音频的第一原则。

---

## 1. 硬件与引脚

### 1.1 主控与存储

- ESP32-S3-WROOM-2，32MB Octal Flash（配置为 DIO 启动，运行时自动切 Octal）。
- 内部 SRAM 约 512KB，可用堆约 300KB 出头——这是整个项目最紧张的资源。
- 没有外挂 PSRAM（试过，工具链/启动配置风险大，最终放弃，靠"减内存"解决）。

### 1.2 引脚分配（全部集中在 `bsp_pins.h`）

| 功能 | 信号 | GPIO |
|---|---|---|
| I2S 输出 | BCLK | 4 |
| I2S 输出 | WS/LRCK | 5 |
| I2S 输出 | DOUT | 6 |
| 吉他输入 | ADC1_CH0 | 1 |
| LCD | SCLK / MOSI / MISO | 12 / 11 / 13 |
| LCD | CS / DC / RST / BL | 10 / 9 / 8 / 14 |
| 触摸 | T_CLK / T_DIN / T_OUT / T_CS | 39 / 40 / 41 / 42 |
| 触摸 | T_IRQ（可省） | 38 |
| 按键 | BOOT（短按旁路，长按切预设） | 0 |

避开的引脚：`GPIO0/3/45/46`（启动 strapping）、`GPIO19/20`（USB）、`GPIO26~37`（Flash/PSRAM）。

> 工程经验：**板级差异收敛到一个头文件**。换板子只改 `bsp_pins.h`，业务代码一行不动。

### 1.3 输入电路：为什么要 100nF + 两个 10k

ESP32-S3 的 ADC 只能测 0~3.3V 的单极性电压，而吉他输出是围绕 0V 的双极性交流信号。所以必须：

```
6.35 尖端 ── 10µF ──┬── GPIO1
                    ├── 10k ── 3.3V
                    └── 10k ── GND
6.35 套筒 ──────────── GND
```

- **10µF**：隔直。不让直流进入拾音器，也不让拾音器的直流影响 ADC。
- **两个 10k**：把节点偏置到 3.3V/2 ≈ 1.65V，信号就能"骑"在这个中点上下摆动。
- 为什么不用 1M？1M 阻抗高，节点像天线一样收 50Hz 工频，底噪极大；10k 低阻虽然会多吃一点拾音器信号，但噪声小得多。实测从"全是嗡嗡"变成"能听清"。

### 1.4 输出：为什么最后选了 UDA1334A

- 只需要 `BCLK / WSEL / DIN` 三根线 + 5V/GND；
- 不需要 MCLK、不需要 SCK 接地、不需要 XSMT 跳线；
- 自带 3.5mm 输出，可直接进 6.35 转接。

对比 PCM5102A 模块：那块板背面有 4 组配置焊盘（FLT/DEMP/XSMT/FMT），出厂全断开，配置错就是静音；排查成本极高（见第 10 章）。

---

## 2. 软件分层与目录

```
guitar-fx/
├── src/                       纯 DSP 与业务逻辑（不依赖 ESP-IDF，可在 PC 上编译测试）
│   ├── audio/                 Engine、EffectChain、Effect 基类、参数映射、SPSC 队列
│   ├── dsp/                   Gate/EQ/Drive/Chorus/Delay/Reverb/CabIr/Biquad/Oversampler
│   ├── preset/                预设结构、序列化、CRC32
│   └── fx_config.h            声道数、插槽数、块大小、延迟上限
├── bsp/esp32s3/
│   ├── main/                  app_main、UI、Web、OTA、I2S、ADC、引脚定义
│   └── components/guitar_fx/  把 src/ 包成 ESP-IDF 组件（CMake 里注入 FX_MONO 等宏）
└── ...
```

**为什么 DSP 要和平台解耦？**
`src/` 里没有任何 `esp_*` 头文件。好处是：

1. 可以在 PC 上跑单元测试、离线渲染 WAV 试听；
2. 换 MCU（ESP32 → STM32 → Daisy）只重写 BSP；
3. 音频算法的 bug 不会和 RTOS/驱动 bug 混在一起，排查快。

---

## 3. 音频流水线：实时性是怎么保证的

### 3.1 时间预算

- 采样率 48kHz，块大小 64 帧 → 每块 **1.333ms** 必须处理完。
- 实测 `block=458~890µs`，`cpu≈70%`，`overruns=0`（没有丢块）。
- 剩下约 30% 余量留给 Wi-Fi、LVGL 偶发抢占。

> 这条"预算"是所有 DSP 取舍的依据：任何算法只要把块时间推过 1.33ms，就会爆音。4x 过采样失真实测要 2.4ms，所以最终用 2x。

### 3.2 线程模型

| 任务 | 优先级 | 职责 |
|---|---|---|
| 音频任务 | 最高（固定在核 0/1） | 读 ADC → 效果链 → 写 I2S，绝不阻塞 |
| LVGL 任务 | 中 | 刷新界面、处理触摸 |
| 监控任务 | 低 | 每 2 秒打印 cpu/heap/overruns/输入峰值 |
| Wi-Fi/HTTP | 系统 | 配网、Web、OTA |

控制信息（切预设、改参数、旁路）通过 **SPSC 无锁队列** 和 `std::atomic` 传给音频线程：

- UI 只写 `atomic` 目标值，音频线程每块读一次；
- 连续量（音量、延迟时间）用 `SmoothedParam` 做 20~60ms 平滑，避免"拉链噪声"；
- 整套预设切换走 `SpscQueue<Preset,4>`，音频线程在块边界应用，保证原子性。

**音频线程里绝对不能做的事**：`new/malloc`、`printf`、文件读写、加锁、等信号量。

### 3.3 内存预算（最痛的部分）

| 项目 | 占用 |
|---|---|
| I2S DMA + 驱动 | ~10KB |
| Delay 400ms 单声道 float | ~77KB |
| Reverb（8 comb + 4 allpass + pre-delay） | ~60KB |
| Cab IR 128 taps | <1KB |
| LVGL 绘制缓冲 | 20~100KB（可调） |
| Wi-Fi + HTTP + Web | ~60KB |

内部 RAM 只有 200KB 左右可用，所以做了三件事：

1. `FX_MONO=1`：单声道，所有缓冲减半；
2. `FX_DELAY_MAX_MS=400`：延迟缓冲从 600ms 降到 400ms；
3. **UI 先初始化**：让 LVGL 先拿到缓冲，音频再分配，避免"音频吃光堆 → LVGL 创建失败"。

---

## 4. DSP 算法逐个讲

效果链顺序是固定的：

```
吉他 → Gate → EQ → Drive → Chorus → Delay → Reverb → Cab → 主音量 → 软限幅 → 输出
```

每个效果器都实现同一个接口（`Effect`）：`prepare / reset / process / setParam`。参数统一用 **0..1 归一化值**，效果器内部再映射成物理量（`mapLin` 线性、`mapExp` 指数）。

### 4.1 噪声门 Gate：高增益音色的第一道关口

原理：跟踪输入包络，低于阈值时把增益平滑拉到 0。

```cpp
env_ += (x - env_) * (x > env_ ? attackCoeff : releaseCoeff);
if (env_ > openLin) open_ = true;
else if (env_ < closeLin) open_ = false;   // 滞回：关阈值比开阈值低 6dB
```

三个细节：

1. **滞回**：开阈值 -60~-10dB 可调，关阈值固定低 6dB，避免信号在阈值附近抖动导致"噗噗"；
2. **1ms 快速打开、20~500ms 可调释放**：打开慢会"吃"掉拨弦起音，关闭快会有"咔哒"；
3. 参数按块平滑（`SmoothedParam`），扫旋钮时没有阶梯噪声。

### 4.2 三段 EQ：低架 + 峰值 + 高架

- 低架 120Hz、±15dB；
- 中频峰值 200~5000Hz（指数映射）、Q=0.9、±15dB；
- 高架 4kHz、±15dB。

实现要点：

- 用 **Biquad（双二阶 IIR）**，直接I型转置结构，每采样 5 次乘加；
- 四个物理量先做 20ms 平滑，再重算系数；
- **只有参数真的变化时才重算系数**——`sin/cos/pow` 每块重算 3 个滤波器要约 500µs，静止时完全没必要。

### 4.3 失真 Drive：2x 过采样 + 软硬混合削波

信号链：`预增益 → 9kHz 预低通 → 90Hz 高通 → 2x 过采样 → 削波 → tilt 音色 → 电平`。

```cpp
auto shaper = [&](float x) {
    const float soft = fastTanh(x + bias) - biasComp;   // 软削波，圆润
    const float hard = std::clamp(x, -1.0f, 1.0f);      // 硬削波，锋利
    return soft + (hard - soft) * blend;                // drive 越大越"利"
};
```

为什么这么做：

- **2x 过采样**：非线性会产生大量高频谐波，不升采样会混叠成"数字毛刺"。4x 实测超预算（2.4ms），2x + 削波前 9kHz 低通是性能与音质的折中。
- **软硬混合**：`blend = 0.2 × drive`，低增益偏 tanh（过载），高增益偏硬削（金属）。
- **自动增益 `1/sqrt(drive)`**：换增益时音量不跳。
- **tilt 音色**：800Hz 分频，只调高低比例，比单一低通更像音箱的 tone 旋钮。
- **90Hz 高通**：模拟放大器输入耦合，去掉过载时的低频糊。
- 该效果器有固定 7 个采样延迟，效果链会自动做旁路延迟补偿。

### 4.4 合唱 Chorus：LFO 调制短延迟

- 基础延迟 12ms，深度 0~7ms，速率 0.1~6Hz；
- 左右声道 LFO 相差 90°，得到立体声宽度；
- **正弦递推**代替每采样 `std::sin`：

```cpp
const float s2 = lfo * cosInc + cosState_[ch] * sinInc;
cosState_[ch] = cosState_[ch] * cosInc - lfo * sinInc;
```

原来每采样调一次 `sin` 要 ~250µs/块，递推后只需 4 次乘加。

### 4.5 延迟 Delay：反馈 + 磁带式变暗

- 时间 20~400ms（指数映射），反馈 0~0.95，tone 400~9000Hz，mix 干湿比；
- 反馈路径里加一阶低通，模拟老式磁带回声"越回越暗"；
- 延迟时间做 **60ms 平滑**：转旋钮时产生磁带式变调，而不是"咔"的跳变；
- 内存：单声道 400ms @48k ≈ 77KB。

### 4.6 混响 Reverb：Freeverb 结构

- **8 个并联梳状滤波器**制造密集早期反射；
- **4 个串联全通滤波器**让回声更平滑、扩散；
- 左右声道延迟长度错开 23 个采样（stereo spread）；
- 参数：size（反馈 0.70~0.98）、damping（高频阻尼）、mix、pre-delay 0~90ms。

### 4.7 箱体模拟 CabIr：FIR 卷积

真实"箱体 + 话筒"的冲激响应就是一个 FIR 滤波器，把吉他信号和它卷积，就得到"录出来的箱体声"。

- 直接型 FIR，128 taps（`FX_CAB_DEFAULT_TAPS`）；
- 支持从 SPIFFS 加载 `ir.wav`（48kHz/16bit，512 taps 会重采样到 128）；
- 额外低切 60~250Hz、高切 3~12kHz，模拟话筒频响；
- 没有 IR 文件时用 `generateDemoIr()` 程序生成：喇叭模态 + 早期反射 + 扩散尾音。

> 512 taps 立体声直接卷积约 49M MAC/s，S3 单核扛不住，所以默认 128 taps；要更高精度得换分区 FFT 卷积。

### 4.8 主输出：软限幅、CLIP、DC 阻断、旁路

- 主音量平滑后施加；
- **软限幅**（tanh）防止 DAC 前硬削，同时统计触顶采样数驱动界面 CLIP 指示；
- **DC 阻断**（一阶高通）去掉 ADC 偏置残留；
- **旁路 crossfade 15ms** + **整链延迟补偿**：踩下/抬起踏板时只有音色变化，没有时间跳变和爆音。

延迟补偿是容易被忽略的工程点：Drive 有过采样延迟、Chorus/Delay 有缓冲延迟，如果旁路时直接跳过，整链延迟会从 7 个采样变成 0，听起来就是"啪"的一下时间跳变。

---

## 5. 参数与预设系统

### 5.1 归一化参数

所有参数存成 0..1 的 float：

| 效果 | 参数 | 映射 |
|---|---|---|
| Gate | threshold / release | -60~-10dB / 20~500ms |
| EQ | low / mid / midFreq / high | ±15dB / 200~5000Hz |
| Drive | drive / tone / level | 1~80x / 0~1 / 0~2 |
| Chorus | rate / depth / mix | 0.1~6Hz / 0~7ms / 0~1 |
| Delay | time / feedback / tone / mix | 20~400ms / 0~0.95 / 400~9000Hz |
| Reverb | size / damping / mix / preDelay | 0.70~0.98 / 0~1 / 0~90ms |
| Cab | mix / highCut / lowCut | 0~1 / 3~12kHz / 60~250Hz |

好处：UI 滑条、Web 滑条、MIDI CC、预设文件全都用同一套 0..1，不需要为每个参数写转换。

### 5.2 预设序列化（掉电安全）

```cpp
struct Preset {
    static constexpr uint32_t kMagic = 0x31584647u; // "GFX1"
    static constexpr uint16_t kVersion = 1;
    char name[16];
    float params[kNumSlots][kMaxParamsPerSlot];
    uint32_t enabledMask;
    float masterGain, tempoBpm;
};
```

- **不直接 memcpy 结构体**，而是 `serialize()` 按小端逐字段写，避免编译器对齐/填充随版本变化；
- 带 magic + version + CRC32：写坏、版本不匹配都能检测；
- 存 NVS（键值存储），掉电不丢；
- 4 个出厂预设：Rock、Clean、Metal、Punk；`kFactoryPresetRevision` 变了会自动重刷，避免旧参数格式残留。

---

## 6. UI：LVGL + ILI9341 + XPT2046

### 6.1 显示

- SPI2，60MHz（80MHz 偶发花屏，已放弃）；
- 320×240 横屏；
- LVGL 8.x，双缓冲或单缓冲按内存情况自动选择。

### 6.2 触摸

手写 XPT2046 驱动（不依赖第三方组件），独立 SPI3（GPIO39~42）。注意：

- GPIO39~42 是 JTAG 脚，接了触摸就不能再用外部 JTAG 调试；
- 读数接近 0/4095 视为"未触摸"，没接线也不会乱点；
- 标定参数（`SWAP_XY / MIRROR_X / MIRROR_Y / RAW_MIN / RAW_MAX`）全部宏定义在 `bsp_pins.h`。

### 6.3 界面结构

- 主界面：预设名、7 个效果块（开关 + 选中）、主音量、TAP、CLIP 指示；
- 参数页：选中块的参数滑条（触摸拖动）；
- 固件页：检查更新、配网、OTA 进度；
- 状态栏：Wi-Fi/AP、采样率、CPU、堆。

### 6.4 一个真实的坑：UI 和音频抢内存

最初顺序是"先初始化音频，再初始化 UI"，结果：

```
E lvgl: Not enough memory for LVGL buffer (buf1) allocation!
E wifi: ESP_ERR_NO_MEM
```

原因：音频先分配了 delay/reverb 的大块内存，堆只剩 2KB，LVGL 缓冲分配失败。

解法：**把 `ui_init()` 提到音频初始化之前**，让 LVGL 先拿到内部 RAM，音频再分配。同时在 `FX_DELAY_MAX_MS` 上从 600 降到 400，给 LVGL 腾空间。

> 教训：内存紧张的 MCU 上，初始化顺序就是资源分配策略。

---

## 7. 手机 Web App + AP 配网

### 7.1 配网

- 首次上电进入 SoftAP 模式：SSID `GuitarFX-XXXX`，密码每设备随机、只在 LCD 上显示；
- 手机连上后访问 `http://192.168.4.1`；
- 页面里可填家里 Wi-Fi 的 SSID/密码，设备切 STA 模式；连不上会回落到 AP。

### 7.2 Web 控制台

纯前端单页（HTML + JS，内嵌在固件里），HTTP 明文 + JSON：

| 功能 | 接口 |
|---|---|
| 读/切 4 个预设 | `GET /api/presets`、`POST /api/preset` |
| 7 个效果块开关 | `POST /api/slot` |
| 参数滑条 | `POST /api/param` |
| 主音量/旁路 | `POST /api/master`、`POST /api/bypass` |
| 固件更新 | `POST /ota`（multipart 上传） |
| 恢复出厂音色 | `POST /api/reset` |

优点：不用装 App、不用上架、iOS/Android 通吃。
代价：HTTP 明文，量产要换 HTTPS + 鉴权。

### 7.3 内存不足时的降级

如果启动时堆小于阈值（实测只剩 26KB），Web/OTA 会主动跳过并打日志，保证音频和 UI 优先。这是"功能分级启动"的思路。

---

## 8. OTA：双分区 + 回滚

### 8.1 分区表（32MB Flash）

```
# Name,   Type, SubType, Offset,   Size
nvs,      data, nvs,     0x9000,   0x6000,
otadata,  data, ota,     0xF000,   0x2000,
phy_init, data, phy,     0x11000,  0x1000,
ota_0,    app,  ota_0,   0x20000,  0x200000,   # 2MB
ota_1,    app,  ota_1,   0x220000, 0x200000,   # 2MB
storage,  data, spiffs,  0x420000, 0x800000,   # 8MB，放 IR/网页资源
```

### 8.2 流程

```
手机上传 .bin → HTTP POST /ota
   → esp_ota_begin（写入非运行分区）
   → 分块写 + 校验
   → esp_ota_set_boot_partition（切换）
   → 重启 → 新固件启动
   → 自检通过 → esp_ota_mark_app_valid_cancel_rollback()
   → 自检失败/崩溃 → bootloader 自动回滚旧分区
```

关键点：

- **永远不擦除正在运行的分区**，写坏最坏是"新固件没写成"，旧固件完好；
- `otadata` 记录"该从哪个分区启动、是否待确认"；
- rollback 依赖 bootloader 的 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`；
- 固件版本号与音色预设版本绑定（`kFactoryPresetRevision`），升级后旧 NVS 预设自动迁移。

> 这套思想和 STM32/GD32 的 A/B 双槽 Bootloader 是同一套：准备副本 → 校验 → 原子切换 → 试运行确认 → 失败回滚。区别只是 ESP-IDF 把 bootloader 和分区表都替你写好了。

---

## 9. 构建与烧录

```powershell
# 1) 让 idf.py 能用（Windows PowerShell）
$env:PATH = "C:\Espressif\python_env\idf5.1_py3.11_env\Scripts;" + $env:PATH
. "C:\Espressif\frameworks\esp-idf-v5.1.2\export.ps1"

# 2) 编译
idf.py build

# 3) 烧录（端口按实际改）
idf.py -p COM13 flash

# 4) 看日志
idf.py -p COM13 monitor
```

常见问题：

- `idf.py` 找不到 → PATH 没设对，或没执行 `export.ps1`；
- 烧录报 "Failed to connect" → 按住 BOOT 再点 RST 进下载模式；
- 串口消失 → 换数据线/换 USB 口（很多线只能充电）；
- 开了 PSRAM 但没设 `CONFIG_ESPTOOLPY_OCT_FLASH` → 启动直接失败，别乱开。

---

## 10. 调试实录：这个项目真实踩过的坑

这一章比前面所有章节都值钱，因为全是"文档里不会写"的。

### 10.1 `FX_UI_ONLY=1` 导致完全无声

早期为了先调 UI，把音频编译开关关掉。后来忘了改回来，现象是"屏幕正常、就是没声"。排查半天才发现 I2S 根本没初始化。

> 教训：调试开关要有显眼的日志提示，别让它悄悄留在发布配置里。

### 10.2 内存不足的三连击

1. 600ms 延迟 → LVGL 任务创建失败；
2. 降到 400ms → LVGL 缓冲分配失败（堆只剩 2KB）；
3. UI 先初始化 + 400ms → 两者都成功。

### 10.3 PCM5102A 模块始终不出声（最惨的一役）

已确认的事实：

- 固件在发 440Hz（`tx0` 实测在 ±0.35 满量程摆动）；
- I2S 写不阻塞，`overruns=0`；
- 模块 `VIN=4.9V`、板上 3.3V 输出正常、红灯亮；
- `XSMT=3.3V`（已解除静音）；
- `BCK/LCK/DIN` 蜂鸣全通；
- 排针补焊过。

最后量到 **`LOUT` 对 `AGND` 交流电压 = 0V**。数据手册写明"时钟异常会自动静音"，但万用表量不了 3MHz 的 BCK，没有示波器就无法继续定位。

结论：问题在这块模块本身（板载跳线/芯片/假货），换 UDA1334A 后一次成功。

### 10.4 ADC 输入：从"全是炸声"到"能听"

按时间顺序：

1. **`in=1.000` 满量程** → 偏置没建立（GPIO1 只有 0.07V / 3.0V）；
2. **用了第二块 ESP32 的 3.3V 和 GND** → 两块板地不共，ADC 参考失效；
3. **改用同板 3.3V（UDA1334A 的 `3V0`）** → 偏置正常；
4. **引脚插错** → 以为的 GPIO1 其实是别的脚，ADC 读到悬空值；
5. **ADC 连续模式读到全 0** → 需要先 oneshot 读一次"唤醒" ADC；
6. **TYPE1 被驱动拒绝** → ESP32-S3 只接受 TYPE2，且 DMA 里每样本占 4 字节（2 字节数据 + 2 字节填充）；
7. **增益 3.0 削顶** → 毛刺/炸声，降到 1.0；
8. **1M 高阻偏置底噪大** → 换 10k/10k + 10µF，噪声显著下降。

### 10.5 其他

- 旁路切换爆音 → 15ms crossfade + 延迟补偿；
- 扫参数有阶梯噪声 → 所有连续参数按块/采样平滑；
- 每采样 `sin` 太慢 → 正弦递推；
- EQ 系数每块重算太慢 → 只在参数变化时重算。

---

## 11. 设计取舍复盘

| 设计 | 为什么这么做 | 不这么做会怎样 |
|---|---|---|
| DSP 与 BSP 解耦 | PC 可测、换平台只改 BSP | 算法 bug 和驱动 bug 混在一起 |
| 音频线程零分配/零锁 | 实时性 | 一旦 malloc 阻塞就爆音 |
| 参数 0..1 归一化 | UI/Web/MIDI/预设统一 | 每处都要重复写映射 |
| SmoothedParam 平滑 | 无拉链噪声 | 扫旋钮"咔咔"响 |
| 2x 过采样而非 4x | 1.33ms 预算 | 4x 实测 2.4ms，直接丢块 |
| 正弦递推代替 sin | S3 算力有限 | 每块多 250µs |
| 系数按需重算 | 省 CPU | 静止时也在算 sin/cos |
| 单声道 + 400ms 延迟 | 内部 RAM 只有 200KB | LVGL/Wi-Fi 分配失败 |
| UI 先初始化 | 资源分配策略 | LVGL 缓冲拿不到 |
| 预设序列化而非 memcpy | 跨版本/跨编译器稳定 | 结构体填充变化导致读错 |
| Web 用明文 HTTP | 开发快、无 App | 量产需 HTTPS + 鉴权 |
| 高阻→低阻输入 | 抗工频噪声 | 底噪盖过琴声 |

---

## 12. 简历怎么写（可直接改）

### 12.1 一句话版本

> 基于 ESP32-S3 的实时吉他综合效果器：48kHz/64 帧低延迟音频链路、7 段可编程 DSP 效果链、LVGL 触摸界面、手机 Web 控制台与双分区 OTA。

### 12.2 标准版（3~4 条）

- 设计 7 段串联效果链（噪声门/三段 EQ/2x 过采样失真/合唱/延迟/Freeverb 混响/128-tap 箱体 IR），统一 `Effect` 接口与 0..1 归一化参数，单声道 48kHz、64 帧块、处理耗时 0.46~0.89ms（预算 1.33ms），`overruns=0`。
- 实现无锁实时音频架构：SPSC 队列传递预设、atomic 传参、`SmoothedParam` 平滑、旁路 15ms crossfade 与整链延迟补偿，音频线程零分配零锁。
- 在 200KB 内部 RAM 约束下完成资源规划：单声道化、延迟上限 400ms、UI 优先初始化，解决 LVGL 缓冲/Wi-Fi 分配失败导致的启动崩溃。
- 实现 SoftAP 配网 + 手机 Web 控制台（预设/效果块/参数/OTA/恢复出厂）与双分区 OTA + rollback，固件与音色预设版本联动迁移。

### 12.3 加分项（挑 1~2 条）

- 用"ADC 环回 + 串口峰值观测"定位数字链路问题，把"没声音"拆成固件发波、I2S 传输、DAC 静音脚、模拟输出四段分别验证。
- 针对 ESP32-S3 ADC 连续采样驱动的 TYPE2 布局（4 字节/样本）与 oneshot 唤醒顺序完成适配，并用自适应 DC 跟踪消除偏置漂移。

### 12.4 面试可能追问

1. **为什么块大小是 64？** 64/48k=1.33ms，兼顾延迟与中断开销；再小中断太频繁，再大延迟可闻。
2. **音频线程为什么不能 malloc？** 堆分配可能加锁/遍历，耗时不可预测，超过块预算就丢块爆音。
3. **旁路为什么要延迟补偿？** 各效果器有不同延迟，直接跳过会让整链延迟突变，产生时间跳变。
4. **过采样为什么能减少毛刺？** 非线性产生的高频谐波被推到奈奎斯特以上，再低通降采样就不会混叠回可听频段。
5. **延迟时间为什么要平滑？** 直接改读指针会"咔"一声；平滑读指针产生磁带式变调。
6. **预设为什么不用 memcpy 存？** 结构体对齐/填充随编译器和版本变化，跨版本读会错位。
7. **ADC 输入为什么要偏置？** ADC 只能测正电压，交流信号必须抬到中点。
8. **OTA 怎么保证不变砖？** 写非运行分区 + 校验 + 原子切换 + 试运行确认 + 失败回滚。

---

## 13. 快速命令与 FAQ

```powershell
idf.py build                 # 编译
idf.py -p COM13 flash        # 烧录
idf.py -p COM13 monitor      # 看日志
idf.py menuconfig            # 改配置
```

FAQ：

- **没声音？** 按"固件是否发波 → I2S 是否输出 → DAC 是否静音 → 模拟是否出声"四段查，别一上来就换硬件。
- **有底噪？** 先看输入偏置是否在中点（1.4~1.65V），再看偏置阻抗（1M 太高，用 10k）。
- **声音毛刺/炸？** 看日志 `in=` 是否到 1.000，是就降输入增益。
- **屏幕白屏？** 先确认 LCD 的 VCC/BL/GND 没松，再看日志有没有 `ILI9341 + LVGL UI ready`。
- **串口找不到？** 换数据线、换 USB 口、看设备管理器。
- **想恢复出厂音色？** Web 页面点"恢复出厂"，或长按 BOOT。

---

### 结语

这个项目真正的难点不在"写 7 个效果器"，而在**让它们在 1.33ms 的预算内、200KB 的内存里、稳定地同时跑起来**：实时性靠无锁架构，音质靠 DSP 取舍，稳定性靠资源规划，可维护性靠分层。把这四件事讲清楚，比罗列功能更能体现工程能力。