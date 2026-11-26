# ESP32-2432S0248R-PLUS（WROOM-32E）DAC 音频开发方案

> 依据：板卡产品手册 + ESP32-WROOM-32E 数据手册 + 现有工程 `bg8tgt-clock-gps_631652` 源码核对
> 结论先行：**现有 DAC 代码骨架是对的，不用推倒重写**。要动的是几个硬件细节（BGR 色序、背光、功放极性）和内存策略。
>
> **状态更新（2026-11-26，固件 v1.7.40）**：本文第四节的行号与缓冲参数为 v1.7.24 快照，已被后续版本取代——DAC 输出环 `DAC_RING` 8192→32768（v1.7.32）、MP3 输入环 32KB 按内存规划分配、AAC 环改按需分配、播放 worker 迁至 core0（v1.7.35）。第五节落地项均已完成；当前引脚/配置以 docs/README.md §1 与 docs/SKILL.md「硬件契约」为准，修复过程见 docs/FIXES.md §24~§26。

---

## 一、硬件性能边界（手册确认，决定方案天花板）

| 项目 | 参数 | 对音频开发的影响 |
|---|---|---|
| 主控 | ESP32-D0WD-V3，双核 LX6，80~240MHz | 算力够跑 MP3 软解 + 定时器 DAC |
| Flash | 4MB SPI Flash | 固件/字库空间，OTA 要留够 |
| **PSRAM** | **无** | 致命约束：不能有 PSRAM 幻象，解码器/缓冲必须常驻内部 SRAM |
| SRAM | 520KB（其中一部分被协议栈占用） | 环形缓冲只能开到 KB 级，不能贪大 |
| 内置 DAC | 2 路 8 位（GPIO25=DAC1，GPIO26=DAC2） | 音质天花板低，8 位单声道，够语音/收音机，别指望 HiFi |
| GPIO6~11 | 被片内 Flash 占用 | 不可当普通 IO |
| 输入专用脚 | GPIO34/35/36/39 | 只能输入，不能输出（电池 ADC=34、触摸 IRQ=36/MISO=39 正好在这） |

---

## 二、引脚分配表（含撞车分析）

| 功能 | GPIO | 手册依据 | 现状/冲突 |
|---|---|---|---|
| **DAC 音频输出** | **26（DAC2）** | 手册 `AUDIO_IN=26` | ✅ 正确。用 DAC2 而非 DAC1 |
| **功放使能** | **4（AUDIO_EN）** | 手册 `AUDIO_EN=4` | ✅ 正确，`audioAmpHigh=true` 高电平使能 |
| 触摸 CLK | **25（DAC1）** | 手册 `TOUCH_CLK=25` | ⚠️ 撞车点！GPIO25 同时是 DAC1。现有代码音频走 26 完美绕开——**千万不要图省事把音频改到 25**，否则和触摸时钟打架 |
| 触摸 IRQ / MISO / MOSI / CS | 36 / 39 / 32 / 33 | 手册 | 36/39 是输入专用脚，用于触摸输入合规 |
| LCD SPI | SCLK14 / MISO12 / MOSI13 / CS15 / DC2 | 手册 | ✅ 与工程 `User_Setup` 完全一致 |
| LCD 背光 | **21** | 手册 `TFT_BL=21` | ❌ 工程当前 `TFT_BL=-1`（未接背光）——如屏幕偏暗需改成 21 |
| RGB 三色灯 | 17 / 22 / 16 | 手册 | 工程暂未使用 |
| 电池 ADC | 34 | 手册 | 输入专用脚，合规 |
| SD 卡 | MOSI23/MISO19/SCK18/CS5 | 手册 | 注意 SCK18/MOSI23 与 I2S 外部功放复用（若切 I2S 模式要避开） |

---

## 三、音频硬件电路（DAC 直出路径）

```
ESP32 GPIO26(DAC2) ──[隔直电容 1~10uF]──> 功放输入 ──> 喇叭
                          │
ESP32 GPIO4(AUDIO_EN) ──────> 功放使能脚(注意高/低有效极性)
```

要点：
1. **DAC 输出带 1.65V 直流偏置**（静音值 = 128），必须加隔直电容，否则喇叭有直流、发烫甚至烧音圈。
2. 手册标注 2.0P 音频口是"预留口，具体定义看固件"——**先确认这块板 2.0P 口是否板载功放**：
   - 板载功放：DAC 直接进，GPIO4 控制使能即可。
   - 无板载功放：需外接 LM386/NS4150B 等单声道功放模块，GPIO4 接其 EN/SHDN。
3. 8 位 DAC 动态范围有限，采样率建议 22050 / 44100Hz（现工程默认 22050）。

---

## 四、代码方案（基于现有骨架，最小改动）

现有工程已经实现的部分（`radio_manager.h` L188~260，**保留**）：

