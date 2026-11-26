---
name: esp32-radio-streaming
description: 在 ESP32（经典 32E / S3 / C3 等）上做网络收音机与音频输出的实战技能包。包含 ICY/HTTP MP3 流、HLS(m3u8)→AAC 解码、内置 DAC 与 I2S 输出、双核任务划分、PSRAM 与内部 RAM 预算、lwIP 裸 socket 调优、软看门狗、切台不重启等一整套已实机验证的实现与踩坑解法。当用户要做「ESP32 网络收音机 / 在线 MP3 播放 / 音频卡顿慢放 / 切台重启 / DAC 无声 / HLS 拉流 / 内存不够」时加载。
---

# ESP32 网络收音机技能包（实机验证版）

> 本包不是原理介绍，是**踩过坑之后留下的结论**。每一条都对应一个真实故障现象。
> 代码基线来自 `ESP32-WROOM-32E + ST7789 + 内置 DAC(GPIO26)` 工程，已在实机跑通
> 130 个中文电台、连续切台不重启、`underrun` 全程为 0。移植到 S3 只需换音频输出层，
> 其余（网络、任务、内存、看门狗）90% 可直接复用。

---

## 一、先判断：这是不是「音频卡顿」四类根因之一

用户说「卡顿 / 慢放 / 沙哑 / 第一句正常之后不行」时，**不要先怀疑网络**，按下面顺序排查，
四类根因的听感和日志特征完全不同：

| 听感 | 真实根因 | 日志特征 | 对应章节 |
|---|---|---|---|
| 声音像**慢放**、音调被拉长 | DAC 无数据时**保持了上一次电压**（直流偏置），而不是静音 | `underrun` 暴涨，每帧间隔被拉长 | §3.2 |
| **第一句正常，之后沙哑** | 断流时**停止解码**（`decFeed` 写在 `if (got>0)` 里），解码器饿死 | `kbps=0` 与 `underrun` 严格同步暴涨 | §3.4 |
| 规律性**杂音 + 卡顿** | ICY 元数据没剥离，元数据块直接灌进 MP3 解码器 | 有 `icy-metaint` 但从未见到元数据日志 | §3.5 |
| 播几秒就**重启** | 跨核并发访问解码器 / 切台死等 4.5s / 功放反复开关欠压 | `Guru Meditation`、`abort()`、`rst:0x` | §3.6 |

---

## 二、代码资产在哪

```
assets/radio/
  radio_manager.h      # 网络层 + DAC 输出 + 电台表 + 会话状态机（1950 行，可直接用）
  radio_decoder.h      # DecRing + MP3(Helix) + HLS/TS/AAC 解码管线
  radio_view.h         # TFT_eSPI 播放页 UI（可选，换屏时扔掉重画）
  ui_widgets.h         # UI 基础件（ui_bg/ui_frame/ui_chip/ui_bar/ui_btn3d…）
  cjk_font.h           # 16x16 中文点阵，PROGMEM，零 RAM 占用
  stations.csv         # 130 个实测可用电台（分组：中央/云南/省台/地方/网络）
examples/
  minimal_main.cpp     # 最小可跑骨架：只出声、无 UI，用于先验证硬件
```

**依赖契约**：`radio_manager.h` **完全自洽**，不要求外部提供任何符号。
唯一要改的是文件内这 4 个变量（默认值对应本工程的 32E 板）：

```cpp
int  audioDacPin  = 26;     // DAC 输出脚（★ S3 必须改成 17 或 18）
int  audioAmpPin  = 4;      // 功放使能脚，-1 表示没有功放
bool audioAmpHigh = true;   // 功放高电平使能？false 则低有效
int  audioDacRate = 22050;  // 运行时由解码器每帧回报真实采样率，自动重配
```

唯一的外部前置条件是 **WiFi 已连接**。

库依赖：`arduino-libhelix`（pschatzmann，Helix MP3 + AAC）。TFT 相关只出现在
`radio_view.h`，不装屏可以整个文件删掉。

---

## 三、必读：五条最容易翻车的实现细节

### 3.1 输出环必须 ≥0.9 秒，不能靠"够用就行"

`DAC_RING = 32768`（44.1kHz 下 743ms）。这不是拍脑袋：实机抓到 worker 连续 3 次
`read` 超时约 0.92s，期间 DAC 满速空转 40623 次 → 就是用户听到的「慢放」。
8KB（186ms）扛不住，4KB 更糟。**先算网络空窗，再定环大小**，宁可多占 24KB 静态 RAM。

