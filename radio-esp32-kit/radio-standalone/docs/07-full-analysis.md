# ESP32-S3 网络收音机：成功原因与可移植方案

> 最终版基准：工程 `movecar_114766` / 2026-11-22 18:53 编译 / 固件 `main.bin` 5,215,648 B / SHA256 `d525acfba78a56fc2c28a3ed9dfd78a905abb32f16be3b614630c4345d416bc1` / COM5 全片烧录 Hash 校验通过
> 对应技能包：`esp32s3-http-radio`（用户级 Skill，含参考实现、节目单、验证脚本）

---

## 0. 一句话结论

**能持续正常出声，是五件事同时成立的结果**：

1. 单任务串行直写（不引入独立输出任务 / PCM 环 / DMA 回调）
2. 64 位 Q16.16 定点相位 + float 系数的多相 Blackman-sinc 重采样
3. 512 KB PSRAM 网络 ring 吸收抖动，但 PCM 输出缓冲留在内部 RAM
4. 全部电台为 **HTTP 明文直连 MP3 流**（不是 HLS，不是 HTTPS）
5. 语音占用时只跳过 I2S 写，**绝不停止读 TCP 流**

任一环节被破坏，表现分别是：永久静音、慢放、卡顿、0 kb、切台响一下就没声、切台卡住不响应。这份文档记录每一条的推导过程和反例，目的是让下一个项目不必再走十五轮弯路。

---

## 1. 适用范围（移植前先确认，别照抄错层）

| 项目 | 本工程实际值 | 换项目时要改什么 |
|---|---|---|
| 技术栈 | **Arduino-ESP32 + Aily builder**（`.build_radio` + ninja） | 纯 ESP-IDF v5.4 工程需把 `WiFiClient`/`String`/`Preferences`/`HTTPClient` 换成 `esp_http_client`/`nvs`/`cJSON` 等，`xTaskCreatePinnedToCore` 与 `heap_caps_malloc` 可直接沿用 |
| 主控 | ESP32-S3-WROOM-1-**N16R8**（16 MB Quad Flash + 8 MB **Octal** PSRAM） | PSRAM 必须按 Octal 配；按 Quad 配会初始化失败或容量减半 |
| 音频输出 | **ES8311**（AI-VOX3 音频板），固定 **16 kHz 单声道** | 若目标板输出采样率不同，改 `OpenOutput(16000)`、`stepQ` 的 16000 分母与抗混叠截止 8000 Hz |
| I2S | I2S0，`dma_desc_num=4`、`dma_frame_num=240`、stereo slot，**与小智 TTS 共用** | 独占 I2S 的板子可考虑别的架构；共用 I2S 必须保留闪避逻辑 |
| 解码器 | `esp_audio_simple_dec` + `esp_mp3_dec_register()`（AAC 兜底） | 必须显式注册解码器，见 §4.1 |
| 内存现实 | 内部 SRAM 239 KB，**最大连续块仅约 31 KB**；mbedTLS 握手需约 50 KB | 这是「全部改明文」的根本原因；内部 RAM 宽裕的板子可恢复 HTTPS/WSS |
| 电台源 | 130 个内置，全部 HTTP 直连 MP3 | 见 `radio_playlist.md` / `radio_stations.csv` |

---

## 2. 最终数据流

```
HTTP GET (HTTP/1.0, 无 Icy-MetaData 头)
   │  WiFiClient，每次最多读 512 B
   ▼
chunked 解帧 ──► ICY metadata 剥离 ──► pure[512] 栈缓冲 ──► 批量 RingPush
   │
   ▼
512 KB ring  ◄── PSRAM（heap_caps_malloc MALLOC_CAP_SPIRAM）
   │  RingPop 2048 B
   ▼
decIn 2 KB (PSRAM) ──► esp_audio_simple_dec_process ──► decOut 16 KB (PSRAM)
   │
   ▼
立体声并声道（原地取平均）──► Resampler（48k/44.1k/32k → 16k）
   │
   ▼
pcmOut 8 KB（**内部 RAM**，实时写 I2S 路径）
   │  软件音量 → sOutput->Write()
   ▼
ES8311 / I2S0 @ 16 kHz
```

