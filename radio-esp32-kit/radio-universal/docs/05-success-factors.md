> **阅读说明（通用版）**：本文原始写作语境是 ESP32-S3 + ES8311（16 kHz、有 PSRAM）。
> 其中**结构性结论**（单任务串行、播放任务常驻、代际隔离、定时接收、累积写 I2S）
> 对所有 ESP32 芯片都成立，是这套代码能稳定运行的根本原因。
> 但文中出现的**具体数值**（ring 512 KB、预缓冲 24 KB、栈 12288、优先级 6、DMA 480）
> 是按 S3 的内存与主频标定的：换到无 PSRAM 或单核芯片时，请以
> `radio_config.h` 的自动规划值和 `docs/02-portability-matrix.md` 的预算表为准。
> 卡顿类问题的排查顺序见 `docs/01-stutter-playbook.md`。

---

# 成功要素与十五轮根因修复

基准工程：`movecar_114766`（AI-VOX3 V1.2 / ESP32-S3-WROOM-1-N16R8 / ES8311），2026-11-22 最终版。

## 1. 最终数据流

```
HTTP/1.0 GET（不请求 Icy-MetaData）→ WiFiClient 每次读 ≤512 B
  → chunked 解帧 / ICY metadata 剥离 → pure[512] 栈缓冲 → 批量 RingPush
  → 512 KB ring（PSRAM）
  → RingPop 2048 B → decIn 2 KB（PSRAM）
  → esp_audio_simple_dec_process → decOut 16 KB（PSRAM）
  → 立体声并声道 → Resampler（Q16.16 定点相位 + float 多相 sinc，32 taps / 256 phases）
  → pcmOut 8 KB（内部 RAM）→ 软件音量 → sOutput->Write() → ES8311 @ 16 kHz
```

播放任务 `RadioWorker`：**常驻**，`Init()` 创建一次，优先级 6、绑核 1、栈 12288，`for(;;)` 永不删除。
每趟播放由 `DoPlay(idx, myGen)` 完成（返回结束状态），切台只改 `sWantIndex` + `sGen++` + `xTaskNotifyGive()`。
`loop()` 只做初始化与 `Loop()` 状态维护，不含死循环。

## 2. 六个决定性设计

### 2.1 单任务串行直写

参考 `ESP32-MiniWebRadio` / `ESP32-audioI2S`（704 KB 输入缓冲、18000 B 解码帧、PSRAM PCM 环、`Ofast`、独立音频任务 + DMA 回调、esp_dsp）完整移植双任务背压架构，三轮尝试全部失败：PCM 恒满 24000/24000、net 单调涨、30~45 秒停播；对照实验烧回单任务版，同一台连续 60 秒稳定。

原因：参考库是「独占 I2S + 静态大栈 + 专用 DSP + 大缓冲」整套协同设计；本板 ES8311 与小智 TTS 共用 I2S0，双任务并发时 IRAM 掉到约 15 KB。**只搬壳必挂。**

结论：共用 I2S + 内部 RAM 紧张的板子，从单任务开始，不要先上背压。仅采纳零风险改进（ring 48 KB → 96 KB → 512 KB，放 PSRAM）。

**单任务不等于每趟新建任务。** 播放任务必须常驻：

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

每切一台 `xTaskCreate(10240B)` + 任务自杀的旧模型，几十次后内部 RAM 碎片化，`xTaskCreate` 会**永久**返回 `-1`（`[Radio] task create FAILED -1` 连刷），切台彻底哑掉。这不是时序问题，重试/稳定期/超时兜底都无效。

### 2.2 64 位定点相位 + float 系数重采样

演进：线性插值 → `double` 多相 sinc → 全局坐标修复 → Q16.16 定点相位 + float 系数 + 32 taps / 256 phases Blackman-sinc。

