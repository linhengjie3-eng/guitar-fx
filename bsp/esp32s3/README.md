# ESP32-S3 验证板工程（ESP-IDF 5.x）

这是 `guitar-fx` 的 ESP32-S3 硬件工程骨架：**单声道 DSP 引擎（`FX_MONO=1`）+ PCM1808/PCM5102A 音频 + ILI9341/LVGL 触摸 UI**。

> 目标：在 S3 上尽量多跑效果，验证延迟/CPU/音质；产品级平台仍建议 Daisy Seed / STM32H7。

**UI 预览**（由 `ui_mockup.py` 按 `ui.cpp` 配色/布局绘制，非 LVGL 截图）：`ui_mockup.png` —— 深色哑光踏板风格 + 橙色强调，不使用 LVGL 默认蓝色主题。

## 1. 你现有的 + 需要买的

| 器件 | 状态 | 说明 |
|---|---|---|
| ESP32-S3 系统板 | ✅ 已有 | 普通 DevKitC-1 或 S3 模块均可 |
| ILI9341 TFT（带触摸） | ✅ 已有 | 默认按 320×240 横屏、XPT2046 触摸写 |
| PCM1808 模块 | 🛒 需买（约 10~20 元） | 立体声 ADC，I2S 从模式，**需要 256fs MCLK** |
| PCM5102A 模块 | 🛒 需买（约 10~15 元） | 立体声 DAC，三线 I2S（内部 PLL，可不接 MCLK） |
| OPA1642 / TL072 运放 | 🛒 需买（几元） | 吉他 1MΩ 输入缓冲 + 增益 |
| 1MΩ/10k 电阻、22nF/100nF 电容 | 🛒 需买 | 输入缓冲、去耦 |
| 6.35mm 输入/输出插座、洞洞板或转接板 | 🛒 需买 | 吉他/音箱接线 |

淘宝搜索关键词：`PCM1808 模块`、`PCM5102A 模块`、`OPA1642`、`6.35 插座 音频`。

> 如果你不想自己搭模拟前级，也可以先买一块“吉他输入缓冲板/前级模块”，只要输出是线路电平、能交流耦合进 PCM1808 即可。

## 2. 接线（默认引脚，集中在 `main/bsp_pins.h`）

### 音频（I2S 全双工）

| 信号 | ESP32-S3 | PCM1808 | PCM5102A |
|---|---|---|---|
| MCLK/SCKI | GPIO15 | MCLK/SCKI | （可不接） |
| BCLK | GPIO4 | BCK | BCK |
| LRCK/WS | GPIO5 | LRCK | LRCK |
| ESP DOUT | GPIO6 | — | DIN |
| ESP DIN | GPIO7 | DOUT | — |
| 电源 | 3.3V/5V/GND | 5V（模拟） | 3.3V/5V（看模块） |

PCM1808 模块跳线：**从模式 + I2S + 24bit**（`MD0/MD1`、`FMT` 按丝印确认）。
PCM5102A：`FMT=I2S`，`XSMT` 拉高解除静音（模块通常已处理）。

### ILI9341 显示（SPI2_HOST）

| 信号 | ESP32-S3 | ILI9341 |
|---|---|---|
| MOSI | GPIO11 | SDI/MOSI |
| MISO | GPIO13 | SDO/MISO（可不接，读屏才需要） |
| SCLK | GPIO12 | SCK |
| CS | GPIO10 | CS |
| DC | GPIO9 | DC/RS |
| RST | GPIO8 | RESET |
| BL | GPIO14 | LED/背光（高电平点亮） |
| 电源 | 3.3V/GND | VCC/GND |

### XPT2046 触摸（与屏共用 SPI 总线）

| 信号 | ESP32-S3 | XPT2046 |
|---|---|---|
| CS | GPIO16 | T_CS |
| IRQ | GPIO17 | T_IRQ（没有就设 `GPIO_NUM_NC`，用轮询） |
| 其余 | 共用 MOSI/MISO/SCLK | — |
| 电源 | 3.3V/GND | VCC/GND |

> 不同厂家模块的触摸/显示引脚顺序可能不同，**以丝印为准**；如果与你的 S3 板冲突，只改 `main/bsp_pins.h`。

## 3. 构建

```bash
cd bsp/esp32s3
idf.py set-target esp32s3
idf.py menuconfig
```

menuconfig 里确认：

- `Component config → LVGL → Color depth` = 16
- `Component config → LVGL → Font usage → Montserrat` 打开 14/20/28（`sdkconfig.defaults` 已默认打开）
- 如果 S3 模块带 PSRAM：`Component config → ESP PSRAM` 打开并选对模式（Octal/Quad）

然后：

```bash
idf.py build flash monitor
```