**单任务、常驻**：`Init()` 里 `xTaskCreatePinnedToCore(RadioWorker, "radioPlay", 10240, nullptr, 2, &sTask, 1)` 只创建一次——优先级 2、绑核 1、栈 10 KB；`RadioWorker` 是 `for(;;)` 永不删除。每趟播放由 `DoPlay(idx, myGen)` 完成并返回结束状态，切台只改 `sWantIndex` + `sGen++` + `xTaskNotifyGive()`。`app_main`/`loop()` 只做初始化与状态维护。

---

## 3. 六个决定性设计

### 3.1 单任务串行直写 —— 这是被对照实验钉死的结论

曾按 `ESP32-MiniWebRadio` / `ESP32-audioI2S` 完整移植「独立音频任务 + PCM 环 + DMA 回调背压」，**三轮全部失败**：

| 尝试 | 结果 |
|---|---|
| 独立输出任务 + 固定延时节流 | PCM 环恒满 24000/24000、net 单调涨、30–45 秒后停播 |
| 加 `TX_DONE` 信号驱动 | 同上，提前停止 |
| 去掉节流、纯阻塞 `Write` | 同上 |
| **对照：烧回稳定版单任务** | **同一台连续 60 秒稳定** |

根因不是某一行写错，而是参考库的整套协同设计（独占 I2S、静态大栈、专用 DSP、大缓冲、硬件解码）在这块板上只搬了壳：ES8311 与小智 TTS 共用 I2S0，双任务并发时 IRAM 掉到约 15 KB，`PlayTask` 创建失败或输出节拍被破坏。

> **移植准则**：只要目标板同样是「共用 I2S + 内部 RAM 紧张」，就从单任务开始，不要先上背压架构。

**单任务 ≠ 每趟新建任务。** 播放任务必须常驻：

```cpp
static void RadioWorker(void*) {
  for (;;) {
    uint32_t myGen = sGen;              // 先读代际
    int idx = sWantIndex;               // 再读目标
    if (idx < 0) { sPlayRun = false; ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)); continue; }
    sWantIndex = -1;
    if (sGen != myGen) continue;        // 期间被切台/停止改写 → 本快照作废
    sStopReq = false;                   // ★ 不清会「刚 PLAYING 就退出、kbps 恒 0」
    sPlayRun = true;
    State end = DoPlay(idx, myGen);
    sPlayRun = false;
    if (sGen != myGen) continue;
    sState = end; sStopReq = false;
    if (end == State::kError && sAutoRetry < 3) { /* 自动跳下一台 */ }
  }
}
```

旧模型每切一台就 `xTaskCreate(10240B 栈)` + 任务自杀，几十次后内部 RAM 碎片化，`xTaskCreate` **永久**返回 `-1`（日志 `[Radio] task create FAILED -1` 连刷），切台彻底哑掉——用户看到的正是「某个台播不出来就卡住，继续切也不响应」。这不是时序问题：重试、稳定期、超时兜底全部无效，只能从任务模型上解决。

### 3.2 重采样：64 位定点相位 + float 系数

演进过程（每一步都是被听感逼出来的）：线性插值 → `double` 多相 sinc → 全局坐标修复 → **Q16.16 定点相位 + float 系数 + 32 taps / 256 phases 的 Blackman-sinc**。

- ESP32-S3 的 FPU **只有单精度**，`double` 是软件模拟。48k→16k 每输出采样 32 次 `double` 乘加 + `floor()` + 64 位除法，慢到跟不上 I2S 的恒定消费 → 断续卡顿。改 float 后快一个数量级。
- 相位用 `uint64_t posQ`（Q16.16），`stepQ = (inRate << 16) / 16000`，整数加法推进，无浮点除法。
- 系数表 `sResTbl[256][32]` 预计算在 PSRAM，按相位查表；抗混叠截止 `fc = 8000 / inRate`。
- 32 抽头环形 `hist`，**写入位置前进一格**即可，不需要每样本搬移 31 次。

### 3.3 内存分层

