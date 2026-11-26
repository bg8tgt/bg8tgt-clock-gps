# 01 · 硬件与板级差异（ESP32 经典 / S3 / C3）

> 换板子前先过一遍这张表。**引脚用错不是「功能不正常」，是「根本起不来」**——
> 尤其是把 GPIO 接到封装内 Flash/PSRAM 上，表现为下载失败、反复重启、或 PSRAM 只剩一半。

---

## 1. ESP32-WROOM-32E（本包代码的基线板）

### 1.1 绝对不能用的引脚

| 引脚 | 原因 | 后果 |
|---|---|---|
| GPIO6 ~ GPIO11 | 封装内 SPI Flash | 一旦驱动，Flash 掉线，直接启动失败 |
| GPIO34 ~ GPIO39 | **只有输入功能**（无输出驱动、无内部上下拉） | `pinMode(OUTPUT)` 无效；做 DAC/PWM 一律无效 |
| GPIO0 / 2 / 5 / 12 / 15 | strapping 引脚（启动模式/Flash 电压） | 上电被拉错电平 → 进下载模式或 3.3V Flash 供电异常 |

### 1.2 音频相关

- **DAC 只有 GPIO25(DAC1) 和 GPIO26(DAC2)**，8 bit，`dacWrite(pin, 0~255)`。
  本工程用 GPIO26 输出、GPIO4 做功放使能（`AUDIO_EN`）。
- 8 bit DAC 信噪比一般，安静环境能听出底噪；**要好音质就上 I2S**（见 `02-audio-output.md`）。
- DAC 与 ADC2 共用模拟前端，**播放时 ADC2 会不可用**（见 §1.4）。

### 1.3 双核

- 240MHz × 2。Arduino 的 `loop()` 固定跑在 **core1**，`setup()` 也在 core1。
- WiFi/lwIP 中断与任务在 **core0**。
- 所以音频 worker 必须显式绑到 **core0**，否则和 `loop()` 抢 core1（见 `04-freertos-tuning.md`）。

### 1.4 ADC2 与 WiFi 互斥（经典 ESP32 也有这个坑）

开 WiFi 后，**ADC2（GPIO0/2/4/12~15/25~27）读出来是无效值**。
本工程 GPIO4 做数字功放使能没问题，但如果你想在这几个脚上接电池分压、
光敏电阻之类的模拟量，**必须换到 ADC1（GPIO32~39，注意 34~39 只输入）**，
否则读数会随 WiFi 收发跳变，看起来像"传感器坏了"。

### 1.5 供电

- 3.3V / ≥500mA。射频发射瞬间峰值电流可达 400mA 以上。
- **USB 供电偏弱 + 功放反复开关 = brownout 复位**。这是"切台重启"三大根因之一，
  硬件上解决方式是功放旁并 100µF 以上电解 + 10µF 陶瓷，软件上解决方式是切台不关功放。

---

## 2. ESP32-S3-WROOM-1-N16R8

### 2.1 引脚红线（比 32E 更严格）

| 引脚 | 占用者 | 说明 |
|---|---|---|
| GPIO26 ~ GPIO32 | 封装内 Quad Flash | 绝对不可用 |
| GPIO33 ~ GPIO37 | 封装内 **Octal PSRAM** | 绝对不可用（模组引出的 IO35/36/37 已连 PSRAM） |
| GPIO0 / 3 / 45 / 46 | strapping | 上电电平决定启动模式 / VDD_SPI 电压 |
| GPIO19 / 20 | USB D- / D+ | 用 USB-Serial-JTAG 下载时必须保留 |
| GPIO43 / 44 | UART0 TX / RX | 串口日志与下载 |
| GPIO39 ~ GPIO42 | JTAG | 需要调试时保留 |

> 熟记一句话：**「26 到 37，一个都别碰」**。这句话能避免 80% 的 S3 起不来问题。

### 2.2 DAC / ADC / 触摸在 S3 上的变化

- **DAC 只剩 GPIO17 / GPIO18 两路**（不是 25/26！从 32E 迁过来最容易在这里翻车：
  代码编译通过、日志正常、就是没声音）。
- ADC1 = GPIO1~GPIO10，ADC2 = GPIO11~GPIO20。**模拟输入优先全部放 ADC1**。
- 触摸通道 GPIO1~GPIO14。

### 2.3 S3 三条仍然生效的芯片勘误

| 勘误号 | 内容 | 应对 |
|---|---|---|
| **ADC-183** | SAR ADC2 的 DMA / 连续模式可能死锁 | ADC2 只用单次模式；模拟输入优先 ADC1 |
| **TOUCH-100** | 前两次 `TOUCH_SCAN_DONE_INT` 的 raw data 未定义 | 应用层丢弃前两帧，别用它们做基线 |
| **USBOTG-4289** | 早期批次 USB-OTG 下载不可用 | 下载优先 USB-Serial-JTAG（GPIO19/20）或 UART0（GPIO43/44）；该勘误不影响 USB-Serial-JTAG |

### 2.4 PSRAM 与 Flash 配置（必须逐条对上）

