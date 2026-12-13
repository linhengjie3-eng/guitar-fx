#pragma once
// ============================================================================
// ESP32-S3 验证板引脚汇总（按你的板子/S3 模块修改！）
//
// 约定：
//   - 音频输入：ESP32-S3 内置 ADC（GPIO1，ADC1_CH0）
//   - 音频输出：I2S DAC（UDA1334A / PCM5102A），只要 BCK/WS/DOUT 三线
//   - 显示：ILI9341（SPI2_HOST），320x240 横屏
//   - 触摸：XPT2046（电阻屏，与 ILI9341 共用 SPI 总线，独立 CS）
//
// 避开的引脚：GPIO0/3/45/46（启动 strapping）、GPIO19/20（USB）、
//             GPIO26~37（多数 S3 模块的 Flash/PSRAM）
// 如果与你的 TFT 一体化开发板引脚冲突，只改这个文件即可。
// ============================================================================
#include "driver/gpio.h"
#include "driver/spi_master.h"

// ---------------- 音频 I2S ----------------
#ifndef FX_I2S_BCLK
#define FX_I2S_BCLK GPIO_NUM_4
#endif
#ifndef FX_I2S_WS
#define FX_I2S_WS GPIO_NUM_5
#endif
#ifndef FX_I2S_DOUT // ESP32-S3 -> PCM5102A DIN
#define FX_I2S_DOUT GPIO_NUM_6
#endif
#ifndef FX_I2S_DIN // PCM1808 DOUT -> ESP32-S3
#define FX_I2S_DIN GPIO_NUM_7
#endif
#ifndef FX_I2S_MCLK // 已不再使用（兼容保留）
#define FX_I2S_MCLK GPIO_NUM_15
#endif
// ---------------- 吉他输入（内置 ADC） ----------------
// 6.35 输入 → 100nF → GPIO1；GPIO1 用两个 1M 分别接 3.3V 和 GND
#ifndef FX_ADC_GPIO
#define FX_ADC_GPIO GPIO_NUM_1
#endif

// ---------------- ILI9341 显示（SPI）----------------
#define FX_LCD_SPI_HOST SPI2_HOST
#define FX_LCD_MOSI GPIO_NUM_11
#define FX_LCD_MISO GPIO_NUM_13
#define FX_LCD_SCLK GPIO_NUM_12
#define FX_LCD_CS GPIO_NUM_10
#define FX_LCD_DC GPIO_NUM_9
#define FX_LCD_RST GPIO_NUM_8
#define FX_LCD_BL GPIO_NUM_14 // 背光，拉高点亮

#define FX_LCD_H_RES 320 // 横屏
#define FX_LCD_V_RES 240
// 60MHz 已稳定；80MHz 偶发花屏，不要再用
#define FX_LCD_SPI_HZ (60 * 1000 * 1000)

// ---------------- XPT2046 触摸（独立 SPI3，不占用 LCD 的 SPI2） ----------------
// 接线：T_CLK->39, T_DIN->40, T_DO->41, T_CS->42, T_IRQ->38（可选）
// 注意：GPIO39~42 是 JTAG 脚，做 SPI 后不能再用外部 JTAG 调试；
//       如果你的板子没有引出 39~42，就改回和 LCD 共用 SPI2：
//       FX_TOUCH_SPI_HOST 改成 FX_LCD_SPI_HOST，SCLK/MOSI/MISO 改成 12/11/13。
// 触摸已实现为手写 XPT2046 驱动（不依赖第三方组件），默认打开。
// 还没接线时也不会乱点：读数接近 0/4095 会被当成“未触摸”忽略。
#ifndef FX_TOUCH_ENABLE
#define FX_TOUCH_ENABLE 1
#endif
#define FX_TOUCH_SPI_HOST SPI3_HOST
#define FX_TOUCH_SCLK GPIO_NUM_39
#define FX_TOUCH_MOSI GPIO_NUM_40
// 模块上的触摸数据输出脚标的是 T_OUT（就是 XPT2046 的 DOUT/T_DO），接 GPIO41。
#define FX_TOUCH_MISO GPIO_NUM_41
#define FX_TOUCH_CS GPIO_NUM_42
#define FX_TOUCH_IRQ GPIO_NUM_38 // 没有 IRQ 时不用接，代码用轮询
#define FX_TOUCH_SPI_HZ (2 * 1000 * 1000)
// 触摸是轮询还是用 PENIRQ（T_IRQ 接好再改 1，可以省 SPI 轮询）
#define FX_TOUCH_USE_IRQ 0

// ---- 触摸标定：接好线后看串口打印的 "touch raw=(x,y)" 再调这 7 个宏 ----
// 坐标轴交叉/方向不对：先改 SWAP_XY，再试 MIRROR_X / MIRROR_Y
// 本模块（KJMRT28028-SPI）实测：屏幕是倒装的，X/Y 原始坐标都与屏幕方向相反，
// 所以不需要交换 XY，而是 X/Y 都镜像（SWAP=0, MIRROR_X=1, MIRROR_Y=1）。
// 边缘点不到/超出：改 RAW_MIN / RAW_MAX（按 raw 打印值留一点余量）
#define FX_TOUCH_SWAP_XY 0
#define FX_TOUCH_MIRROR_X 1
#define FX_TOUCH_MIRROR_Y 1
#define FX_TOUCH_RAW_X_MIN 200
#define FX_TOUCH_RAW_X_MAX 3900
#define FX_TOUCH_RAW_Y_MIN 200
#define FX_TOUCH_RAW_Y_MAX 3900

// ---------------- 其它 ----------------
#define FX_BOOT_BUTTON GPIO_NUM_0 // 短按旁路，长按切预设