`main/idf_component.yml` 会自动拉取：LVGL、esp_lvgl_port、esp_lcd_ili9341、esp_lcd_touch_xpt2046。

### 3.1 安装 ESP-IDF（Windows，第一次才需要）

- 最省事：安装 **Espressif-IDE** 或 **VS Code 的 ESP-IDF 插件**（它自带 IDF 5.x、工具链和 Python）。
- 安装完后用开始菜单里的 **“ESP-IDF PowerShell” / “ESP-IDF Command Prompt”** 执行 `idf.py`（普通 cmd/PowerShell 里没有这个命令），或者先运行安装目录下的 `export.bat`。
- 验证：`idf.py --version` 能打印版本即可。

### 3.2 烧录到 ESP32-S3

1. **接线**：用 USB 线接 S3 板子的 **UART/COM 口**（多数 DevKitC 有两个 Type-C：一个是 UART，一个是原生 USB；用 UART 口最稳）。
2. **找 COM 口**：Windows 设备管理器 → 端口（COM 和 LPT）→ 看到 `Silicon Labs CP210x (COMx)` 或 `CH340 (COMx)`。
   - 没有端口：换一根**能传数据**的 USB 线；装 CP210x/CH340 驱动；换 USB 口。
3. 编译 + 烧录 + 看日志：

```bash
cd bsp/esp32s3
idf.py set-target esp32s3
idf.py -p COM5 build flash monitor     REM COM5 换成你的端口
```

4. 第一次如果卡在 `Connecting...`：**按住 BOOT 键 → 点按 RST → 松开 BOOT**，进入下载模式再重试。
   也可以加波特率：`idf.py -p COM5 -b 460800 flash`。
5. 运行成功会看到类似日志：

```
I (xxx) guitar_fx: boot: ESP32-S3 guitar fx, mono=1
I (xxx) fx_i2s: I2S full-duplex ready: 48000 Hz, MCLK=256xfs, block=64 frames
I (xxx) fx_ui: ILI9341 + LVGL UI ready (320x240)
```

6. **退出监视器：`Ctrl + ]`**。
   之后只烧固件：`idf.py -p COM5 flash`；只看日志：`idf.py -p COM5 monitor`；擦除全部：`idf.py -p COM5 erase-flash`。

> 没有音频模块时也可以先烧：屏幕/触摸/UI 和串口都能工作，`audio_i2s_init` 会打印错误但不影响系统继续运行
>（音频任务会因读不到数据而空转，overrun 计数会涨）。等 PCM1808/PCM5102A 到了接上再试听。

### 3.3 第一次 build 常见报错

| 报错 | 处理 |
|---|---|
| `Unknown component 'esp_lcd_touch_xpt2046'` | 检查网络（组件管理器要从 components.espressif.com 拉包）；或用 `idf.py add-dependency` |
| `no member named 'task_core'` / `'rgb_ele_order'` / `'color_space'` | 组件/IDF 版本字段名不同，按报错改 `ui.cpp` 对应字段 |
| 找不到 `esp_lcd_ili9341.h` | 删除 `managed_components/` 后重新 `idf.py reconfigure` |
| 编译通过但屏幕不亮 | 检查背光 GPIO14、3.3V 供电、排线方向 |
| 颜色反了/红蓝反了 | 改 `esp_lcd_panel_invert_color` 参数 / `LCD_RGB_ELEMENT_ORDER_*` |
| 画面镜像/旋转不对 | 改 `esp_lcd_panel_swap_xy` / `esp_lcd_panel_mirror` 参数 |
| 触摸无效/坐标乱 | 确认触摸是 XPT2046；改 `tpCfg.flags` 和 `x_max/y_max` |

## 4. 试听流程（接上音频模块后）

1. **不接吉他，先接测试信号**：手机/电脑耳机口输出 1kHz 正弦（音量 30%），经输入缓冲进 PCM1808，PCM5102A 输出接**有源音箱/声卡/吉他音箱的 line in**。
   - PCM5102A 是线路输出，**不要直接怼无源耳机/大功率喇叭**；接有源音箱或声卡最安全。
2. **先听干声**：触摸屏幕上的 `BYPASS` 让状态变成 `BYPASS`（旁路），确认听到干净正弦/吉他声；有杂音先查电源/地/接线。
3. **标定电平**：调输入缓冲增益，让强力和弦不削顶（屏幕/串口 `overruns` 不涨，波形不破）。
4. **接吉他**：吉他 → 1MΩ 输入缓冲 → PCM1808；PCM5102A → 音箱/声卡。
5. **逐个开效果**：触摸 `▶` 切预设（S3 Rock / S3 Clean），看屏幕 CPU 条；超过 60% 就把 Cab/Reverb 等关掉或减配。
6. **测延迟**：DAC 输出用线接回 ADC 输入，用电脑发一个脉冲录音，测量回环延迟（目标 <5ms）。
7. **试听参考**：没有硬件时用 PC 端 `out\render_wav.exe 录音.wav 输出.wav crunch` 先听效果（见工程根目录 README）。