```
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y        # N16R8 是 Octal，配成 Quad 会初始化失败或容量减半
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
# VDD_SPI 必须 3.3V（GPIO45 弱下拉=0）；只有 N16R16VA 才是 1.8V
# Flash 频率 ≤80MHz，不可配 120MHz
```

温度范围：R8 系列 −40~65°C，超规格跑不稳定，不要放在密闭机箱里长期满载。

### 2.5 PSRAM 在收音机里的正确用法

```cpp
// 网络环：大块、顺序访问、不需要 DMA → 放 PSRAM 完全没问题
uint8_t* r = (uint8_t*)heap_caps_malloc(512 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

// 失败要能回退，不能直接崩
if (!r) r = (uint8_t*)heap_caps_malloc(32 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
```

**但是**：DMA 描述符和 DMA 缓冲**不能放 PSRAM**（I2S/LCD/SPI 的 DMA 只认内部 RAM）。
S3 的内部 RAM 地址区间大约是 `0x3FC88000~0x3FCFFFFF`。
如果上 I2S，PCM 发送缓冲要用 `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`。

---

## 3. ESP32-C3（单核，额外注意）

- **只有一个核**，`xTaskCreatePinnedToCore` 的 core 参数只能是 0。
- 音频 worker 与 `loop()`、WiFi 全在同一核上：必须靠**优先级 + 主动让出**（`vTaskDelay(1)`）
  保命，且输出环要更大（≥1.5s）才能吸收 WiFi 任务抢占造成的空窗。
- 没有 DAC，音频只能走 I2S 或 PWM（PWM 音质很差，不推荐）。
- 引脚数少（GPIO0~21），可用更少，排布要提前规划。

---

## 4. 屏幕（TFT_eSPI）与收音机的资源冲突

收音机本身不依赖屏幕，但两者共享同一条 SPI 总线时要注意：

1. **整屏刷新 ~15ms@80MHz**，若与音频 worker 同核会把音频饿死 → 见 §4 双核划分。
2. TFT_eSPI 的板级配置放在工程内 `sketch/src/User_Setups/` 用同名文件遮蔽库内文件；
   **改完 TFT 配置必须清 `.build` 重编**，否则缓存的 `.o` 会让改动看起来没生效。
3. 字体裁剪到只剩 font 1/2/4 可省几十 KB Flash，但 `setTextFont()` 就只能用 1/2/4，
   用了其它字号会画不出来（不报错）。
4. **中文字模必须自己带**。TFT_eSPI 只有 ASCII。本包 `cjk_font.h` 是 16×16 行优先点阵，
   全部 `PROGMEM`（零 RAM），线性查表即可，260 字 ≈8KB Flash。
   未收录字符会画方框占位——**看到「口」就是缺字，不是编码错**。

---

## 5. 引脚分配模板（可直接抄）

### 5.1 32E + 内置 DAC + ST7789

| 功能 | 引脚 | 备注 |
|---|---|---|
| TFT MOSI / MISO / SCLK / CS / DC | 13 / 12 / 14 / 15 / 2 | HSPI |
| 触摸 XPT2046 SCK/MISO/MOSI/CS | 25 / 39 / 32 / 33 | 39 只输入，正好做 MISO |
| 音频 DAC 输出 | **26** | DAC2 |
| 功放使能 AUDIO_EN | 4 | 高有效 |
| 背光 | 21 | LEDC 5kHz |
| 电池检测 | 34 | 只输入 + 2:1 分压，**不要用 35 做输出** |

### 5.2 S3 N16R8 + I2S 功放（MAX98357A）

| 功能 | 引脚 | 备注 |
|---|---|---|
| I2S BCLK / LRCK / DOUT | 18 / 19 / 20 → **改 5 / 6 / 7** | 19/20 是 USB，尽量避开 |
| 功放 SD（使能） | 8 | 高有效 |
| TFT SPI | 10 / 11 / 12 / 13 / 14 | 避开 26~37 |
| 触摸 I2C SDA / SCL | 1 / 2 | ADC1 区，留给模拟输入 |
| 音频 worker 绑核 | core 0 | 与 32E 相同 |

> **I2S 引脚建议**：BCLK=5, LRCK=6, DOUT=7。全部避开 PSRAM/Flash/USB/UART0/JTAG，
> 也避开了 strapping（0/3/45/46）。

---

## 6. 上电顺序与常见"假故障"

| 现象 | 其实是什么 |
|---|---|
| 烧录后串口一片空白 | 板子进了下载模式没复位（DTR/RTS 时序问题），或 CH340 掉驱动（Code 10） |
| 反复 `rst:0x3 (SW_RESET)` | 看门狗/panic 复位，去看 panic 前的最后 20 行日志 |
| 反复 `rst:0xc (RTC_SW_CPU_RST)` + brownout 字样 | 供电不足，功放开关瞬间拉垮 3.3V |
| WiFi 连上了但 DNS 全失败 | 路由器 DNS 被污染/劫持，见 `03-network-stream.md` §5 |
| 声音断断续续 + WiFi 掉线 | 射频与音频共用电源，去耦不足；或 PSRAM 与 WiFi 抢总线（S3 Octal 80MHz） |
