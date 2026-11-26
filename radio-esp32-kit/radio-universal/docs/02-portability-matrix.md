# 平台移植矩阵与参数预算

## 一、能跑 / 不能跑

| 芯片 | 核 | 主频 | 内部 SRAM | PSRAM | WiFi | 能否做收音机 | 推荐 ring |
| --- | --- | --- | --- | --- | --- | --- | --- |
| ESP32（经典） | 2 × LX6 | 240 MHz | 520 KB | 选配 4 MB（WROVER） | 有 | ✅ 可以 | 48 KB；有 PSRAM 时 512 KB |
| ESP32-S2 | 1 × LX7 | 240 MHz | 320 KB | 少见 | 有 | ✅ 可以（无蓝牙） | 48 KB |
| ESP32-S3 | 2 × LX7 | 240 MHz | 512 KB | 选配 8 MB | 有 | ✅ 最佳（本包实测平台） | 512 KB（有 PSRAM） |
| ESP32-C3 | 1 × RV32 | 160 MHz | 400 KB | 无 | 有 | ⚠️ 可以，但缓冲要给小、CPU 余量小 | 32~48 KB |
| ESP32-C6 | 1 × RV32 | 160 MHz | 512 KB | 无 | WiFi 6 | ⚠️ 同上 | 48 KB |
| ESP32-H2 | 1 × RV32 | 96 MHz | 320 KB | 无 | **无 WiFi** | ❌ 不能 | — |

> 数据以 Espressif 数据手册为准；PSRAM 有无请用 `heap_caps_get_total_size(MALLOC_CAP_SPIRAM)` 实测，别信板子型号。

---

## 二、编译期开关（`radio_config.h`）

| 宏 | 默认 | 什么时候改 |
| --- | --- | --- |
| `RADIO_OUT_RATE` | 16000 | 输出硬件要求别的采样率。**MAX98357A / PCM5102 建议 44100**（省掉重采样） |
| `RADIO_RING_KB` | 0（自动） | 想手动钉死缓冲大小时填，如 `48` |
| `RADIO_PRIME_KB` | 0（自动） | 手工调预缓冲 |
| `RADIO_STACK_PLAY` | 12288 | C3/S2 内存紧张可降到 10240，**不要低于 8192** |
| `RADIO_PRIO_PLAY` | 6 | 一般不用改。低于 4 会卡，高于 10 可能饿死 UI |
| `RADIO_I2S_BCLK/WS/DOUT/MCLK` | 26/25/22/-1 | **必改**：按你的板子接线填 |
| `RADIO_MULTICORE` | 自动探测 | 想在双核板上验证单核路径时手动设 0 |

自动选择逻辑（无需干预）：

| 条件 | ring | 预缓冲 | 标签 |
| --- | --- | --- | --- |
| PSRAM ≥ 2 MB | 512 KB | 20 KB | `psram-512k` |
| 无 PSRAM | 48 KB | 20 KB（或 ring 的 45%） | `internal-48k` |
| 分配失败 | 降到 32 KB | 同步压低 | 日志会打印 fallback |

---

## 三、无 PSRAM 时的内存账本（以 ESP32-C3 为例）

| 项目 | 大小 | 放哪 | 说明 |
| --- | --- | --- | --- |
| 网络环形缓冲 | 48 KB | 内部 | 64 kbps ≈ 6 秒 |
| 解码输入 | 4 KB | 内部 | 一帧 MP3 远小于此 |
| 解码输出 | 16 KB | 内部 | 覆盖 AAC 2048 帧 |
| PCM 输出 | 8 KB | 内部 | **必须内部**，I2S 实时路径 |
| 重采样系数量表 | 32 KB | 内部 | 仅当源率 ≠ 输出率时分配 |
| 播放任务栈 | 12 KB | 内部 | 可降到 10 KB |
| **合计** | **≈ 88~120 KB** | | |

C3 有 400 KB SRAM，WiFi 协议栈占掉约 100 KB，剩余 heap 通常 250 KB 以上 —— 上表放得下，但要留意：

