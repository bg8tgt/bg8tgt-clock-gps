#pragma once
// ============================================================================
// radio_config.h — 收音机平台配置层（通用 ESP32 系列）
// ----------------------------------------------------------------------------
// 目的：把「平台相关」全部收敛到这一个文件。web_radio.h 不再出现硬编码的
//       芯片核数、PSRAM、缓冲大小、采样率。
//
// 支持：ESP32（双核）/ ESP32-S3（双核）/ ESP32-S2（单核）/ ESP32-C3（单核）
//       / ESP32-C6（单核+LP）/ ESP32-S2 —— 有无 PSRAM 均可。
//
// ★ 为什么必须做这层：
//   1) 单核芯片（C3/S2）调 xTaskCreatePinnedToCore(coreID=1) 会直接失败
//      → 播放任务建不起来 → 一点声音都没有。必须按 portNUM_PROCESSORS 判。
//   2) 无 PSRAM 的 ESP32 只有约 300 KB 内部 heap（WiFi 起来后剩 ~100 KB），
//      照搬 S3 的 512 KB ring 必然 malloc 失败 → 环形缓冲空指针 → 崩溃/无声。
//   3) I2S DMA 描述符时长决定「多久不喂数据就断音」，跟着采样率变，
//      不能写死 480 帧（那只在 16 kHz 下等于 30 ms）。
// ============================================================================

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// ============================================================================
// 一、平台探测（不需要改）
// ============================================================================

// 核数：ESP32/S3 是 2，S2/C3/C6 是 1。FreeRTOS 的 portNUM_PROCESSORS 是权威值。
// 允许外部用 -DRADIO_MULTICORE=0/1 强制覆盖（便于在双核板上验证单核路径）。
#ifndef RADIO_MULTICORE
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS > 1)
#define RADIO_MULTICORE 1
#else
#define RADIO_MULTICORE 0
#endif
#endif

// 播放任务绑核：
//   双核 → 优先绑到核 1（核 0 留给 WiFi/lwIP/Arduino loop，避免互相抢占）
//   单核 → 只能 0（绑核 1 会直接创建失败，这是移植到 C3/S2 最常见的「完全无声」原因）
#if RADIO_MULTICORE
#ifndef RADIO_CORE_PLAY
#define RADIO_CORE_PLAY 1
#endif
#ifndef RADIO_CORE_SCAN
#define RADIO_CORE_SCAN 0
#endif
#else
#ifndef RADIO_CORE_PLAY
#define RADIO_CORE_PLAY 0
#endif
#ifndef RADIO_CORE_SCAN
#define RADIO_CORE_SCAN 0
#endif
#endif

// ============================================================================
// 二、可覆盖参数（按你的板子改这里，不要改 web_radio.h）
// ============================================================================

// ---- 输出采样率 ----
// 必须和你音频输出硬件一致：
//   ES8311 / 多数 I2S codec 走 16 kHz 最省 CPU
//   MAX98357A / PCM5102 建议 44100（可跳过重采样，CPU 直降一半）
#ifndef RADIO_OUT_RATE
#define RADIO_OUT_RATE 16000
#endif

// ---- 播放任务 ----
#ifndef RADIO_STACK_PLAY
#define RADIO_STACK_PLAY 12288       // 栈里有 1KB 网络块 + 解码器状态，别低于 8192
#endif
#ifndef RADIO_PRIO_PLAY
#define RADIO_PRIO_PLAY 6            // ★ 必须高于 Arduino loopTask(1) 与 app_main；
                                     //   必须低于 WiFi(23)。设成 1 是最常见的卡顿原因。
#endif

// ---- 扫描任务 ----
#ifndef RADIO_STACK_SCAN
#define RADIO_STACK_SCAN 6144
#endif
#ifndef RADIO_PRIO_SCAN
#define RADIO_PRIO_SCAN 1
#endif

// ---- 环形缓冲（网络字节环），单位 KB；0 = 运行时按内存自动挑 ----
#ifndef RADIO_RING_KB
#define RADIO_RING_KB 0
#endif

// ---- 预缓冲（攒够多少字节才开声），单位 KB；0 = 自动（约 2.5 秒目标码率） ----
#ifndef RADIO_PRIME_KB
#define RADIO_PRIME_KB 0
#endif

