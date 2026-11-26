# ESP32-S3 网络收音机 · 独立模块

一个**单文件**（`src/web_radio.h`，约 1100 行）的网络收音机模块：HTTP(S) 拉流 → MP3/AAC 解码 → 重采样到 16 kHz 单声道 → ES8311 出声。已在本机 AI-VOX3 小车上跑通 16 轮实机调试，支持连续切台、坏台自动跳过、语音让路、网页/按键/语音三路控制。

拷走 `src/web_radio.h` 就能用，不需要改它的内部逻辑。

---

## 一、包内容

```
radio-standalone/
├── README.md                     ← 本文件：接入指南
├── src/
│   ├── web_radio.h               ← ★ 唯一源码，直接拷进你的工程
│   └── audio_device_es8311.cpp   ← 配套补丁（I2S DMA 480 帧），用 ai_vox 才需要
├── docs/
│   ├── 01-porting-guide.md       ← 移植步骤与验证清单
│   ├── 02-success-factors.md     ← 六个关键设计为什么这么写（含完整 worker 代码）
│   ├── 03-anti-patterns.md       ← 9 条反模式，照着踩必挂
│   ├── 04-hardware-baseline.md   ← S3 N16R8 引脚红线 / PSRAM / 勘误
│   ├── 05-station-sources.md     ← 为什么只有蜻蜓 64k.mp3 能用
│   ├── 06-debug-log.md           ← 16 轮故障复盘（按症状查）
│   ├── 07-full-analysis.md       ← 完整成功原因分析
│   └── 08-api-reference.md       ← 全部公开 API 速查
└── data/
    ├── stations.csv              ← 130 个实测可用电台（名称/ID/直连地址/地区）
    └── playlist.md               ← 同上，Markdown 表格版
```

---

## 二、依赖清单

| 依赖 | 说明 | 没有怎么办 |
| --- | --- | --- |
| **Arduino core** | 用到 `String` / `WiFi.h` / `HTTPClient.h` / `Preferences.h` | 纯 ESP-IDF 工程需引入 arduino-esp32 组件（本模块不是纯 IDF 写法） |
| **esp_audio_codec** | `esp_audio_simple_dec` + `esp_mp3_dec` + `esp_aac_dec`，来自 ai_vox 组件树 | 从 `libraries/ai_vox/src/components/espressif/esp_audio_codec` 整个拷过去，改 3 行 include 路径 |
| **ai_vox::AudioOutputDevice** | 只用到 4 个方法：`OpenOutput` / `CloseOutput` / `Write` / `output_sample_rate` | 见第四节，换成任何满足这 4 个签名的类即可 |

硬件基线：ESP32-S3-WROOM-1 **N16R8**（16 MB Quad Flash + 8 MB Octal PSRAM）。模块会申请 512 KB PSRAM 做环形缓冲，**没有 PSRAM 跑不了**（会退回内部 RAM 并很快 OOM）。

---

## 三、三步接入

### 1. 拷文件

```bash
cp src/web_radio.h  <你的工程>/src/
# 如果用 ai_vox 音频设备，同时用 src/audio_device_es8311.cpp 覆盖同名文件
```

### 2. 三处调用

```cpp
#include "web_radio.h"

void setup() {
  // ... WiFi 先连上（模块不负责配网）
  g_audio_device_es8311 = std::make_shared<ai_vox::AudioDeviceEs8311>(/* 见第五节 */);
  web_radio::Init(g_audio_device_es8311.get());   // ① 初始化（内部建常驻播放任务）
}

void loop() {
  web_radio::Loop();      // ② 必须每次 loop 都调：码率统计 + 状态看护 + 任务兜底重建
  if (按下 A 键) web_radio::Next();
  if (按下 B 键) web_radio::Prev();
  if (双击 A/B) web_radio::Toggle();
  delay(10);
}
```

### 3. 语音/TTS 抢占喇叭时让路

```cpp
web_radio::SetVoiceBusy(true);    // 开始说话/聆听前
// ... 说完
web_radio::SetVoiceBusy(false);   // 说完恢复，电台自动继续
```

`Stop()` 会阻塞等待最多 1500 ms 让 ES8311 关闭——这是为了让 TTS 能拿到喇叭，不要省略。

---

## 四、唯一外部契约（换掉 ai_vox 就改这里）

`web_radio.h` 内部只通过一个指针访问音频输出，要求对方具备：

```cpp
bool OpenOutput(uint32_t sample_rate);        // 打开 16000 Hz 输出
void CloseOutput();                           // 关闭并释放 I2S
size_t Write(const int16_t* pcm, size_t samples);  // 写单声道 16-bit PCM，单位=采样点
uint32_t output_sample_rate();
```

`Write` 的 `samples` 是**采样点数不是字节数**，模块按 480 点（30 ms）一块写入。如果你没有 ai_vox，做法是：

