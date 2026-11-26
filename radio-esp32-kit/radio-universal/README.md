# 通用 ESP32 网络收音机（跨平台版）

从 ESP32-S3 小车工程里抽出来的收音机模块，**已解除 S3 专属依赖**，可在 ESP32 / S2 / S3 / C3 / C6 上编译运行；有没有 PSRAM 都能跑。附一份卡顿修复手册，专门解决「换个板子就卡」的问题。

---

## 一、相对 S3 专用版，改了 5 处

这 5 处就是「换芯片就坏」的真正原因，也是本包存在的意义：

| # | S3 专用写法 | 通用写法 | 不改的后果 |
| --- | --- | --- | --- |
| 1 | `xTaskCreatePinnedToCore(..., 1)` 写死核 1 | 按 `portNUM_PROCESSORS` 判断 | C3/S2 单核上**任务创建失败 → 完全无声** |
| 2 | ring 固定 512 KB | 有 PSRAM 512 KB / 无 PSRAM 48 KB | 无 PSRAM 板子**分配失败 → 空指针崩溃** |
| 3 | 预缓冲固定 24 KB | 按 ring 的 45% 封顶，自适应 | 小 ring 上**永远攒不满 → 一直「连接中」** |
| 4 | 采样率硬编码 16000（5 处） | `RADIO_OUT_RATE` 一处改全改 | 换 44.1k 输出时**变速/发闷** |
| 5 | 输出绑死 `ai_vox::AudioOutputDevice` | `RadioSink` 抽象 + 自带 `I2sSink` | 没装 ai_vox 的工程**根本编译不过** |

另外补了 3 个健壮性修复：

- 缓冲每一层都判空，失败时**拒绝播放并打印原因**，而不是拿空指针往下跑
- `OpenOutput()` 检查返回值（原来失败也标记已开 → 永久无声）
- `esp_audio_codec` 用 `__has_include` 自适应三条常见路径，移植不用改 include

---

## 二、包内容

```
radio-universal/
├── README.md                      ← 本文件
├── src/
│   ├── web_radio.h                ← 主模块（单文件，逻辑与原版一致）
│   ├── radio_config.h             ← ★ 平台配置层：核数/PSRAM/采样率/缓冲/引脚
│   └── radio_sink.h               ← ★ 输出抽象 + 通用 I2S 实现（全系可用）
├── docs/
│   ├── 01-stutter-playbook.md     ← ★ 卡顿修复手册：12 条症状→根因→代码→验证
│   ├── 02-portability-matrix.md   ← 芯片矩阵、内存账本、参数预算、自检清单
│   ├── 03-quick-fix-checklist.md  ← ★ 不换代码的最小改动清单（5 步修 80%）
│   ├── 04-api-reference.md        ← 全部公开 API
│   └── 05-success-factors.md      ← 设计原理（为什么单任务、为什么常驻 worker）
└── data/
    └── stations.csv               ← 130 个实测可用电台
```

---

## 三、接入（三步）

### 1. 拷文件

```bash
cp src/web_radio.h src/radio_config.h src/radio_sink.h  <你的工程>/src/
```

还需要 `esp_audio_codec` 组件（提供 `esp_audio_simple_dec` / MP3 / AAC 解码器）。三条常见路径已用 `__has_include` 覆盖，放哪都能找到；实在找不到会 `#error` 提示你加 include 路径。

### 2. 改引脚和采样率

只改 `radio_config.h`：

```cpp
#define RADIO_I2S_BCLK 26      // ← 按你的板子改
#define RADIO_I2S_WS   25
#define RADIO_I2S_DOUT 22
#define RADIO_OUT_RATE 16000   // ES8311 用 16000；MAX98357A/PCM5102 可用 44100
```

### 3. 初始化与主循环

```cpp
#include "radio_sink.h"
static radio_sink::I2sSink g_sink;

void setup() {
  Serial.begin(115200);
  WiFi.begin(SSID, PASS);
  while (WiFi.status() != WL_CONNECTED) delay(200);

  // ★ 最关键的一行：关 WiFi 省电。不关的话通用 ESP32 上会规律性卡顿。
  WiFi.setSleep(false);

  web_radio::Init(&g_sink);
  web_radio::SetVolume(70);
  web_radio::PlaySelected(0);
}

void loop() {
  web_radio::Loop();     // 必须每次 loop 都调
  delay(10);
}
```

已有 codec 对象（ES8311 等）？不用改 `web_radio.h`：

```cpp
static radio_sink::ObjectSink<MyCodec> g_sink(&my_codec);   // 有 4 个同名方法即可
web_radio::Init(&g_sink);
```

---

## 四、卡顿怎么修

三份文档分工明确：

| 你的情况 | 看这份 | 内容 |
| --- | --- | --- |
| 已有一个卡顿的工程，不想大改 | `docs/03-quick-fix-checklist.md` | 5 步最小改动，每步带可粘贴代码 |
| 想搞懂为什么会卡 | `docs/01-stutter-playbook.md` | 12 条：症状 → 根因 → 改法 → 如何验证 |
| 要换芯片 / 算内存 | `docs/02-portability-matrix.md` | 芯片矩阵、无 PSRAM 内存账本、CPU 预算 |

**先做这一件事**：如果你只改一行代码，改这个 ——

```cpp
WiFi.setSleep(false);
```

理由：Arduino/IDF 默认开 modem sleep，射频按 DTIM 周期休眠，下行流被 AP 攒着再突发。S3 有 512 KB PSRAM 缓冲能吸收，**通用 ESP32 内部 RAM 小，一突就欠载**。这是「同样的代码在 S3 上不卡、换板子就卡」最常见的原因。

---

## 五、验证状态（如实说明）

| 项目 | 状态 |
| --- | --- |
| S3 + ES8311 实机 | ✅ 16 轮调优，长播稳定、`underrun=0`、连切 15 次正常 |
| 通用版代码语法/语义 | ✅ 用 `xtensa-esp32s3-elf-g++ -fsyntax-only` 编译通过，3 组配置全部 EXIT=0：<br>① 16 kHz + 双核 ② 44.1 kHz + 单核 ③ 48 kHz + 单核 + 10 KB 栈 |
| ESP32 经典 / C3 实机 | ⚠️ **未在真机验证**。本机只有 S3 板。首次上板请按 `docs/02` 第七节自检清单逐项确认 |

**移植时最该先看的一行日志**：

```
[Radio] platform=ESP32-C3 cores=1 psram=0 B tier=internal-48k
```

`cores` 与芯片一致、`tier` 与内存一致，基本就不会出结构性错误。

---

## 六、能力边界

- **只支持连续 MP3/AAC 字节流**。HLS（`.m3u8` + `.ts` 分片）不支持 —— 没有 TS 解复用，也没有 HLS 客户端。
- **建议明文 HTTP**。HTTPS 要 mbedTLS 握手，内部 RAM 紧张的板子（尤其无 PSRAM + 开 UI）容易 `ERR_SSL_ALLOC_FAILED`。
- **单任务串行**：网络读 → 解码 → 重采样 → 写 I2S 在同一个任务里。双任务/双缓冲方案在本硬件上试过三轮，全部因 PCM 环满而死锁，已证伪。详见 `docs/05-success-factors.md`。
- 电台源以蜻蜓 FM 的 `64k.mp3` 直连为主，130 个实测可用；换源务必先用 `curl -I` 确认返回 `200` + `audio/mpeg`。