| 模块 | 实现 | 位置 |
|---|---|---|
| DAC 定时器 ISR | 5MHz 计数，`timerAlarm = 5e6/rate` | L197~203 |
| 环形缓冲 | `DAC_RING=8192`（≈372ms@22.05k） | L191~193 |
| 启动/停止 | `dacStart()`/`dacStop()`，含功放使能 | L205~231 |
| 采样率重配 | `dacSetRate()`，解码器按流重配 | L234~241 |
| PCM 转换 | 立体声混单声道 + 音量缩放 + 8bit 量化 | L244~260 |
| NVS 持久化 | `audioLoad()`/`audioSaveEx()` | L262~293 |
| 首帧才开声 | `radioAudioBegin()` 解码出首帧才开 DAC/功放 | L607~621 |

**这套设计很到位**：首帧才开功放避免了选台瞬间的电流冲击（USB 掉线我以前踩过），无需重写。

### 需要改 / 确认的 3 处

1. **BGR 色序**：工程 `User_Setup` 用 `TFT_RGB`，手册明确建议 `TFT_BGR`。若红蓝反色，改成：
   ```cpp
   #define TFT_RGB_ORDER TFT_BGR
   ```
2. **背光脚**：若屏幕偏暗，把 `TFT_BL` 从 `-1` 改成 `21`，并确认 `TFT_BACKLIGHT_ON HIGH`。
3. **功放极性**：实机验证 `audioAmpHigh`。若上电无声、GPIO4 电平反了，用 Web 配置页把 `ahigh` 改 false，或改 `audioAmpPin=-1` 先直连功放 EN 排除。

### 内存策略（无 PSRAM，别踩坑）

- MP3 解码器保持开机预热常驻（现有 `decMp3Warmup` 已做，别关）。
- 环形缓冲维持 8KB 内部 SRAM，不要盲目加大——DMA 连续块在无 PSRAM 板上很紧张。
- 避免在 `radioSession()` worker 里做大块 `malloc`，这是之前 TCP 收流零字节的诱因之一。

---

## 五、落地清单（v1.7.24 已落地项 + 待实机项）

**代码已落地（v1.7.24，2026-11-24）**
- [x] BGR 色序：`Setup_CH13613_ESP32_S3_QSPI.h` + `build_opt.h` + `.build/build_opt.h` 三处 `TFT_RGB_ORDER` 全部改为 `TFT_BGR`，三处逐行一致。
- [x] 背光：经复核确认工程**早用 LEDC PWM 独立驱动 GPIO21**（`main.cpp:338/350`，支持 `clock_controller.h:503` 休眠降亮度）。`TFT_BL` 刻意保持 `-1`——**不要改成 21**，否则 TFT_eSPI 与 LEDC 双控同脚打架。初版方案"偏暗则接 GPIO21"已作废。
- [x] 音频防呆：`radio_manager.h` 的 `audioLoad()`/`audioSaveEx()` 拦截误设 `dpin=25`（触摸 CLK/DAC1 撞车），强制回 GPIO26(DAC2)。
- [x] RGB 注释笔误修正：`gps_manager.h:217` 改为 GPIO17=红/22=绿/16=蓝，与代码和手册一致。
- [x] 版本号三处统一 v1.7.24（main.cpp / web_ota.h / preprocess.json）。

**待实机确认（需你在板子上做）**
- [ ] 1. 确认 2.0P 音频口是否板载功放；无则外接单声道功放 + 隔直电容。
- [ ] 2. 实机测 GPIO4 功放使能极性（万用表量 EN 脚电平），反了就把 `audioAmpHigh` 设 false。
- [ ] 3. 屏幕颜色/亮度实机核对（BGR 已改，若仍反色回头查 RGB/BGR 宏）。
- [ ] 4. 烧录后串口看 `[AUDIO] mode=1 dac=26 amp=4` 与 `DAC on GPIO26 @22050Hz`。
- [ ] 5. 选台后看 `[DEC] MP3 first frame -> PLAYING` + `audioUnderruns` 是否稳定。

**未落地（不影响现有功能，产品侧按需决定）**：SD 卡（23/19/18/CS5）、触摸 IRQ36（现用轮询）、扩展 SPI CS27。

---

## 六、验证方法

```bash
# 编译（工程根目录）
aily-builder.cmd compile sketch/src/main.cpp --board esp32:esp32:esp32 \
  --build-path .build --preprocess-result sketch/preprocess.json

# 烧录 + COM3 抓日志，选台命令
# 串口发 t0 → 观察 DAC/功放/解码日志
```

成功标志：`[AUDIO] DAC on GPIO26 @22050Hz, amp en GPIO4` + `[DEC] MP3 first frame -> PLAYING` + 耳朵听到声音、`audioUnderruns` 不再疯涨。