### 3.2 DAC 无数据必须写中点，绝不能 `return`

```cpp
static void IRAM_ATTR dacIsr() {
  if (dacTail == dacHead) {
    dacWrite(pin, 128);          // ★ 关键：中点静音
    return;
  }
  ...
}
```

`dacWrite` 是**保持型输出**，不写就一直是上一个采样值，等于把波形拉成直流。
这一条是「慢放/沙哑」最直接的成因，也是 90% 的自制 ESP32 收音机项目的通病。

### 3.3 开播必须预缓冲（jitter buffer prime）

首样本一到就让 ISR 消费 → 环里只有 26ms 数据，网络一抖立刻空转。
实机 `t0` 台因此产生 76803 次空转（≈1.74s）。

```cpp
#define DAC_PRIME 8192                        // ≈186ms @44.1kHz
if (!dacActive && (uint16_t)(dacHead - dacTail) >= DAC_PRIME) dacActive = true;
```

同时用 `dacActive` **门控 underrun 统计**：切台连接期（DNS+connect 约 1~2s）不计空转，
否则几万次虚增会把真实掉帧彻底淹没，日志永远看不出问题。

### 3.4 `decFeed` 不能写在 `if (got > 0)` 里

```cpp
// ✗ 错：断流时不解码，解码器内部还有几十帧积压，全烂在手里
if (got > 0) { radioStep("decfeed"); decFeed(decMp3, ring); }

// ✓ 对：每趟都解码，让解码器把自带的积压喂完
if (primed && !isPcm) { radioStep("decfeed"); decFeed(decMp3, ring); }
vTaskDelay(1);
```

这一条对应「第一句正常、之后沙哑」。实机 `underrun` 严格跟随 `kbps=0` 暴涨
（10 → 10884 → 55104 → 160677）就是它的指纹。

### 3.5 ICY 元数据偏移量差一位，杂音就是这么来的

`icy-metaint:` 后面是冒号+空格，`substring(11)` 会把空格算进去 → 整个流错位一位，
元数据块被当成音频喂给解码器。正确是 `substring(12)`。**这个 bug 不会报错，只会让声音变脏。**

---

## 四、双核怎么分（32E 和 S3 都必须这么分）

```
core0：WiFi / lwIP + 音频 worker（prio 6）
core1：Arduino loop()（UI 刷新 + 触摸采样，prio 1）+ DAC 定时器 ISR
```

**为什么 worker 要放 core0 而不是 core1**：Arduino 的 `loop()` 固定在 core1（prio 1）。
worker 若也在 core1 且 prio 6，解码时会持续抢占 loop，实机表现是
「界面严重卡顿、触摸灵敏度极差、整屏刷新卡顿」——因为 8ms 触摸采样和 15ms 整屏刷新被饿死。
迁到 core0 后 `st` 响应从 2s 降到稳定的 166~171ms。

配套规则：
- `RADIO_PLAY_STACK = 8192`（实机 `hwm=12232/16384`，实际只用 4152B，减半仍留 4KB 余量）
- `xTaskCreatePinnedToCore(..., RADIO_PLAY_CORE=0)`，不要靠调度器自己选
- `app_main()` / `setup()` 只做初始化 + 建任务，**绝不写死循环**
- 切换电台走「纯信号」：见 §5

---

## 五、切台不重启的三条铁律

**铁律 1：`radioStop()` 里不许 `delay()` 等 worker。**
旧实现 `while (radioPlayRun && millis()-t0 < 4500) delay(2);` 会把 UI/触摸冻结最长 4.5 秒，
这就是「切换容易卡顿」。改成纯信号、立即返回：

```cpp
void radioStop() {
  radioGen++;              // 先递增代际，再登记请求（顺序反了会「停了又响」）
  radioWant = -1;
  radioStopReq = true;
  if (radioTaskH) xTaskNotifyGive(radioTaskH);
  radioState = RADIO_OFF;
}
```

**铁律 2：解码器的 `stop/reset` 只能在 worker 自己的上下文里调用。**
超时后从 loop 里跨核 `decStopAll()`，而 worker 还在解码 → 两个核并发操作同一解码器/环形缓冲
→ 状态撕裂 → `Guru Meditation`。会话结束由 worker 自己收尾：

```cpp
radioSession(idx, myGen);
radioClose();
decStopAll();                    // 在 worker 上下文，安全
if (radioWant < 0) needDacOff = true;   // 停止 → 下一轮 idle 关 DAC
else { dacHead = dacTail = 0; }         // 切台 → 保持 DAC 运行
```