1. 写一个满足上述 4 个方法的类（内部用 `i2s_channel_write`）；
2. 把 `web_radio.h` 第 23 行 `#include "audio_device/audio_device_es8311.h"` 换成你的头文件；
3. 全文替换类型名 `ai_vox::AudioOutputDevice` → 你的类名（共 2 处：`sOutput` 声明、`Init()` 形参）。

⚠️ **别改 `Write` 的调用粒度**：模块已经按 480 点累积再写。如果你在自己的 `Write` 里再拆成小片（< 一个 DMA 描述符），会直接复现「轻微卡顿」——这是第 16 轮踩过的坑，详见 `docs/03-anti-patterns.md` 6.9。

---

## 五、硬件接线（AI-VOX3 + ES8311，本机实测配置）

| 信号 | GPIO | 说明 |
| --- | --- | --- |
| MCLK | 11 | I2S 主时钟 |
| SCLK / BCLK | 10 | 位时钟 |
| LRCK / WS | 8 | 帧时钟 |
| DSDIN | 7 | ESP32 → ES8311（DAC 数据） |
| ASDOUT | 9 | ES8311 → ESP32（ADC 数据，收音机不用） |
| I2C SCL | 12 | 控制总线 |
| I2C SDA | 13 | 控制总线 |
| I2C 地址 | 0x30 | `I2C_NUM_1` |

采样率固定 **16000 Hz 单声道**。改成 44100/48000 需要同步改三处：`kAudioSampleRate`、`DoPlay` 里的目标采样率、`OpenOutput()` 参数——否则声音会变速（这是第 4 轮「老人痴呆/慢放」的成因）。

**引脚红线**：GPIO26~37 禁止使用（26~32 封装内 Flash，33~37 封装内 Octal PSRAM）；0/3/45/46 是 strapping；19/20 是 USB；43/44 是 UART0；39~42 是 JTAG。详见 `docs/04-hardware-baseline.md`。

---

## 六、已验证的实机数据（2026-11-22，COM5 全片烧录）

| 项目 | 结果 |
| --- | --- |
| 长播稳定性 | 20~40 s 连续播放，kbps 122 / 76 / 77 / 151 / 147 |
| 连续快切 | 15 次切台后仍在正常播放，`task create FAILED` = 0 |
| 坏台跳过 | 第 14 台（慢源）1 s 内自动跳到下一台并出声 |
| 播放中停止 | 无残留声音（第 9 轮「按停止又响一声」已修） |
| 音频欠载诊断 | `underrun=0` |
| 崩溃 | `Guru` / `assert` 全 0 |

---

## 七、移植时最容易踩的五个坑

1. **每切一台就 `xTaskCreate`** → 内部 RAM 碎片化，连切 5~8 次后 `xTaskCreate` 永久返回 -1，切台彻底哑掉。必须用**常驻任务 + 任务通知**。
2. **切台前忘清 `sStopReq`** → 新台刚打出 PLAYING 就退出，表现为「kbps 恒 0、没有声音」。
3. **`Stop()` 里 `sGen++` 写在最后** → 出现「按了停止却又响一声」。
4. **多次 malloc/free 解码缓冲** → `[Radio] alloc failed` 连刷。必须在 `Init()` 一次性分配复用。
5. **`Write` 粒度小于 DMA 描述符** → 听感卡顿但 `underrun=0`，非常难查。

全部 9 条见 `docs/03-anti-patterns.md`，每条都有症状 + 根因 + 正确写法。

---

## 八、电台源（重要）

**只有蜻蜓 FM 的 64k MP3 直连稳定可用**：`http://lhttp.qingting.fm/live/<频道ID>/64k.mp3`，返回 200 + `audio/mpeg` + chunked。

- 央广/CRI 官方 `m3u8` 一律不行：那是 10 秒 `.ts` 分片，本解码器只吃连续 MP3/AAC 字节流，没有 HLS 客户端和 TS 解复用。
- HTTPS 源在本板常常不行：mbedTLS 握手需要大块连续内部 RAM，而 LCD SPI DMA + WiFi 已占满（会报 `ERR_SSL_ALLOC_FAILED`）。所以**优先明文 HTTP**。
- 130 个可用电台见 `data/stations.csv`，来源分析见 `docs/05-station-sources.md`。

---

## 九、先读哪份

| 你的目标 | 读这份 |
| --- | --- |
| 5 分钟内跑起来 | 本 README 第三节 |
| 找个 API 怎么调 | `docs/08-api-reference.md` |
| 我要保证不再出 bug | `docs/03-anti-patterns.md`（9 条） |
| 想理解为什么这么设计 | `docs/02-success-factors.md` |
| 已经出问题了，按症状查 | `docs/06-debug-log.md`（16 轮复盘） |
| 换板子 / 换音频芯片 | `docs/04-hardware-baseline.md` + 本 README 第四、五节 |
