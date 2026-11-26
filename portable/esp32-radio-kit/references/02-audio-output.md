# 02 · 音频输出层：DAC 与 I2S

音频输出是自制 ESP32 收音机**故障率最高**的一层。网络和 MP3 解码基本都是成熟库，
真正决定"能不能听"的是这 100 行输出代码。

---

## 1. 结论先行

| 方案 | 音质 | 成本 | 适用 |
|---|---|---|---|
| 内置 DAC（8bit）+ 功放 | 一般，有底噪 | ¥0 | 32E 的 GPIO25/26；先跑通链路 |
| **I2S + MAX98357A** | 好（16bit 44.1k） | ¥8 | 推荐，S3/C3 唯一合理选择 |
| I2S + PCM5102A（外置 DAC） | 很好 | ¥15 | 有耳机/音响需求 |
| PWM 模拟 DAC | 差 | ¥0 | 应急，不推荐 |

**先用 DAC 打通全链路，再换 I2S**。因为 DAC 路径代码最短，出问题一眼能看出是网络还是解码。

---

## 2. 8bit DAC 输出（32E：GPIO25 / GPIO26；S3：GPIO17 / GPIO18）

### 2.1 结构

```
解码器 → PCM(int16) → 音量缩放 → 单声道混音 → dacRing[32768] → 定时器 ISR → dacWrite()
```

输出用**环形缓冲 + 硬件定时器 ISR**，绝不能在解码循环里 `delayMicroseconds` 逐样本输出
（那样网络一抖就整条链路卡住，且无法吸收抖动）。

### 2.2 定时器（Arduino core 3.x 新 API）

```cpp
dacTimer = timerBegin(5000000);                    // 5MHz 计数基准
timerAttachInterrupt(dacTimer, &dacIsr);
timerAlarm(dacTimer, 5000000UL / audioDacRate, true, 0);   // 周期触发
timerStart(dacTimer);
```

为什么用 5MHz 而不是直接 44100Hz：5MHz / 44100 = 113.38，取整 113 → 实际 44247Hz，
误差 +0.33%；若用 1MHz 基准取整成 22 或 23，误差高达 ±2%，会明显走音。
**采样率越高的定时器基准，分频误差越小。**

> ESP-IDF v5.4 原生写法是 `gptimer`：
> ```c
> gptimer_config_t cfg = { .clk_src = GPTIMER_CLK_SRC_DEFAULT,
>                          .direction = GPTIMER_COUNT_UP, .resolution_hz = 5000000 };
> gptimer_new_timer(&cfg, &h);
> gptimer_set_alarm_action(h, &(gptimer_alarm_config_t){
>     .alarm_count = 5000000 / rate, .flags.auto_reload_on_alarm = true });
> gptimer_start(h);
> ```
> 不用 `timer_group_*` legacy 接口。

### 2.3 ISR 必须遵守的三条

```cpp
static void IRAM_ATTR dacIsr() {
  uint16_t t = dacTail;
  if (t == dacHead) {                       // ① 无数据 → 写中点，不是 return
    if (dacActive) audioUnderruns++;        // ② 门控统计
    dacWrite(audioDacPin, 128);
    return;
  }
  uint8_t v = dacRing[t];
  dacTail = (uint16_t)((t + 1) & (DAC_RING - 1));   // ③ 掩码取模，无除法
  dacWrite(audioDacPin, v);
}
```

- ① **绝对不要 `return` 不写**。`dacWrite` 是保持型，不写就把波形拉成直流，
  听感是"慢放/音调被拉长/沙哑"。这是本包最有价值的一条。
- ② `dacActive` 门控：连接期（DNS+connect 1~2s）不累加，否则 `underrun` 几万次虚增，
  真实掉帧永远看不出。实机曾靠这条才发现"第一句正常之后沙哑"另有其因。
- ③ 索引用 `uint16_t` + 掩码，`DAC_RING` 必须是 2 的幂（32768）。
  ISR 里不做除法、不做 `printf`、不写 Flash、不阻塞。

### 2.4 环大小怎么算

```
环字节数 ÷ 采样率 = 可覆盖的空窗时长
32768 ÷ 44100 = 743ms
```

实机抓到的网络空窗最长约 920ms（连续 3 次 read 超时）。
所以 743ms 仍不够覆盖最坏情况，但配合 `readFails >= 100` 重连 + 预缓冲，
实测 `underrun` 全程为 0。**8KB（186ms）和 4KB（93ms）都会被小幅抖动打穿**，
不要为了省 RAM 缩这个环——省 24KB 换来持续卡顿，完全不值。

### 2.5 预缓冲（prime）

```cpp
#define DAC_PRIME 8192        // 186ms @44.1kHz
if (!dacActive && (uint16_t)(dacHead - dacTail) >= DAC_PRIME) dacActive = true;
```

首个样本到达就放行 → 环里只有 26ms 数据，网络一抖立刻空转（实机 t0 台 76803 次）。
攒够 186ms 再放行，用户感知到的启动延迟只有 0.2 秒，但卡顿消失。

### 2.6 采样率跟随流变化