- ESP32-S3 FPU 只有单精度，`double` 是软件模拟；48k→16k 每输出采样 32 次 `double` 乘加 + `floor()` + 64 位除法，慢到跟不上 I2S → 断续卡顿。
- `stepQ = (inRate << 16) / 16000`，`posQ` 用 `uint64_t` 整数累加，无浮点除法。
- 系数表 `sResTbl[256][32]` 预计算在 PSRAM；抗混叠截止 `fc = 8000 / inRate`，逐相位归一化。
- `hist` 环形索引：写指针 `hp=(hp+1)&31`，历史样本 `(hp-1-hidx)&31`；省掉 48 kHz 下约 149 万次/秒的数组搬移。
- `sinf`/`cosf` + 常量 `kPi`，避开 Arduino 的 `PI` 宏冲突。

### 2.3 内存分层

| 缓冲 | 位置 | 理由 |
|---|---|---|
| 512 KB 网络 ring、decIn、decOut、sResTbl | PSRAM | 中转/查表数据，不喂 DMA；不挤占内部连续块 |
| pcmOut 8 KB | 内部 RAM | 直接走 `Write()` → I2S 实时路径 |
| 130 台静态表 | 内部 `.bss` 约 5 KB | 静态分配，不影响运行时连续块 |

内部 SRAM 239 KB、最大连续块约 31 KB；mbedTLS 握手需约 50 KB 连续内部 RAM，这是所有明文改动的物理根因。

### 2.4 只接受 HTTP 明文直连 MP3/AAC

- HTTP/1.0 + 不请求 `Icy-MetaData`：避开 `chunked` 与 `icy-metaint` 叠加时 metadata 段与 chunk 边界错位、`strtol` 得 0 误判流结束（实测 raw line=`000`）。代价是没有 StreamTitle。
- 响应非 200（含 3xx）直接判失败，避免把错误页当音频喂给解码器。
- HLS/m3u8 返回 10 秒 `.ts` 分片列表，没有 HLS 客户端与 TS 解复用；HTTPS 建不了 TLS。

### 2.5 语音闪避不停流

`SetVoiceBusy(true)` 时网络读取、解码、重采样照常跑，只在 `sOutput->Write()` 前跳过并 `CloseOutput()` 让出喇叭；`false` 时自动 `OpenOutput(16000)` 恢复。旧实现在循环开头 `delay + continue` 停读 TCP，服务器断流后永久 0 kb。

### 2.6 解码信息循环外持久保存

`decInfo` / `decChannel` / `rateSet` 必须在 `DoPlay()` 的播放循环外声明，第一帧 `esp_audio_simple_dec_get_info()` 取一次后全程复用。

## 3. 十五轮根因修复表