| 缓冲 | 位置 | 原因 |
|---|---|---|
| 512 KB 网络 ring | PSRAM | 只做「网络→解码」中转，不喂 DMA；放 PSRAM 不挤占 TLS/任务栈所需的内部连续块 |
| `decIn` 2 KB / `decOut` 16 KB / `sResTbl` | PSRAM | 同上 |
| `pcmOut` 8 KB | **内部 RAM** | 直接走 `Write()` → I2S 实时路径，不能放 PSRAM |
| 130 个台的静态表 | 内部 `.bss` 约 5 KB | 小且静态，不影响运行时连续块 |

### 3.4 源类型硬约束

- **HLS / m3u8 不行**：`ngcdn002.cnr.cn` 实测返回 10 秒 `.ts` 分片列表，固件没有 HLS 客户端和 TS 解复用。
- **HTTPS 不行**：内部 SRAM 最大连续块约 31 KB < mbedTLS 所需约 50 KB，握手必失败（这正是开机「加载协议失败，请重试」和 BOOT 后「连接中→待命」的根因）。
- **只接受连续 MP3/AAC 字节流**：`HTTP/1.0`、关掉 `Icy-MetaData` 请求头，避开 `chunked + icy-metaint` 叠加导致块长度解析成 0 的坑（代价：没有 StreamTitle）。
- 130 个源全部实测 `HTTP 200` + `audio/mpeg`。

### 3.5 语音闪避：让喇叭，不让流

小智 `kListening` / `kSpeaking` 时 `SetVoiceBusy(true)`。旧实现在 `PlayTask` 循环开头 `delay + continue`，**彻底停读 TCP** → 服务器因长期无读取断流，小智说完后流已死，状态仍显示「播放中」但 `kbps=0`、永久无声。

正确做法：网络读取、解码、重采样全程照跑，只在 `sOutput->Write()` 之前判断 `sVoiceBusy`，跳过写入并 `CloseOutput()` 让出喇叭；语音结束后自动 `OpenOutput(16000)` 无缝恢复。

---

## 4. 十五轮根因修复全表