// ---- I2S 引脚（★ 必须按你的板子改；这里给的是通用 ESP32 + MAX98357A 常见接法） ----
#ifndef RADIO_I2S_BCLK
#define RADIO_I2S_BCLK 26
#endif
#ifndef RADIO_I2S_WS
#define RADIO_I2S_WS 25
#endif
#ifndef RADIO_I2S_DOUT
#define RADIO_I2S_DOUT 22
#endif
#ifndef RADIO_I2S_MCLK
#define RADIO_I2S_MCLK (-1)          // 多数 I2S DAC 不需要 MCLK，填 -1
#endif

namespace radio_cfg {

// ============================================================================
// 三、运行时内存规划
// ============================================================================

struct Plan {
  size_t     ring;        // 网络环形缓冲字节
  size_t     prime;       // 预缓冲字节
  size_t     dec_in;      // 解码输入块
  size_t     dec_out;     // 解码输出块（一帧最大压缩/解压量）
  size_t     pcm_out;     // 重采样输出缓冲（内部 RAM）
  const char* tier;       // 诊断标签
};

// 单帧 I2S 输出块 = 30 ms。必须是**编译期常量**（web_radio 用它做栈上数组维度），
// 所以给宏而不是纯函数。30 ms 的理由：4 个 DMA 描述符 × 30 ms = 120 ms 硬件缓冲，
// 足以吸收通用 ESP32 上 WiFi 抢占造成的 30~100 ms 抖动。改采样率时自动跟着变。
#define RADIO_OUT_CHUNK (((RADIO_OUT_RATE) * 30) / 1000)

inline int OutChunk() {
  int n = RADIO_OUT_CHUNK;
  if (n < 128) n = 128;
  return n;
}

// 描述符帧数：直接对齐 OutChunk，保证「一次写入 = 一个描述符」
inline int DmaFrameNum() { return OutChunk(); }

inline size_t PsramBytes() {
  return heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
}

// ★ 核心决策：有没有 PSRAM，决定能不能用大 ring。
//   512 KB 只适合有 PSRAM 的板子（S3 N16R8 / ESP32-WROVER）。
//   无 PSRAM 的 ESP32 只能 48 KB —— 这不是保守，是算出来的：
//     64 kbps ≈ 8 KB/s，48 KB ≈ 6 秒缓冲，足够吸收 WiFi 抖动；
//     再大就会把 WiFi/mbedTLS 要用的内部 RAM 抢光，反而更容易断流。
inline Plan MakePlan() {
  Plan p{};
  const size_t psram = PsramBytes();
  const bool   has_psram = psram >= (2u * 1024 * 1024);

  if (RADIO_RING_KB > 0) {
    p.ring = (size_t)RADIO_RING_KB * 1024;
    p.tier = "manual";
  } else if (has_psram) {
    p.ring = 512 * 1024;
    p.tier = "psram-512k";
  } else {
    p.ring = 48 * 1024;
    p.tier = "internal-48k";
  }

  if (RADIO_PRIME_KB > 0) {
    p.prime = (size_t)RADIO_PRIME_KB * 1024;
  } else {
    // 约 2.5 秒 @ 64 kbps = 20 KB；但不得超过 ring 的 45%（否则永远攒不满）
    size_t want = 20 * 1024;
    size_t cap  = (p.ring * 45) / 100;
    p.prime = (want < cap) ? want : cap;
    if (p.prime < 4 * 1024) p.prime = 4 * 1024;
  }

  // 解码缓冲：输入 4 KB（一帧 MP3 远小于此），输出 16 KB（1152 帧 × 2 声道 × 2 字节 = 4.6 KB，
  // 留 3 倍余量给 AAC 的 2048 帧帧长）。无 PSRAM 时这些也放内部，合计 20 KB 可接受。
  p.dec_in  = 4096;
  p.dec_out = 16384;

  // PCM 输出缓冲：OutChunk 个 int16 的两倍余量（重采样会略多产）
  p.pcm_out = (size_t)OutChunk() * 2 * sizeof(int16_t);
  if (p.pcm_out < 4096) p.pcm_out = 4096;

  return p;
}

// 平台描述（打到串口，方便确认跑的是哪套参数）
inline const char* PlatformName() {
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  return "ESP32-S3";
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
  return "ESP32-S2";
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
  return "ESP32-C3";
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
  return "ESP32-C6";
#elif defined(CONFIG_IDF_TARGET_ESP32)
  return "ESP32";
#else
  return "ESP32-unknown";
#endif
}

}  // namespace radio_cfg