| 轮次 | 现象 | 根因 | 修复 | 验证方式 |
|---|---|---|---|---|
| 1 | 开机「加载协议失败，请重试」 | HTTPS OTA 的 TLS 需约 50 KB 连续内部 RAM，本板仅约 31 KB | OTA 改 `http://` + `WiFiClient`；WS 改 `ws://`，仅 `wss://` 挂 `esp_crt_bundle_attach` | OTA 200 → OnLoadProtocol → Standby |
| 1 | 误判收音机没跑 | `Serial.printf` 不在 COM5（USB-Serial-JTAG） | 全部日志改 `printf` | 串口可见 `[Radio]` 日志 |
| 1 | 播放几秒停 / kbps=0 | chunked+ICY 叠加解析出错；kbps 公式多除 1000 | HTTP/1.0 去 ICY 头；`kbps=sBytes*8/dt` | 状态持续播放中、kbps 86 |
| 2 | BOOT「连接中→待命」 | `wss://` TLS 失败；且只改源码未重编 | 改 `ws://` 并重新 ninja + 烧录 | WS CONNECTED → hello → MCP → Listening |
| 2 | 音色异常 | Q16 线性插值相位写反，权重恒 0，纯抽取无抗混叠 | 改多相 sinc | Python 仿真幅度保持 |
| 3 | 完全无声 `rsN=0` | 重采样坐标混用：全局 `pos` vs 帧内局部 `i` | 引入全局 `inCount`，统一 `int64_t` 坐标 | `rsN=768`、pk 动态 |
| 4 | 卡顿 + 音质差 | `double` 软件模拟太慢；ring 48 KB 偏小 | 定点相位 + float 系数；ring 加大 | 连续 40 秒、多码率台稳定 |
| 5 | 按播放 0 kb 无声 | voice busy 停读 TCP → 服务器断流 | 闪避点移到写 I2S 之前 | voice=1 时 kbps 非零，恢复无缝 |
| 6 | 双任务 30~45 秒停播 | 参考库整套协同设计不适配 | 回退单任务，仅留 512 KB ring | 对照实验 60 秒稳定 |
| 7 | 切台响约 1.365 s 后永久静音 | `posQ` 为 `uint32_t` Q16.16，溢出后坐标错位、抽头全越界 | 改 `uint64_t`，坐标统一 `int64_t` | 模拟 12.5 秒零静音、gap 恒 15 |
| 8 | 慢放 2 倍、口齿不清 | `info` 每帧重建，`channel=0`，立体声并声道失效 | `decInfo`/`decChannel` 提到循环外 | 1 秒音频播放 1.000 秒 |
| 9 | 长按/短按冲突、C 回调编译失败 | `BUTTON_PRESS_DOWN` 按下即触发；带捕获 lambda 不能转 C 函数指针 | 短按改 `BUTTON_SINGLE_CLICK`；回调改全局无捕获函数 | 编译通过 |
| 10 | 一点点卡顿 | 固定 CPU 开销、等待粒度、开播无水位 | hist 环形索引、ring 块拷贝、`vTaskDelay(1)`、8 KB 预缓冲、网页 lite 轮询 | 逐样本等价 + 字节一致验证 |
| 11 | **某台错误后其他台也报错/无法播放** | 全局 `sClient`/`sClientSecure` 被扫描任务与播放任务共用，失败台的半开连接污染后续 `connect()`；`kError` 状态粘滞；`ScanTask` 会把 `sState` 改成 `kScanning` 覆盖播放状态 | 每个任务各持局部 client；引入播放代际 `sGen`（旧任务不得回写新状态）；`PlaySelected`/`Stop` 立即清 `kError`；播放中禁止启动扫描 | 编译通过，待实机切错台验证 |
| 12 | 电台界面按 BOOT 唤不醒小智 | 唤醒阶段需与电台争用共用 ES8311，电台持续 `Write()`；且 BOOT 回调未重置协议重试额度 | 统一 `WakeAssistant()`：回主菜单 + 停止电台释放音频 + `SetVoiceBusy(false)` + 重试额度复位 + `Advance()`；BOOT / `/cmd?k=wake` / MCP 共用 | 编译烧录通过，待实机验证 |
| 13 | 切一个台后所有台都显示「错误」 | `sGen` 只保护了 `sState`，失败分支仍无条件清 `sPlayRun`/`sTask`，`PlaySelected` 误判旧任务已退出 → 新旧任务并发 | `FinishPlay()` 统一收口；等待条件改 `sTask`；`Loop()` 看护清粘滞 | 实机验证仍复现 → 进入第 14 轮 |
| 14 | 换台不重连、一直错误 | ① `PlaySelected` 同步等 6 秒后 `return`，留下 `sPlayRun=true && sTask!=nullptr`；② 每任务 malloc/free 三块缓冲导致 `alloc failed`；③ 创建失败刷新 pending 超时造成 159 行日志刷屏 | 登记式切台 + `Loop()` 串行驱动；缓冲 `Init()` 一次性分配；重试节流 + 不刷新的硬超时 | 连切 7 次正常出声，压力下仍偶发 `task create FAILED -1` |
| 15 | **某台播不出来就卡住，继续切也不响应** | 每切一台 `xTaskCreate(10240B 栈)` + 任务自杀，内部 RAM 碎片化后连续 10 KB 块凑不出，`xTaskCreate` 永久 `-1` | 播放任务改**常驻**：`Init()` 创建一次、`DoPlay()` 返回状态、切台只发任务通知 | 连切 15 次仍播放、`task create FAILED` = 0 |
| — | 页面间空白页 | 对话页 `content_` 开机无子对象 | 常驻空状态占位 + `SwitchPage` 空目标回退 | 翻页无全白 |