| 轮次 | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | 开机「加载协议失败，请重试」 | HTTPS OTA 需要约 50 KB 连续内部 RAM，本板只有约 31 KB | OTA 改 `http://` + 纯 `WiFiClient`；WS 同步改 `ws://`，仅 `wss://` 时挂 `esp_crt_bundle_attach` |
| 1 | 误判「收音机没跑」 | `Serial.printf` 输出不在 COM5（USB-Serial-JTAG），`printf` 才可见 | 全部日志改 `printf` |
| 1 | 播放几秒停止 / kbps=0 | `chunked` 与 `icy-metaint` 叠加，metadata 段与 chunk 边界错位，`strtol` 得 0 误判流结束；kbps 公式多除一次 1000 | HTTP/1.0 + 不请求 ICY；`kbps = sBytes*8/dt` |
| 2 | BOOT 后「连接中→待命」 | `wss://` TLS 握手失败 | 改 `ws://`；**并重新编译烧录**（只改源码不重编不会生效） |
| 2 | 音色异常 | Q16 线性插值相位写反，权重恒 0 → 纯抽取无抗混叠 | 改多相 sinc |
| 3 | 完全无声（`rsN=0`） | 重采样坐标混用：`pos` 全局累加，输出条件用帧内局部 `i`，第一帧后条件永不成立 | 引入全局 `inCount`，统一坐标系 |
| 4 | 卡顿 + 音质差 | `double` 软件模拟太慢；ring 仅 48 KB | 定点相位 + float 系数；ring 加大 |
| 5 | 按播放 0 kb 无声 | voice busy 时停读 TCP 导致流被服务器断开 | 闪避点移到写 I2S 之前 |
| 6 | 双任务架构 30–45 秒停播 | 参考库整套协同设计不适配共用 I2S | **回退单任务**，仅保留零风险改进：ring → 512 KB |
| 7 | 切台响约 1.365 秒后**永久静音** | `posQ` 为 `uint32_t` Q16.16，48 kHz 下 1.365 秒溢出，坐标错位使全部抽头越界 | `posQ`/`inCount` 改 `uint64_t`，坐标运算统一 `int64_t` |
| 8 | 慢放 2 倍、口齿不清 | `dec_info` 在每帧循环内重建，`get_info()` 只第一帧调用，之后 `channel=0`，立体声并声道失效 | `decInfo`/`decChannel`/`rateSet` 提到循环外持久保存 |
| 10 | 一点点卡顿 | 固定 CPU 开销 + 等待粒度 + 开播无水位 | 见 §5 |
| 11 | **某台错误后其他台也报错、放不了** | 全局 `sClient`/`sClientSecure` 被扫描与播放任务共用，失败台的半开连接污染后续 `connect()`；`kError` 粘滞；旧任务退出覆盖新状态；播放中扫描会把状态改成「搜台中」 | 每任务局部 client；播放代际 `sGen`；切台/停止立即清错误；播放中禁扫描 |
| 12 | 电台界面按 BOOT 唤不醒小智 | 唤醒阶段与电台争用共用 ES8311，电台持续 `Write()`；BOOT 回调未复位协议重试额度 | 统一 `WakeAssistant()`：回主菜单 → 停电台释放音频 → 清 busy → 重试额度复位 → `Advance()` |
| 13 | 切一个台后所有台都显示「错误」 | `sGen` 只保护 `sState`，失败分支仍无条件清 `sPlayRun`/`sTask`，`PlaySelected()` 误判旧任务已退 → 新旧任务并发改写解码器/ES8311 | `FinishPlay()` 统一收口，状态写入受代际保护，等待条件改 `sTask` |
| 14 | 换台不重连、一直错误 | ① `PlaySelected()` 同步等 6 秒后 `return`，留下 `sPlayRun=true && sTask!=nullptr`，`Loop()` 恢复条件永不成立；② 每任务各自 malloc/free 三块缓冲 → 内部 RAM 8KB 连续块耗尽 `alloc failed`；③ 创建失败刷新 pending 超时造成 159 行日志刷屏拖死主循环 | 登记式切台 + `Loop()` 串行驱动；缓冲 `Init()` 一次性分配；重试节流 + 不刷新的硬超时 |
| 15 | **某台播不出来就卡住，继续切也不响应** | 每切一台 `xTaskCreate(10240B 栈)` + 任务自杀，内部 RAM 碎片化后连续 10 KB 块凑不出，`xTaskCreate` **永久** `-1`；重试/稳定期/超时兜底全部无效 | 播放任务改**常驻**：`Init()` 创建一次、`DoPlay()` 返回状态、切台只发任务通知（见 §3.1） |
| — | 收音机页与车机页之间空白页 | 对话页 `content_` 开机无子对象（气泡聊天时才动态创建） | 加常驻空状态占位，首条消息时删除；`SwitchPage` 加空目标回退 |

---

## 5. 最后一轮卡顿优化（本版新增，全部为语义等价改进）

严格遵守「不改变任务模型、不改变数据流、不引入新任务/PCM 环/DMA 回调」的边界：

| 优化 | 旧开销 | 新做法 |
|---|---|---|
| `hist` 环形索引 | 48 kHz 下每输入样本搬移 31 个 `int16` ≈ **149 万次/秒** | 写指针 `hp=(hp+1)&31`，历史样本用 `(hp-1-hidx)&31` 定位 |
| ring 块拷贝 | 每字节一次 `%512K` 取模 + 多次 `volatile` 读改写，128 kbps 约 16000 次/秒 | 两段 `memcpy` + 块末统一更新 head/tail/len；网络解析结果先攒 `pure[512]` 再一次性入 ring |
| 空档等待 | `vTaskDelay(pdMS_TO_TICKS(15))`，100 Hz tick 下被取整成 10/20 ms 的固定空档 | `vTaskDelay(1)` |
| 开播预缓冲 | 连接后立即输出，TCP 首包抖动直接变成 underrun | 先攒 8 KB 再开始解码输出，2.5 秒超时强制开始 |
| 网页轮询 | 130 台时每 1.5 秒拼约 7 KB JSON，占用主 loop | `String::reserve(9000)`；首次请求取全量节目单，之后 `?lite=1` 只回状态，轮询 3 秒 |