**铁律 3：切台不要关功放再开。**
`radioAudioEnd()` + `radioAudioBegin()` 的电流冲击在 USB 供电偏弱时会直接 brownout 复位。
切台保持 DAC 与功放常开，只清环内残留 PCM（`dacHead=dacTail=0`），新台无缝接管。

---

## 六、看门狗：不要订阅硬件 TWDT

硬件 TWDT 默认 5s，而合法阻塞叠加就超了：DNS 首次最长 10s + connect 3s + send 1s。
订阅它 = 正常操作也会 `abort()` 重启。

用**软看门狗**：worker 每圈 `RADIO_WDT_FEED()` 打点，`radioLoop()` 发现 15s 无打点就跨任务
`radioClose()` 关 socket 解除阻塞。打点位置必须覆盖每个长阻塞之前：

```cpp
RADIO_WDT_FEED();   // DNS 前
RADIO_WDT_FEED();   // TLS 握手前
RADIO_WDT_FEED();   // connect 前
RADIO_WDT_FEED();   // 读失败/超时也喂，避免重连风暴被误判为卡死
```

---

## 七、按症状查详细文档

| 你要做的事 / 遇到的问题 | 读这份 |
|---|---|
| 换板子、查引脚能不能用、32E 与 S3 差异、S3 的 PSRAM/勘误 | `references/01-hardware-boards.md` |
| DAC 无声、杂音、音量、采样率、要不要上 I2S | `references/02-audio-output.md` |
| 连不上流、DNS 污染、HTTP 200、ICY、重连、`EAGAIN` | `references/03-network-stream.md` |
| 卡顿定位、双核抢占、栈大小、优先级、看门狗 | `references/04-freertos-tuning.md` |
| `low mem`、堆碎片、PSRAM 怎么用、解码器分配失败 | `references/05-memory-budget.md` |
| **完整故障速查表（30+ 条，症状→根因→改法）** | `references/06-pitfall-cookbook.md` |
| 编译失败、ninja 锁死、串口消失、烧录、分区表 | `references/07-build-flash-recovery.md` |
| 把代码接进自己的工程 | `assets/radio/INTEGRATION.md` |

---

## 八、移植到 ESP32-S3 的差异清单（必看）

| 项目 | ESP32-WROOM-32E | ESP32-S3-WROOM-1-N16R8 |
|---|---|---|
| DAC 引脚 | GPIO25 / GPIO26 | **只有 GPIO17 / GPIO18**，其余没有 DAC |
| DAC 可用性 | 两路 8bit DAC，够听个响 | 同样只有 8bit，**音质优先直接上 I2S + MAX98357A** |
| PSRAM | 无 | 8MB **Octal** SPI，必须 `CONFIG_SPIRAM_MODE_OCT=y` |
| 禁用 GPIO | GPIO34~39 只输入 | **GPIO26~32（Flash）、GPIO33~37（PSRAM）绝对不能碰** |
| 网络环 | 32KB（内部 RAM） | 512KB（PSRAM），预缓冲 20KB |
| 下载口 | UART0（GPIO43/44 是 S3 的）| USB-Serial-JTAG（GPIO19/20）或 UART0 |
| 音频任务绑核 | 仍绑 core0 | 仍绑 core0（S3 也是双核，WiFi 在 core0） |

其余章节（网络、解码、任务、看门狗、内存策略）在 S3 上**结论不变**，可直接照搬。

---

## 九、交付前自检（照抄这份清单）

- [ ] `dacWrite` 无数据时写 128，不是 `return`
- [ ] 输出环 ≥0.9s，且 `DAC_PRIME` 预缓冲存在
- [ ] `decFeed` 不在 `if (got>0)` 里
- [ ] `radioStop()` 无 `delay()`、无跨核 `decStopAll()`
- [ ] 解码器 `begin()` 在开机堆最干净时做一次，之后只 `reset()`
- [ ] 硬件 TWDT 未订阅，软看门狗 15s + 每个阻塞前打点
- [ ] worker 绑 core0、prio 6、栈 8192
- [ ] 未设 `SO_SNDTIMEO`（会造成 `EAGAIN` 误判）
- [ ] ICY `metaint` 用 `substring(12)`
- [ ] HTTP 状态行校验 200 才当音频
- [ ] 切台不关功放、不清 DAC 定时器
- [ ] 串口日志能同时看到 `kbps` / `underrun` / `used`（水位）三项