- **开 BLE 后余量会很紧**（BLE 控制器 +60~80 KB）。收音机场景一般不需要 BLE，建议关。
- 同时开 HTTPS/WSS（mbedTLS 握手要 20~30 KB 连续块）会明显吃紧。**收音机走明文 HTTP 更稳**，也更快。
- 播放中不要跑 OTA 下载，两者抢内存抢网络。

---

## 四、CPU 预算

| 场景 | 参考占用（240 MHz 双核） | C3（160 MHz 单核）估算 |
| --- | --- | --- |
| MP3 44.1k 解码 + 并声道 | 8~12% | 18~25% |
| 重采样 44.1k → 16k（32 抽头） | 6~10% | 15~20% |
| 网络收包 + chunked/ICY 解析 | 3~5% | 6~10% |
| I2S 写入（30 ms 块） | <1% | 1~2% |
| **合计** | **约 20~28%** | **约 40~55%** |

C3 上仍能跑，但没有太多余量做 LVGL 全屏刷新。**在 C3 上建议：输出率与源一致（跳过重采样），UI 少刷新。**

---

## 五、I2S 引脚与输出设备

本包自带 `radio_sink::I2sSink`，用 ESP-IDF v5 统一 `i2s_std` 驱动，**ESP32 全系通用**。

默认引脚（通用 ESP32 + MAX98357A 接法，**必须按你的板子改**）：

| 信号 | 默认 GPIO | 说明 |
| --- | --- | --- |
| BCLK | 26 | 位时钟 |
| WS / LRCK | 25 | 帧时钟 |
| DOUT | 22 | 数据（ESP32 → DAC） |
| MCLK | -1 | 多数 I2S DAC 不需要 |

三点注意：

1. **输出固定 STEREO**（mono 采样复制到 L/R）。经典 ESP32 对单声道 slot 支持不完整，双写是全系最稳的做法，16 kHz 下只多 32 KB/s 带宽。
2. 如果用 ES8311 这类带 I2C 控制的 codec，本包不负责 codec 初始化 —— 用你原来的 codec 初始化代码，然后通过 `ObjectSink` 挂上来。
3. GPIO 红线（ESP32-S3 尤其严格）：26~37 在 S3 上是内置 Flash/PSRAM，绝对不能当 IO；0/3/45/46 是 strapping；19/20 是 USB。ESP32 经典的限制不同（6~11 接内置 flash），按芯片手册核对。

---

## 六、接入两种输出设备的写法

### A. 直接用自带 I2S 输出（最省事）

```cpp
#include "radio_sink.h"
static radio_sink::I2sSink g_sink;

void setup() {
  WiFi.begin(SSID, PASS);
  while (WiFi.status() != WL_CONNECTED) delay(200);
  WiFi.setSleep(false);            // ★ 见卡顿手册第 1 条

  web_radio::Init(&g_sink);        // 内部会 OpenOutput(RADIO_OUT_RATE)
}

void loop() {
  web_radio::Loop();
  delay(10);
}
```

### B. 复用已有 codec 对象（ES8311 等）

只要你的设备有 `OpenOutput/CloseOutput/Write/output_sample_rate` 四个方法：

```cpp
#include "radio_sink.h"
static radio_sink::ObjectSink<MyCodec> g_sink(&my_codec);   // 传你已初始化好的对象
web_radio::Init(&g_sink);
```

`Write` 的 `samples` 是**采样点数**（不是字节数），且已经按 30 ms 成块 —— 不要在 `Write` 里再切小。

---

## 七、移植自检清单

- [ ] `platform=... cores=N tier=...` 打印正常，`cores` 和芯片一致
- [ ] `tier=internal-48k`（无 PSRAM）或 `psram-512k`（有 PSRAM）
- [ ] `free heap` 稳定 > 40 KB
- [ ] `worker ready (persistent, stack once)` 出现，且**只出现一次**
- [ ] `WiFi.setSleep(false)` 已调用
- [ ] I2S 引脚与板子一致，能听到声音
- [ ] 连切 15 次电台不出错、`task create FAILED` = 0
- [ ] 长播 10 分钟 `underrun` 增长 < 10
- [ ] 单核芯片（C3/S2）上确认 `RADIO_CORE_PLAY = 0`