**等价性验证**（脚本 `verify_radio_math.py`，输出全通过）：

```
hist 环形索引: 输出数 old=6662 new=6662，逐样本最大差值 = 0.000000000  -> 完全等价
ring 块拷贝  : 输出字节一致 = True，head/tail/len 完全一致
48k/44.1k/32k: Q16.16 uint64 溢出周期 ≈ 186 / 202 / 279 年（uint32 仅 1.365 / 1.486 / 2.048 秒）
时长守恒    : 1 秒 48k 立体声 → 并声道 48000 → 重采样 16000 → 播放 1.000 秒
```

> 尚未实机听音确认。若仍有轻微卡顿，剩下的原因是**单任务直写的固有节拍**：每帧「网络读取 + 解码 + 重采样」期间不喂 I2S，靠 `dma_desc_num=4 × dma_frame_num=240`（约 60 ms）的 DMA 缓冲掩盖。彻底消除需要独立输出任务，但本板已被证明不可行。可尝试的下一步只有调大 `dma_desc_num`（会同时影响小智 TTS，需谨慎评估）或降低 UI 任务在同核的抢占。

---

## 6. 关键数学（移植时务必复算）

**相位溢出周期**
```
stepQ   = (inRate << 16) / 16000
周期(s) = 2^N / (stepQ × 16000)
  48 kHz, N=32 → 1.365 s    ← 切台响一下就静音的元凶
  44.1 kHz      → 1.486 s
  32 kHz        → 2.048 s
  48 kHz, N=64 → 约 186 年  ← 安全
```

**时长守恒（慢放 bug 的判据）**
```
1 秒 48 kHz 立体声 = 96000 个交错采样
并声道            = 48000 个单声道采样
重采样到 16 kHz   = 48000 × 16000/48000 = 16000 个采样
以 16 kHz 播放    = 1.000 秒  ✔
若漏掉并声道      = 32000 个采样 → 2.000 秒  ← 正好慢放 2 倍
```

---

## 7. 硬件红线（ESP32-S3-WROOM-1-N16R8）

| 约束 | 事实 | 违反后果 |
|---|---|---|
| GPIO 26~32 | 封装内 Quad Flash | 用作 GPIO 会导致 Flash 失效、无法启动 |
| GPIO 33~37 | 封装内 **Octal PSRAM**；模组引出的 IO35/36/37 已连 PSRAM | 用了必挂 |
| 0/3/45/46 | strapping（45 弱下拉=0 → VDD_SPI 3.3 V） | 复用冲突 / 启动电平错 |
| 19/20、43/44、39~42 | USB、UART0、JTAG | 下载/调试冲突 |
| 供电 | 3.0~3.6 V，推荐 3.3 V / ≥500 mA | 射频发射时欠压复位 |
| Flash / PSRAM | 16 MB Quad（≤80 MHz）/ 8 MB **Octal** | PSRAM 按 Quad 配会初始化失败 |
| 温度 | R8 系列 −40~65 °C | 超规格不稳定 |

**仍生效的勘误**：ADC-183（ADC2 勿用 DMA/连续模式）、TOUCH-100（丢弃前两帧 raw data）、USBOTG-4289（早期批次下载优先 USB-Serial-JTAG / UART0）。本模块不直接触碰这三项，但下载方式据此选择 USB-Serial-JTAG（COM5）。

---

## 8. 移植到新项目的步骤

