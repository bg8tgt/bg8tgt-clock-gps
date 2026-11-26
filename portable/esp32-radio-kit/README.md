# esp32-radio-kit · ESP32 网络收音机实战技能包

一套在真实硬件上跑通的 ESP32 网络收音机实现 + 踩坑经验。**目标不是"能编译"，
而是"能连续听一小时不卡、连切十次不重启"。**

- 来源工程：`bg8tgt-clock-gps`（ESP32-WROOM-32E + ST7789 + 内置 DAC）
- 当前固件版本：v1.7.40
- 实机状态：130 个中文电台，抽测全部可播；连切 5 台重启 0 次；10 分钟 `underrun = 0`

---

## 这个包能干什么

| 你想做的事 | 用这个包的哪部分 |
|---|---|
| 在新板子上做网络收音机 | `assets/radio/` + `examples/minimal_main.cpp` |
| 音频卡顿/慢放/沙哑，想定位 | `references/06-pitfall-cookbook.md` 的 A1~A8 |
| 界面卡、触摸不灵 | 同文件 F1（十有八九是抢核） |
| 切台重启 | 同文件 F2/F3（死等 + 跨核） |
| S3 上没声音 | `references/01-hardware-boards.md` §2.2（DAC 是 17/18） |
| 连不上流 / DNS 污染 | `references/03-network-stream.md` §5 |
| `low mem` | `references/05-memory-budget.md` §3.2 |
| 让 AI 助手照着做 | 直接给它 `SKILL.md` |

---

## 目录结构

```
esp32-radio-kit/
├── SKILL.md                      ★ 技能入口（给 AI 用，含工作流与红线）
├── EXPERIENCE_SUMMARY.md         ★ 经验复盘（给人读，8 轮迭代 + 方法论）
├── README.md                       本文件
│
├── references/                   分领域详细文档
│   ├── 01-hardware-boards.md       32E / S3 / C3 引脚红线、勘误、PSRAM、供电
│   ├── 02-audio-output.md          DAC 定时器 ISR、I2S、预缓冲、音量、排查顺序
│   ├── 03-network-stream.md        lwIP socket、DNS、HTTP、ICY、HLS、重连
│   ├── 04-freertos-tuning.md       双核划分、栈实测、优先级、软看门狗
│   ├── 05-memory-budget.md         内存账、堆碎片、PSRAM、TLS 的代价
│   ├── 06-pitfall-cookbook.md    ★ 30 条故障速查（症状→根因→改法）
│   └── 07-build-flash-recovery.md  构建、烧录、ninja 锁、CH340 救砖
│
├── assets/radio/                 可直接拷进工程的代码
│   ├── radio_manager.h             网络层 + DAC 输出 + 电台表 + 会话状态机
│   ├── radio_decoder.h             DecRing + MP3(Helix) + HLS/TS/AAC
│   ├── radio_view.h                TFT_eSPI 播放页（可选）
│   ├── ui_widgets.h                UI 基础件（可选）
│   ├── cjk_font.h                  16×16 中文字模，全 PROGMEM（可选）
│   ├── stations.csv                130 个实测电台（含分组）
│   └── INTEGRATION.md              接入指南（5 步 + 裁剪 + 换 I2S）
│
└── examples/
    └── minimal_main.cpp            最小骨架：无屏幕，串口控制，先验证硬件
```

---

## 三种使用方式

### 方式 1 · 给 AI 助手（推荐）

把 `SKILL.md` 和 `references/` 一起提供给它，说：

> 「按 esp32-radio-kit 的方法，在 ESP32-S3-N16R8 + MAX98357A 上做网络收音机。」

`SKILL.md` 里已经写好了红线、必查项和"四类卡顿根因"的判别流程，
AI 不需要再从头试错。

### 方式 2 · 人读

先读 `EXPERIENCE_SUMMARY.md`（20 分钟，理解为什么这么做），
遇到问题查 `references/06-pitfall-cookbook.md`（按症状定位）。

### 方式 3 · 直接拷代码

1. 把 `assets/radio/radio_manager.h`、`radio_decoder.h` 拷进你的 `src/`
2. 装库 `arduino-libhelix`
3. 按 `examples/minimal_main.cpp` 写你的 `main.cpp`
4. 改 `radio_manager.h` 里的 `audioDacPin`（**S3 是 17/18，不是 26**）
5. 编译烧录，串口发 `t0`，看 `[CHK]` 三行日志

---

## 硬件基线（本包代码的默认值）

| 项目 | 32E（默认） | S3 N16R8（需改） |
|---|---|---|
| 音频输出 | 内置 DAC **GPIO26** | 内置 DAC **GPIO17/18**，或 I2S |
| 功放使能 | **GPIO4** 高有效 | 自定（如 GPIO8） |
| 网络环 | 32 KB（内部 RAM） | 512 KB（PSRAM） |
| 音频 worker | **core0**, prio 6, 栈 8192 | 同左 |
| 输出环 | `DAC_RING = 32768` | 同左 |

---

## 已知限制（如实说明）

1. **电台流地址会失效**。`stations.csv` 里的 130 个源是 2026-11 实测可用的，
   但网络电台经常换 CDN。**加台前必须实测能播**，猜 id 的结果是"点了没声音"。
2. **HLS 路径不如 ICY 稳**。分片切换处偶有 100~300ms 空转，属协议特性；ICY 源优先。
3. **8bit DAC 音质有限**。要听音乐请换 I2S + MAX98357A。
4. **PSRAM 与 WiFi 抢总线**（S3 Octal 80MHz），高码率流时 WiFi 吞吐可能下降约 50%，
   属正常代价。
5. **本包不含 TLS 证书管理**。https 电台的内存代价见 `references/05-memory-budget.md` §4。

---

## 版本对应

| 固件版本 | 关键事件 |
|---|---|
| v1.7.19 | 无声音根因修复（DNS 直查 + socket 重写） |
| v1.7.22 | ERROR 自愈 + 串口测试通道 |
| v1.7.31 | 系统性优化：删 TLS 预留 34KB、栈减半、UI 重绘 |
| v1.7.35 | worker 从 core1 迁到 core0（解决 UI 卡顿） |
| v1.7.36 | `radioStop()` 异步化（解决切台卡顿 + panic） |
| v1.7.37 | DAC 门控静音 + 预缓冲 + 码率平滑（解决慢放/沙哑） |
| v1.7.40 | 全站天空蓝渐变配色 + 字模补齐 + 电台分组重排 |
