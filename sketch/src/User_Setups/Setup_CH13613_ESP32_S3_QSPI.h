#pragma once
// ============================================================================
// 【工程级遮蔽文件 — 请先读这段】
// TFT_eSPI 的 User_Setup_Select.h 里启用的是 <User_Setups/Setup_CH13613_ESP32_S3_QSPI.h>
// （一块 480x480 QSPI 的 AMOLED 板），与本机 ST7789 无关，却把全部字体、
// FreeFonts、平滑字体都编进了固件。本工程不想改库源码（会被 npm 覆盖），
// 于是用"同名文件 + include 路径顺序"遮蔽它：
//   编译命令里 -I<project>/sketch/src 排在 -I<lib>/TFT_eSPI 之前，
//   因此 <User_Setups/Setup_CH13613_...h> 解析到本文件而不是库内文件。
//
// 内容 = 原 build_opt.h 的驱动/引脚（保持完全一致）+ 精简字体：
//   保留 font 1/2/4（GLCD、16px、26px，全部有使用）
//   去掉 font 6/7/8（48/48/75px 大数字，未使用 ≈8.4KB Flash）
//   去掉 LOAD_GFXFF（FreeFonts，未使用）
//   去掉 SMOOTH_FONT（平滑字体 + 文件加载路径，未使用）
// 若将来更换屏幕/板卡：直接改本文件，或删除本文件回退到 build_opt.h 方案。
// ============================================================================
#define USER_SETUP_INFO "Aily BG8TGT ST7789 240x320 HSPI (trimmed fonts)"

#define ST7789_DRIVER
#define TFT_WIDTH  240
#define TFT_HEIGHT 320

#define TFT_MISO 12
#define TFT_MOSI 13
#define TFT_SCLK 14
#define TFT_CS   15
#define TFT_DC   2
#define TFT_RST  -1
// ★ v1.7.24 复核修正：背光 GPIO21 已由 main.cpp 的 LEDC PWM 独立驱动
//   （支持休眠降亮度 ledcWrite(21,12)）。TFT_BL 必须保持 -1，
//   否则 TFT_eSPI 与 LEDC 双控制同一脚会打架。不要改成 21！
#define TFT_BL   -1
#define TFT_BACKLIGHT_ON HIGH

// ★ v1.7.24 新规格：手册明确 ST7789 需 BGR 色序初始化（红蓝反则查此处）。
#define TFT_RGB_ORDER TFT_BGR
#define USE_HSPI_PORT

#define SPI_FREQUENCY        80000000
#define SPI_READ_FREQUENCY   20000000
#define SPI_TOUCH_FREQUENCY   2500000

#define LOAD_GLCD
#define LOAD_FONT2
#define LOAD_FONT4
// #define LOAD_FONT6
// #define LOAD_FONT7
// #define LOAD_FONT8
// #define LOAD_GFXFF
// #define SMOOTH_FONT

#define AILY_TFT_SETUP_ACTIVE 1