1. **拷贝实现**：`assets/web_radio_reference.h` → 目标工程，改 include 路径（`audio_device_es8311.h`、`esp_audio_simple_dec.h` 等）。
2. **接输出设备**：`web_radio::Init(输出设备指针)`，该对象需实现 `OpenOutput(rate)` / `CloseOutput()` / `Write(int16_t*, size_t)`；输出采样率固定 16 kHz。
3. **注册解码器**：播放前必须 `esp_mp3_dec_register()`（幂等），AAC 兜底再 `esp_aac_dec_register()`。漏掉这步 `esp_audio_simple_dec_open()` 必然失败。
4. **接控制入口**：网页 `/radio` + `/radio/api` + `/radio/ctl`（`t=` 选台 / `c=` 命令 / `v=` 音量）、MCP 工具 `self.radio.*`、板载 A/B 键、LCD 页。短按用 `BUTTON_SINGLE_CLICK`（`BUTTON_PRESS_DOWN` 会被长按误触发）；C 回调必须是**无捕获函数指针**。
5. **接语音闪避**：在语音状态机的 `Listening`/`Speaking` → `SetVoiceBusy(true)`，`Idle`/`Standby` → `false`。
6. **导入节目单**：`assets/stations.csv` → `kBuiltinUrls[]` / `kBuiltinNames[]`；`kMaxStations` 要 ≥ 台数 + 余量。
7. **编译烧录**：
   ```
   cp sketch/src/main.cpp .build_radio/main.cpp     # Aily builder 编译的是预处理副本，不同步会编旧代码
   export PATH=".../esp-x32@14.2.0/bin:.../esptool_py@5.3.1:$PATH"
   cd .build_radio && ninja
   esptool.exe --chip esp32s3 --port COM5 --baud 460800 \
     write_flash -z --flash_mode dio --flash_freq 40m --flash_size 16MB \
     0x0 main.bootloader.bin 0x8000 main.partitions.bin 0xe000 boot_app0.bin 0x10000 main.bin
   ```
   `web_radio.h` 是头文件，改动会触发依赖重编；`main.cpp` 必须手动同步副本。
   若烧录中途串口掉线（USB 重枚举），等几秒让端口释放后降波特率重试，不要连续强试。

---

## 9. 验证清单（**必须实际听音**）

历次教训里最贵的一条：**「状态显示播放中 + kbps 正常 + 无崩溃」不等于有声音**。第七轮的永久静音就是这样藏了很多轮。

- [ ] 上电后放任意台，**连续听 ≥ 60 秒**不静音、不慢放、不变调
- [ ] 切 3~5 个不同码率/采样率的台（32k/44.1k/48k），每个都听 ≥ 10 秒
- [ ] 小智唤醒说话，确认语音期间电台让路、说完后**无缝恢复出声**（不能 0 kb）
- [ ] 长按 A/B 调系统音量有反馈；短按切台不误触发
- [ ] 网页 `/radio` 首次加载能列出全部 130 台，点选能播放
- [ ] **连续快切 15 次（0.9 秒间隔，含连不上的台）仍能出声**；串口 `task create FAILED` 必须为 0
- [ ] 切到一个慢/无效台：1~4 秒内自动跳下一台或回「停止」；再切任意可用台立即出声
- [ ] BOOT 唤醒后电台回「停止」且不被自动重开；随后再选台仍能出声
- [ ] 无重启、无 canary、无 `decoder open failed` / `alloc failed` / `task create FAILED`
- [ ] 跑 `scripts/verify_radio_math.py` 复算溢出周期与时长守恒

---

## 10. 已知限制

- 不支持 HLS/m3u8、不支持 HTTPS 源（内存与解复用限制）；央广/CRI 官方源只能换成蜻蜓直连替代。
- 去掉了 `Icy-MetaData` 请求头，没有 StreamTitle 显示。
- OTA 与 WebSocket 走明文 `http://` / `ws://`，**Authorization token 会透传**，仅限本地/实验环境；量产应换回 TLS 并解决内部连续 RAM 问题。
- 单任务直写存在固有节拍间隙，极端网络抖动下仍可能轻微卡顿（见 §5 说明）。
- 播放任务常驻后占用 10 KB 栈 + 若干固定缓冲，不再回收；这是为消除任务创建失败而付的固定代价。
- 130 个台里只有前 20 个会在「搜台」时探测，其余标记为默认可用（都经过离线实测）。

---

## 11. 导出物清单