## 4. 关键数学

```
相位溢出周期 = 2^N / (stepQ × 16000),  stepQ = (inRate << 16) / 16000
  N=32: 48k → 1.365 s | 44.1k → 1.486 s | 32k → 2.048 s   ← 永久静音元凶
  N=64: 48k → 约 186 年 | 44.1k → 202 年 | 32k → 279 年   ← 安全

时长守恒：
  1 s @ 48 kHz 立体声 = 96000 交错采样
  并声道 = 48000 单声道采样
  重采样 16 kHz = 16000 采样 → 播放 1.000 s ✔
  漏并声道 = 32000 采样 → 播放 2.000 s（慢放 2 倍）
```

## 5. 最后一轮卡顿优化（等价性已验证）

| 优化 | 旧开销 | 新做法 |
|---|---|---|
| hist 环形索引 | 149 万次/秒 int16 搬移 | 写指针 + 位与回绕 |
| ring 块拷贝 | 16000 次/秒取模 + volatile 读改写 | 两段 memcpy + 块末统一更新；`pure[512]` 攒批 |
| 空档等待 | 固定 15 ms（100 Hz tick 下取整成 10/20 ms） | `vTaskDelay(1)` |
| 开播预缓冲 | 连接即输出，首包抖动 = underrun | 攒 8 KB 再解码，2.5 s 超时强制开始 |
| 网页轮询 | 130 台每 1.5 s 拼约 7 KB JSON | `reserve(9000)` + 首次全量、之后 `?lite=1` 只回状态、3 s 轮询 |

剩余固有瓶颈：单任务每帧「网络读取 + 解码 + 重采样」期间不喂 I2S，靠 `dma_desc_num=4 × dma_frame_num=480`（30 ms/描述符，共约 120 ms）DMA 缓冲掩盖。彻底消除需独立输出任务，但本板已证伪。


## 6. 第十二轮补充：错误隔离与交互修复

### 6.1 连接与状态隔离（务必照搬）

- **不要全局复用 `WiFiClient`**。`ProbeStation()`（扫描任务）与播放任务（现为常驻 `RadioWorker` 内的 `DoPlay()`）曾共用同一个静态对象；某台连接失败留下的半开连接会让后续所有 `connect()` 失败。改为局部声明 `WiFiClient client; WiFiClientSecure secure;`，生命周期随本趟播放结束自动关闭。
- **状态代际 `sGen`**：`RadioWorker` 取请求快照时记录 `myGen = sGen`；`PlaySelected()`/`Stop()` 递增 `sGen`。`DoPlay()` 内的 `sState = kBuffering/kPlaying` 与 worker 的状态回写都要判断 `sGen == myGen`，否则旧一趟退出会覆盖新一趟的 `kBuffering`/`kPlaying`。
- **切台立即清错误**：`PlaySelected()` 里 `sGen++; sState = kBuffering;`，`kError` 不得粘滞到新台。
- **播放/缓冲中禁止启动扫描**：`ScanTask` 开头会把 `sState` 改成 `kScanning`，覆盖播放状态。

### 6.1b 播放任务常驻（第十五轮，取代「按需创建」）

```cpp
// Init()：只创建一次
xTaskCreatePinnedToCore(RadioWorker, "radioPlay", 12288, nullptr, 6, &sTask, 1);

// 切台：只登记 + 唤醒，零分配零回收
inline void PlaySelected(int index) {
  sIndex = index;
  sAutoRetry = 0;
  sGen++;                    // 让当前这趟收尾
  sStopReq = true;
  sWantIndex = sIndex;
  sState = State::kBuffering;
  if (sTask) xTaskNotifyGive(sTask);
}
```

四条硬规则：