## 5. 上电后应该看到什么

1. 屏幕：深色哑光面板 + 橙色强调的 UI（不是 LVGL 默认蓝）：
   - 顶部：`● GUITAR FX` + 右侧 `ACTIVE/BYPASS` 状态药丸
   - 预设卡：预设名、`P1/2`、7 个效果链指示灯（GTE/EQ/DRV/CHR/DLY/RVB/CAB）
   - CPU 卡：负载条（绿/黄/红）+ 百分比 + HEAP/OVR
   - 底部：MASTER 滑条、`◀`、`BYPASS`、`▶`
2. 串口：每 2 秒打印 `cpu=x.x% block=us heap=KB overruns=`
3. 触摸按钮可切预设/旁路；BOOT 键：短按旁路，长按切下一个预设。

## 6. 第一次调试顺序（很重要）

1. **先只验证 I2S**：把 `s_engine` 设为全旁路（或临时在 `audio_task` 里直接把 `in[]` 复制到 `out[]`），耳机/音箱应听到干净吉他声。
2. **标定电平**：手机/声卡输出 1kHz 正弦（约 0.5Vrms）→ 输入缓冲 → 示波器看 PCM1808 输入不削顶；屏幕代码先不动。
3. **测延迟**：DAC 输出用线接回 ADC 输入，发脉冲，看回环延迟（目标 <5ms）。
4. **逐个开效果**：观察屏幕 CPU 条和串口 overrun；>60% 就关掉/减配。
5. **再调 UI 触摸**：坐标不对改 `ui.cpp` 里 `tpCfg.flags`（swap_xy/mirror_x/mirror_y）和 `x_max/y_max`。

## 7. 性能预期（务必实测）

单声道 + 延迟 600ms + IR 128 抽头（工程默认就是这么编的）：

| 组合 | 预估 |
|---|---|
| EQ + Drive + Delay | 大概率实时 |
| 加上 Reverb | 临界，看 Reverb 参数 |
| 全部 7 个效果 | 可能超 100%，需要减效果/降采样率/降 IR |
| 立体声（`FX_MONO=0`） | CPU/内存翻倍，不建议 S3 用 |

优化顺序：关 Cab（或 IR 再降到 64）→ 降 Reverb mix/用简化混响 → 延迟降 400ms → 采样率降 32kHz → 换 Daisy Seed。

## 8. 已知注意事项

- 本工程按 **ESP-IDF 5.2+ / LVGL 9 / esp_lvgl_port v2 / esp_lcd_ili9341 / esp_lcd_touch_xpt2046** 编写，组件版本不同可能出现字段名差异（例如 `rgb_ele_order` vs `color_space`、`lvgl_port_display_cfg_t` 的 rotation/flags 字段），按实际头文件微调即可。
- 屏幕颜色反了：改 `esp_lcd_panel_invert_color` 的参数；红蓝反了：改 `LCD_RGB_ELEMENT_ORDER_BGR` → `RGB`；镜像/方向不对：改 `esp_lcd_panel_mirror/swap_xy`。
- 触摸若为 GT911/FT6236 等 I2C 芯片，把 `idf_component.yml` 的 xpt2046 换成对应组件，并改 `init_touch()`。
- 音频与 WiFi/BT 抢占会爆音：做音频时关掉无线，或至少把音频任务固定在 core 1 最高优先级。
- PCM1808 输入是线路电平：**没有 1MΩ 缓冲前级直接接吉他会声音小/发闷**，别跳过模拟前级。
- UI 的英文标签是为了避免 Chinese 字体（Montserrat 无中文）。要中文 UI 需用 LVGL 字体转换工具生成中文字库并替换 `ui.cpp` 里的字体宏。

## 9. 文件说明

```
bsp/esp32s3/
├─ CMakeLists.txt                 # ESP-IDF 工程入口
├─ sdkconfig.defaults             # CPU 240MHz、LVGL 16bit、字体
├─ components/guitar_fx/          # 把 ../../../src 编成 IDF 组件（FX_MONO=1 等）
├─ README.md
└─ main/
   ├─ app_main.cpp                # 音频任务/控制任务/监控任务
   ├─ audio_i2s.cpp/.h            # I2S 全双工驱动
   ├─ bsp_pins.h                  # 所有引脚定义（改这里适配你的板子）
   ├─ fx_presets.h                # S3 精简预设
   ├─ ui.cpp/.h                   # ILI9341 + LVGL 深色 UI
   ├─ idf_component.yml           # LVGL/esp_lcd 依赖
   └─ CMakeLists.txt
```