| 文件 | 用途 |
|---|---|
| `radio-success-analysis.md` | 本文档：成功原因 + 移植方案 |
| `radio_playlist.md` | 130 台完整节目单（人读，含 CH / 索引 / 名称 / ID） |
| `radio_stations.csv` | 130 台节目单（机器可读，含完整 URL，可直接导入其他项目） |
| `qingting_stations.md` | 123 个蜻蜓实测可用源清单及判定标准 |
| `esp32s3-http-radio.zip` | **可安装 Skill 包**：SKILL.md + references + assets + scripts |
| `radio-porting-kit.zip` | 完整移植包：以上全部 + 技能包目录 + 参考实现头文件 |
| `radio-standalone/`（本包） | **独立可移植包**：`src/web_radio.h` + ES8311 补丁 + 8 份文档 + 电台表，不含固件，专供其他工程使用 |


---

## 12. 第十二轮补充：错误隔离、按键交互、小智完全控制

### 12.1 错误传染的修复（移植时务必照搬）

| 问题 | 修复 |
|---|---|
| 全局 `static WiFiClient sClient; static WiFiClientSecure sClientSecure;` 被 `ProbeStation()`（扫描任务）与 `PlayTask()`（播放任务）共用，某台失败留下的半开连接让后续所有 `connect()` 失败 | 每个任务内各自声明局部 `WiFiClient client; WiFiClientSecure secure;`，任务结束自动析构关闭 |
| `kError` 状态粘滞，切到好台仍显示错误 | `PlaySelected()` 开头 `sGen++; sState = kBuffering;`；`Stop()` 同样清错误 |
| 旧任务退出时回写状态，覆盖刚启动的新任务 | 引入播放代际 `sGen`，`PlayTask` 记录 `myGen`，所有状态写入判断 `sGen == myGen` |
| 播放中点「搜台」，`ScanTask` 把状态改成「搜台中」且争用网络 | `StartScan()` 在 `kPlaying`/`kBuffering` 时直接返回 |

### 12.2 按键与唤醒

- **连按两次 A/B** = 收音机暂停/继续（`BUTTON_DOUBLE_CLICK` → `web_radio::Toggle()`）。库里 `repeat==1` 发单击、`repeat==2` 发双击，互斥，不会顺带切台。
- 短按 `BUTTON_SINGLE_CLICK`、双击 `BUTTON_DOUBLE_CLICK`、长按 `LONG_PRESS_START`+`HOLD` 三者共存。
- **BOOT 返回主菜单 / 唤醒小智**：统一 `WakeAssistant()` —— 切回 `kDashboard`、若电台在播放则 `Stop()` 释放 TCP/解码器/I2S、`SetVoiceBusy(false)`、`g_protocol_retry_left=8`、`Advance()`。BOOT 键、网页 `/cmd?k=wake`、MCP `self.system.wake` 共用。
  > 之前在收音机页按 BOOT 唤不醒小智，就是因为电台仍持续占用共用 ES8311；只调 `Advance()` 不够。

### 12.3 小智完全控制（35 个 MCP 工具）

| 分类 | 工具 |
|---|---|
| 电机 | `go_forward` / `go_back` / `turn_left` / `turn_right` / `stop` / `set_speed` / `set_steering` / **`vector`** |
| 收音机 | `play` / `stop` / `next` / `prev` / `scan` / `set_volume` / `toggle` / `get_status` / `get_stations` / `play_by_name` |
| 屏幕 | `set_page` / `get_page` / `set_brightness` / `get_brightness` |
| 音量 / LED | `self.audio_speaker.set_volume` / `get_volume`、`self.led.set` / `get` |
| 网络 | `set_wifi` / `set_hotspot` / `get_status` |
| 系统 | `get_car_status` / `get_status` / **`get_diag`** / **`wake`** / **`clear_wifi`** / `reboot` |

本轮关键修正：
- `self.radio.play` 的 `index.max` 从 **31 改为 129**（130 台后小智原本点不到第 32 台以后）。
- `self.radio.get_stations` 从「只返回前 20 台」改为支持 `offset`/`limit` 分页，可遍历全部 130 台。
- 新增 `self.system.wake` / `clear_wifi` / `get_diag` / `self.motor.vector`，把网页 `/cmd` 已有的能力全部开放给小智。
- 注意：`motor` 命名空间**没有** `SteerCenter()`，x 在中间区间时保持当前角度即可。