不同电台有 22050 / 32000 / 44100 / 48000。解码器每帧会回报真实采样率：

```cpp
static void dacSetRate(int rate) {
  if (rate < 8000) rate = 8000;
  if (rate > 48000) rate = 48000;
  if ((int)audioDacRate == rate) return;
  audioDacRate = rate;
  if (dacRunning) timerAlarm(dacTimer, 5000000UL / audioDacRate, true, 0);  // 只改闹钟，不重建定时器
}
```

频率不对的听感：整体变调（像磁带快放/慢放）+ 伴随持续 underrun。

### 2.7 音量

8bit DAC 最省事的做法是**在填入环之前乘**，不要在 ISR 里乘：

```cpp
static inline void dacPushSample(int32_t v) {         // v 已含音量
  ...
  dacRing[dacHead] = (uint8_t)((v + 32768) >> 8);     // int16 → uint8
}
```

- 音量变化**只写一个 int 到 NVS**，不要整表重写（`Preferences` 整表写会掉帧）。
- 音量 0 时不要 `dacStop()`，直接填 128：避免功放开关冲击声。

---

## 3. I2S 输出（推荐给 S3 / C3）

### 3.1 Arduino core 3.x 写法

```cpp
#include "ESP_I2S.h"
static I2SClass i2s;

i2s.setPins(BCLK, LRCK, DOUT);          // 只给这三个，MCLK 一般不用
i2s.begin(I2S_MODE_STD, 44100, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
i2s.write((uint8_t*)stereoBuf, bytes);
```

### 3.2 关键点

1. **DMA 缓冲必须在内部 RAM**：
   `heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)`。
   放 PSRAM 会初始化失败或播放出爆破音。
2. `i2s.write()` 是**阻塞**的。写到音频 worker 里没问题，**绝不能放 ISR 或 loop()**。
3. I2S 自带时钟，不需要定时器 ISR。环形缓冲照旧保留，用于吸收网络抖动
   （I2S 只需 2~4KB DMA 缓冲，前面挂一个 32KB 软件环）。
4. 采样率变化必须 `end()` → `begin(新率)`，不能只改参数。切换期间会有 ~50ms 静音，正常。
5. **单声道源要复制到两个声道**，否则只有一个喇叭响（听起来像"音量只有一半"）。

### 3.3 MAX98357A 接线注意

| 引脚 | 接法 | 坑 |
|---|---|---|
| VIN | 5V（3.3V 也能响但功率小） | 与 ESP32 共用 3.3V 会在音量峰值拉垮供电 |
| GND | 共地 | 必须与 ESP32 共地，否则全是噪声 |
| SD | 使能，可接 GPIO 或直接接 VIN | 悬空 = 静音（最常见的"没声音"） |
| GAIN | 悬空=9dB，接 GND=15dB，接 VDD=6dB，经 100k 接 VDD=3dB | 接错会削波失真 |
| LRC / BCLK / DIN | 任意可用 GPIO | 避开 26~37（S3） |

---

## 4. 功放使能（AUDIO_EN）

- 32E 板上 GPIO4 高电平使能。开机时**先拉使能，再开 DAC**，关机反之。
- **切台不要关**。反复开关功放的电流冲击是 brownout 复位的直接原因：
  ```
  ✗ 切台：radioAudioEnd() → radioAudioBegin()
  ✓ 切台：保持 DAC 与功放运行，只清 dacHead = dacTail = 0
  ✓ 停止：让 worker 在 idle 分支里关（不在 loop 里跨核关）
  ```
- 停止播放后 3~5 秒再关功放，能进一步减少"啪"的冲击声。

---

## 5. 无声音的排查顺序（照这个顺序走，别乱猜）

1. **功放使能脚电平对不对？** 万用表量 AUDIO_EN，或代码里先无条件 `digitalWrite(amp, HIGH)`。
2. **DAC 定时器在跑吗？** 打印 `dacRunning` + 在 ISR 里加一个计数器，1 秒后看是否 ≈44100。
3. **环里有数据吗？** 打印 `dacRingUsed()`。一直是 0 → 问题在网络/解码，不在音频。
4. **数据是有效 PCM 吗？** 把环里前 32 字节打成 hex。全 `0x80` = 静音帧（流本身无声），
   全相同值 = 解码失败，随机值 = 正常。
5. **采样率对不对？** 22050 的流用 44100 输出 = 快放一倍且尖锐；反之低沉。
6. **S3 上别忘了 DAC 是 GPIO17/18**，代码里写 26 就是没声音（而且不报错）。

---

## 6. 想听"能接受"的音质，DAC 路径还能做的三件事

1. **加低通**：DAC 输出串 100Ω + 对地 10nF，削掉 8bit 量化带来的高频毛刺。
2. **软件抖动（dither）**：`v + ((int16_t)(esp_random() & 0xFF) - 128)` 后再截断到 8bit，
   底噪从"沙沙"变成"嘶嘶"，听感更自然。
3. **音量不取整到 0**：`>> 8` 之前把结果限幅在 `[1, 254]`，避免极低音量时段性静音。