1. **worker 开播前必须 `sStopReq = false`**。`PlaySelected()` 置的 true 若不清，`while (... && !sStopReq && ...)` 首轮就不成立 → 刚打印 `>>> PLAYING` 就 `loop exit`，现象是「切台后 kbps 恒 0、无声」。判据：日志里所有 `loop exit` 都是 `sStopReq=1`。
2. **取快照先 `sGen` 再 `sWantIndex`，末尾二次校验 `sGen != myGen → continue`**。
3. **`Stop()` 必须 `sGen++` 在前、`sWantIndex = -1` 在后**，配合二次校验才能真取消；反了会「按了停止又响一声」。
4. **`DoPlay()` 只 `return State`，不写 `sState`、不 `vTaskDelete`**；状态机只有 worker 一个写入者。

`Loop()` 退化为纯看护：粘滞 `kError`/`kBuffering` 且 `!sPlayRun` 持续 1 秒回 `kIdle`；worker 未创建成功时每 2 秒重试。

### 6.2 按键与唤醒

- 连按两次 A/B = 收音机暂停/继续，注册 `BUTTON_DOUBLE_CLICK`；库里 `repeat==1` 发单击、`repeat==2` 发双击，两者互斥，不会顺带切台。
- 短按 `BUTTON_SINGLE_CLICK`、长按 `LONG_PRESS_START`+`HOLD`、双击 `DOUBLE_CLICK` 三者共存。
- **BOOT 唤醒必须释放音频链路**：`WakeAssistant()` 统一处理（回主菜单 → 若电台在播放则 `Stop()` → `SetVoiceBusy(false)` → `g_protocol_retry_left=8` → `Advance()`）。BOOT 键、网页 `/cmd?k=wake`、MCP `self.system.wake` 共用同一入口。

### 6.3 小智完全控制（35 个 MCP 工具）

补齐网页 `/cmd` 已有但小智此前无法调用的能力：`self.system.wake`、`self.system.clear_wifi`、`self.system.get_diag`、`self.motor.vector`。

关键修正：
- `self.radio.play` 的 `index` 上限从 31 改为 **129**（130 台后小智原本点不到第 32 台以后）。
- `self.radio.get_stations` 从「只返回前 20 台」改为支持 `offset`/`limit` 分页，可遍历全部 130 台。
- 注意 `motor` 命名空间没有 `SteerCenter()`；x 在中间区间时保持当前角度（不调用任何转向函数），与网页 `/cmd?k=vec` 一致。

## 7. 第十六轮：卡顿的输出侧修复（`underrun=0` 仍卡顿）

判断卡顿要先有客观指标，别凭听感调参：

```cpp
// primed 之后 ring 见底且无可解码数据 → DMA 播完被 auto_clear 填 0，听感断一下
if (primed && !sVoiceBusy && sRingLen < 1024) { sUnderrun++; }
```

实测 `underrun = 0` 却仍有轻微卡顿 → 问题不在缓冲深度，在**输出粒度与调度**：

| 项 | 旧 | 新 | 原因 |
|---|---|---|---|
| 单次 `Write()` 样本数 | 约 170（10.6 ms） | 累积到 480（30 ms） | DMA 描述符是 30 ms，一次写不够一个描述符，DMA 长期半空 |
| 预缓冲 | 8 KB（约 1 s） | 24 KB（约 3 s） | 蜻蜓源是突发式推送，1 s 缓冲被打穿 |
| `radioPlay` 优先级 | 2 | 6 | WiFi(23)/LVGL/WebServer 抢占解码与写节奏 |
| `dma_frame_num` | 240（15 ms/描述符，共 60 ms） | 480（30 ms，共 120 ms） | 给突发推送更多余量，+4 KB 内部 RAM |
| 网络每轮读取 | 512 B | 1 KB | 每轮仅推进 10 ms 音频时，循环开销占比过高 |

另：`sBytes` 必须 `volatile`（`Loop()` 每秒清零与 `DoPlay` 累加竞态会让 kbps 假性归零）。

**关键认知**：`kbps=0` 不等于断流。`Write()` 阻塞回压期间不读 socket，下一秒批量读走，统计窗口里就出现 0。判断真卡顿只看 `underrun` 计数。

若 `underrun` 仍为 0 而听感不佳，只剩两条路：预缓冲加到 48~64 KB（起播变慢），或换推送节奏更稳的低码率源。