**扩容节目单后必须同步 MCP 参数上限**，否则「完全控制」名不副实。

---

## 13. 第十五轮补充：播放任务常驻（切台卡死的终极修复）

### 13.1 现象与根因

用户报：**切到某个「无法马上播放」的频道就卡住，继续切也不再响应。**

串口现场：

```text
[Radio] switch -> 12 (gen=39)
[Radio] task create FAILED -1, retry
[Radio] task create FAILED -1, retry
[Radio] pending switch timed out, drop
[Radio] watchdog: clear sticky state -> IDLE
```

`xTaskCreatePinnedToCore` **永久**返回 `-1`。旧模型每切一台就创建一个 10240 B 栈的播放任务、跑完自杀，几十次后内部 RAM 被切成碎片，**连续 10 KB 块再也凑不出来**。前十四轮加的「稳定期 120 ms」「重试」「4 秒兜底」全在给错误的任务模型打补丁——限制在堆碎片，不在调度时序。

### 13.2 改法

| 项 | 旧 | 新 |
|---|---|---|
| 任务生命周期 | 每切一台 `xTaskCreate` + 任务自杀 | `Init()` 创建一次，`for(;;)` 永不删除 |
| 切台 | 登记 pending，`Loop()` 决定何时建任务 | `sGen++` + `sWantIndex=台号` + `xTaskNotifyGive()` |
| 每趟结束 | `FinishPlay()` 写状态 + `vTaskDelete` | `DoPlay()` 返回 `State`，worker 代际匹配时统一写回 |
| `Loop()` | 整套状态机驱动（等旧任务/稳定期/重试/兜底） | 只做粘滞状态看护 + worker 未创建时重试 |
| 删除 | — | `FinishPlay`、`sPendingIndex/sPendingSinceMs/sIdleSinceMs/sLastTryMs/sLastFailLogMs`、全部建任务重试代码 |

### 13.3 四个必踩的坑

1. **worker 开播前必须 `sStopReq = false`**。`PlaySelected()` 置的 true 若不清，`while (... && !sStopReq && ...)` 首轮就不成立 → 刚打印 `>>> PLAYING` 就 `loop exit`，现象是「切台后 kbps 恒 0、无声」。判据：日志里所有 `loop exit` 都是 `sStopReq=1`。
2. **取快照先 `sGen` 再 `sWantIndex`，末尾二次校验 `sGen != myGen → continue`**。反了会让 `Stop()` 刚置的 `-1` 被旧台号覆盖。
3. **`Stop()` 必须 `sGen++` 在前、`sWantIndex = -1` 在后**，否则出现「按了停止又响一声」。
4. **`DoPlay()` 只 `return State`**，不写 `sState`、不 `vTaskDelete`；状态机只有 worker 一个写入者。

### 13.4 实机回归

| 场景 | 结果 |
|---|---|
| 单台长播 20 秒 | 播放中，kbps 122 / 76 / 77 / 151 / 147 |
| 快切 15 次（0.9 秒间隔，含连不上的台） | 仍播放中，kbps 51，不卡不停 |
| 静置 9 秒 | kbps 171 / 66 / 63，持续出声 |
| 卡住后再切 | 正常切换并出声 |
| 曾卡在「连接中」的 14 号台 | 1 秒内播放中，kbps 167 |
| BOOT 唤醒 | 1 秒内回「停止」，kbps 归 0，不被自动重开 |

`task create FAILED` = **0**，`alloc failed` = **0**，崩溃/断言 = **0**。

**最终固件**：`main.bin` 5,216,160 B（2026-11-22 21:30:55），SHA256 `e0497706f2d313a74808f9ec52e743026fcc25e3ebc576386ff702d6a0bea0d3`，COM5 460800 全片烧录 `Hash of data verified.`；`web_radio.h` 59,278 B / 1,129 行。

> **教训**：RTOS 里凡是「高频生命周期的短任务」，都该改成常驻 + 通知。反复 create/delete 10 KB 栈在 ESP32-S3 上必然碎片化，这类问题加多少重试都救不回来。

