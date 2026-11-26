# 反模式清单：已被实机证伪的做法

本文件记录「看起来更专业、实际会翻车」的方案。移植时如果产生「要不要重写架构」的念头，先读这里。

## 1. 架构类

### 1.1 独立输出任务 + PCM 环 + DMA 回调背压 ❌

三轮尝试（固定延时节流 / `TX_DONE` 信号 / 纯阻塞 `Write` 无节流）全部表现为：PCM 环恒满 24000/24000、net 单调涨、30~45 秒后停播。对照实验：烧回单任务版，同一台连续 60 秒稳定。

失败原因不是某一行，而是整套前提不成立：
- 参考库（ESP32-audioI2S / MiniWebRadio）独占 I2S、静态大栈、专用 DSP、大缓冲协同；本板 ES8311 与小智 TTS **共用 I2S0**。
- 48 KB PCM 放内部 RAM 时 IRAM 剩 6 KB，`PlayTask` 创建失败（-1）；改放 PSRAM 后输出节拍被破坏；双任务并发时 IRAM 掉到约 15 KB。
- 与语音闪避状态机叠加后并发风险不可控。

**替代方案**：单任务串行直写 + 大 PSRAM 网络 ring + 语义等价的 CPU 优化（hist 环形索引、ring 块拷贝、开播预缓冲）。

### 1.2 用 `double` 做重采样乘加 ❌

ESP32-S3 硬件 FPU 只有单精度，`double` 由编译器软件模拟。48k→16k 每输出采样 32 次 `double` 乘加 + `floor()` + 64 位除法，跟不上 I2S 恒定消费 → 断续卡顿。用 Q16.16 整数相位 + `float` 系数表。

### 1.3 线性插值重采样 ❌

相位方向写反时权重恒 0，退化成纯抽取、无抗混叠 → 混叠失真、音色异常。即使写对，抗混叠也不足。用 32 taps / 256 phases 的 Blackman-sinc。

### 1.4 每帧重建解码信息结构体 ❌

```cpp
// 错误：info 在循环内，get_info 只第一帧调用，之后 channel=0
if (out.decoded_size > 0) {
  esp_audio_simple_dec_info_t info = {};
  if (!rateSet && get_info(dec, &info) == OK) { ... }
  int ch = (rateSet && info.channel >= 2) ? 2 : 1;
}
```
结果：48 kHz 立体声不并声道 → 慢放 2 倍、口齿不清。把 `decInfo` / `decChannel` / `rateSet` 提到循环外。

### 1.5 32 位相位累加器 ❌

`uint32_t posQ`（Q16.16）在 48 kHz 下 1.365 秒溢出，溢出瞬间整数位置从 65535 跳回 0，与全局计数 `gi` 错位，所有抽头索引越界 → 输出恒 0 且**永不恢复**，只有切台 `reset()` 能再响 1.365 秒。必须 `uint64_t` + `int64_t` 坐标。

### 1.6 帧内局部坐标与全局相位混用 ❌

`pos` 全局累加但输出条件用每帧从 0 重计的 `i`，第一帧后 `pos+kHalf <= i+1` 恒不成立 → `rsN=0` 完全无声。统一用 `inCount` 全局坐标。

## 2. 源与协议类

### 2.1 官方 m3u8 / HLS 源 ❌

`ngcdn*.cnr.cn` 实测返回 10 秒 `.ts` 分片列表。`esp_audio_simple_dec` 只接收连续 MP3/AAC 字节流，没有 HLS 客户端和 TS 解复用。写入电台表必然无声。cctvnews 返回 403、`sk.cri.cn` 空响应、`ls.qingting.fm/live/386.m3u8` 404。

### 2.2 HTTPS 电台源 ❌

内部 SRAM 最大连续块约 31 KB < mbedTLS 握手所需约 50 KB。这同时是开机「加载协议失败」与 BOOT 后「连接中→待命」的根因。OTA 与 WS 均已改明文。若目标板内部 RAM 宽裕，可重新评估。

### 2.3 请求 `Icy-MetaData: 1` 又遇到 chunked ❌

metadata 段与 chunk 边界错位，`strtol` 解析块长度得 0 → 误判流结束停播。当前实现用 HTTP/1.0 且不请求 ICY 头，服务端返回纯流（`metaInt=0 chunked=0`）；代码中仍保留 chunked/ICY 状态机作为兼容兜底，但两条路径都要先解出「纯流字节」再入 ring。

### 2.4 动态补源（radio-browser）❌（本板）

返回的台多为 HTTPS，本板连不上；已有 130 个实测源后，动态补源只会引入不可播放项。已设为 `AppendRadioBrowser(0)`。

### 2.5 央广 `ls.qingting.fm/live/<id>.m3u8` 的 ID 直接套 `lhttp` 直连 ❌

两套 ID 不通用，386~398 / 4985 / 5039 在 `lhttp.qingting.fm/live/<id>/64k.mp3` 全部 404。

## 3. 语音共存类

### 3.1 voice busy 时在循环开头 `delay + continue` ❌

停读 TCP → 服务器因长期无读取断流，语音结束后流已死；状态仍「播放中」但 `kbps=0` 永久无声。**只跳过 `sOutput->Write()`**。

### 3.2 跳过 I2S 写但不 `CloseOutput()` ❌

喇叭没真正让出，会干扰小智拾音。语音结束时也需重新 `OpenOutput(16000)`。

## 4. C++ / 构建类坑

| 坑 | 正确做法 |
|---|---|
| 带捕获 lambda 注册 `iot_button_register_cb`（C 函数指针 `void(*)(void*,void*)`）编译失败 | 用文件作用域 `static` 无捕获函数，或把 delta 放 `usr_data` |
| `BUTTON_LONG_PRESS_HOLD_SERIAL_TIME_MS` 不是 `iot_button_set_param` 的枚举成员（只有 LONG_PRESS_TIME_MS / SHORT_PRESS_TIME_MS） | HOLD 默认 20 ms 太快，在回调里用 `millis()` 做 200 ms 软件节流 |
| 短按用 `BUTTON_PRESS_DOWN` | 按下瞬间触发，长按会先误触发切台；改 `BUTTON_SINGLE_CLICK`（松开才触发，与长按互斥） |
| LVGL 9 里 `lv_obj_set_style_indicator_color` 不存在 | bar 指示色用 `lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR)` |
| LVGL 9 内置 montserrat 字库被裁（`.o` 为空） | 大字号用 `lv_obj_set_style_transform_scale(label, 512)`（v8 叫 `transform_zoom`） |
| Arduino `PI` 宏与自定义常量冲突 | 用 `kPi` 等自定义名 |
| 改了 `sketch/src/main.cpp` 但没同步 `.build_radio/main.cpp` | Aily builder 编译的是预处理副本；**必须 `cp` 后再 ninja**。头文件 `web_radio.h` 改动会自动触发依赖重编 |
| 只改源码不重新编译烧录 | 板上仍是旧固件，验证结论全错（第二轮真实踩过） |
| 含大量转义的 HTML 用 Edit 工具替换 | 写临时文件 + Python 按行定位整段替换，并 `node --check` 校验 JS |
| 写回源码时把 CRLF 变成混合换行 | 用 `newline=''` 或统一转换成原格式 |

## 5. 调试方法类

### 5.1 只看状态 / kbps / 无崩溃就宣布成功 ❌

第七轮「切台响 1 秒后永久静音」就是这样藏了很多轮。**必须实际听音 ≥ 60 秒 + 切多个台 + 语音打断恢复**。

### 5.2 用 `Serial.printf` 看日志 ❌

COM5 是 USB-Serial-JTAG，输出走 `printf`。用错日志通道会导致「任务没跑」的误判。

### 5.3 一次改多个变量 ❌

双任务架构排查时靠「一次只改一个变量 + 对照实验（烧回稳定版）」才定性。保持可回退的稳定版对照，是这类实时音频问题最有效的定位手段。

### 5.4 溢出周期类 bug 靠短时状态日志查 ❌

必须数学建模：`2^N / (stepQ × 16000)`。静态推导 + Python 模拟比抓日志快得多。


## 6. 连接与状态类（第十二轮起，第十五轮收口）

> 阅读顺序建议：先看 **6.8（常驻播放任务，最终方案）**，再看 6.1 / 6.2 / 6.7 了解这些坑是怎么一步步被逼出来的。6.2 与 6.7 里的「建任务 + FinishPlay」写法已经被 6.8 取代，**不要照抄**。

### 6.1 全局 `WiFiClient` 被多任务共用 ❌

`ProbeStation()` 与播放任务（现为常驻 `RadioWorker` 内的 `DoPlay()`）共用同一个静态 `sClient`/`sClientSecure`：某个台连接失败后残留的半开连接会让后续所有 `connect()` 失败，表现为「一台出错，全部台报错、切哪个台都放不了」。改为在本趟播放内各自持有局部对象。

### 6.2 错误状态粘滞 / 旧任务覆盖新状态 ❌

播放体退出时无条件写 `sState`，会覆盖刚启动的新一趟状态；`kError` 不清除会一直挂在 UI 上。用播放代际 `sGen` 判断，并在 `PlaySelected()` / `Stop()` 里主动清错误。

**实机复现（第十三轮，2026-11-22）**：「重启 → 播第一台正常 → 切下一台 → LCD 显示错误 → 之后所有可用台都放不了」。前面的 `sGen` 修复只保护了 `sState`，**没有保护生命周期标志**：

```cpp
// ❌ 只有 sState 受代际保护，后面三句无条件执行
if (sGen == myGen) sState = State::kError;
sPlayRun = false; sTask = nullptr; vTaskDelete(nullptr); return;
```

切台时 `PlaySelected()` 先 `sGen++`，旧任务随后走到失败分支：虽然不再写 `kError`，但仍把 `sPlayRun`/`sTask` 清零。`PlaySelected()` 等待的正是 `sPlayRun` 变 false，于是误判「旧任务已退出」，立刻创建新任务；旧任务此时还没删自己，两个任务并发改写 ring / 解码器 / ES8311 → 新台起不来，UI 卡在 `kError`。

**正确做法：状态写与生命周期标志分离，统一收口到一个函数**：

```cpp
static void FinishPlay(uint32_t myGen, State endState) {
  if (sGen == myGen) {          // 状态机：仅当前代际可写
    sState = endState;
    sStopReq = false;
    if (endState == State::kError && sAutoRetry < 3) {
      sPendingIndex = (sIndex + 1) % sStationCount;  // 坏台自动跳台
    }
  }
  sPlayRun = false;             // 生命周期标志：无条件清，让等待者退出
  sTask = nullptr;
  vTaskDelete(nullptr);         // 之后不得有任何语句
}
```

**以下是第十三轮的中间方案，其中 1~3 条已被第十四轮实机验证推翻**（见 6.7）。保留在此以说明演进过程，实现时不要照抄：

1. ~~等待条件改用任务句柄~~：`while (sTask != nullptr && ...)` 同样会死锁——`xTaskCreate` 的句柄出参与 `FinishPlay` 有竞态，坏台极快失败时已删除任务的句柄会被写回 `sTask`，它永远非 null。
2. **超时不放弃切台**（这条仍然成立）：登记 `sPendingIndex`，但补发必须由 `Loop()` 统一驱动，而不是在补发里递归调 `PlaySelected()`。
3. **`Loop()` 状态看护**（这条仍然成立）：`kError`/`kBuffering` 且无播放任务持续 1 秒自动回 `kIdle`。但看护条件**不能**写成 `!sPlayRun && sTask == nullptr`——任何一个标志不同步就永远不成立。
4. **`Stop()` 必须清 pending**：否则按 BOOT 唤醒停止电台后，看门狗会把刚停的电台又打开。

另外 `ProbeStation()` 只升不降：内置源已实测可用，一次探测超时不能把 `ok` 改成 false，否则 SCAN 后「所有电台地址都显示错误」。

### 6.3 播放中允许启动扫描 ❌

`ScanTask` 会把 `sState` 改成 `kScanning` 覆盖 `kPlaying`，且探测与播放争用网络。`StartScan()` 在 `kPlaying`/`kBuffering` 时直接返回。

### 6.4 BOOT 唤醒时电台仍在写 I2S ❌

小智唤醒阶段要与电台争用共用 ES8311，电台持续 `Write()` 会让引擎卡在连接/拾音。按 BOOT 时先停止电台并清 busy 标志，再 `Advance()`。

### 6.5 MCP 参数上限不随节目单扩容 ❌

内置表从 26 台扩到 130 台后，`self.radio.play` 的 `index.max` 必须同步改（31 → 129），`get_stations` 也不能只返回前 20 台，否则「小智完全控制」名不副实。

### 6.6 编造不存在的 API ❌

`motor` 命名空间只有 `SteerLeft/SteerRight/SteerTo/StopSteer/StopAll`，**没有 `SteerCenter()`**。移植时先核对目标工程的 API 再调用。

### 6.7 同步等待式切台 + 每个任务反复 malloc ❌（第十四轮实机推翻 6.2 中间方案）

> ⚠️ **本节方案仍不彻底，已被 6.8 推翻。** 诊断思路（登记式切台、缓冲全局复用、不刷新的硬超时）仍有参考价值，但「在 `Loop()` 里按需 `xTaskCreate` 播放任务」这一步是错的——连切几次后内部 RAM 碎片化，`xTaskCreate` 会永久返回 `-1`。移植时直接采用 6.8 的常驻任务模型。

**实机复现**：烧录 6.2 的修复版后，用户仍报「换台不重新连接、一直是错误」。抓串口发现两条独立故障：

```text
[Radio] switch -> 1 (gen=4)
[Radio] PLAY start idx=1 ...
[Radio] alloc failed          ← 新任务刚起步就失败，连跳 3 台后回 IDLE
```

1. **状态机死锁**：`PlaySelected()` 同步等旧任务，6 秒超时后 `sPendingIndex=...; return;`，此时 `sPlayRun=true && sTask!=nullptr`。而 `Loop()` 的恢复条件写成 `!sPlayRun && sTask == nullptr` —— 两个标志只要有一个不同步就永远不成立，pending 永不补发、kError 永不清除。
2. **缓冲反复 malloc**：每个 `PlayTask` 都 `malloc(4096 PSRAM + 16384 PSRAM + 8192 INTERNAL)` 并在退出时 free。实机第 1、2 次播放正常，第 3 次起内部 RAM 的 8KB 连续块分配不到，`alloc failed` 连刷，自动跳台把 index 一路推走，看起来就是「换台不连接、全部台都错」。

**正确做法：登记式切台 + `Loop()` 单一串行驱动 + 缓冲全局复用**

```cpp
// 任何入口（网页 / 按键 / MCP）只登记，不等待、不建任务
inline void PlaySelected(int index) {
  sPendingIndex  = sIndex;      // 目标台号
  sPendingSinceMs = millis();
  sAutoRetry = 0;
  sGen++;                        // 旧任务在循环条件里看到代际变化立即退出
  sStopReq = true;
  sState = State::kBuffering;    // 立刻冲掉 UI 上的「错误」
}

inline void Loop() {
  if (sPlayRun) return;          // 唯一权威标志：任务自己在 FinishPlay() 里清
  sTask = nullptr;
  sStopReq = false;              // 旧任务流结束会置 true，必须清
  if (sPendingIndex >= 0) {
    int idx = sPendingIndex; sPendingIndex = -1;
    sPlayRun = true;             // 先置位，防任务极快失败时重复启动
    xTaskCreatePinnedToCore(PlayTask, ..., (void*)(size_t)(idx + 1), ..., &h, ...);
    return;
  }
  // kError / kBuffering 且无任务，1 秒后自动回 kIdle
}
```

五条硬规则：

1. **`sPlayRun` 是唯一权威标志**，由任务在 `FinishPlay()` 里清。`sTask` 绝不作判据 —— `xTaskCreate` 的句柄出参与 `FinishPlay` 有竞态，坏台极快失败时已删除任务的句柄会被写回，永久非 null。
2. **切台入口绝不等待、绝不建任务**；`Loop()` 是唯一启动点，天然串行，杜绝 WebServer / 按键 / MCP 多任务并发创建。
3. **台号通过任务参数传**（`idx+1` 编码避免 0 被当 nullptr），不要读全局 `sIndex` —— 自动跳台会在任务启动前改掉它，导致「切 1 台却播 2 台」。
4. **解码/输出缓冲在 `Init()` 一次性分配、全进程复用**，开机时内部 RAM 最充裕。状态机保证同一时刻只有一个播放任务存活，复用安全。每个任务 malloc/free 是切台稳定性杀手。
5. **`Stop()` 超时不要 `vTaskDelete` 强杀**：会泄漏 PSRAM 缓冲、解码器句柄和 TCP 连接，几次就耗尽 heap。让任务自行收尾。
6. **旧任务退出后留 120 ms 稳定期再建新任务**：`FinishPlay()` 清 `sPlayRun` 时任务还没执行 `vTaskDelete`，10240 B 任务栈要等 idle task 回收；立刻 `xTaskCreatePinnedToCore` 会返回 `-1`（实机日志 `task create FAILED -1`），切台偶发失效。创建失败时**重新登记 pending 下一轮重试**，不要判 `kError` 放弃。
7. **重试时绝不刷新 `sPendingSinceMs`**：失败分支若写 `sPendingSinceMs = millis()`，15 秒硬超时会被每次重试刷新成「永不到期」→ 无限重试、日志刷屏（实测 159 行）、主循环被 `printf` 拖死、WebServer 失去响应。要保存首次登记时间 `reqAt` 并在失败时恢复。重试节流 250 ms、失败日志节流 1 s。解码器注册（`esp_mp3_dec_register()`）也只做一次，别每轮播放重复注册。

`PlayTask` 里所有 `sState = ...` 同样要加 `if (sGen == myGen)` 保护，且循环条件应写成 `while (sPlayRun && !sStopReq && sGen == myGen)`，让旧任务在代际变化后立刻退出，不依赖全局 `sStopReq`。

### 6.8 每次切台都创建/删除播放任务 ❌（第十五轮实机推翻 6.7 的「重试」方案）

**实机复现**：烧录 6.7 修复版后，用户报「切到一个播不出来的台就卡在那，继续切也不动」。抓串口：

```text
[Radio] switch -> 12 (gen=39)
[Radio] task create FAILED -1, retry
[Radio] task create FAILED -1, retry
[Radio] pending switch timed out, drop
[Radio] watchdog: clear sticky state -> IDLE
```

`xTaskCreatePinnedToCore` **永久**返回 `-1`。重试、留稳定期、让出 CPU、缩小超时全部无效 —— 因为内部 RAM 已经被反复「创建 10240 B 栈 → 任务自杀 → 等 idle 回收」打成碎片，连续 10 KB 块再也凑不出来。表现就是切台彻底哑掉，按什么键都停在「连接中」或「停止」。

**正确做法：播放任务常驻，开机创建一次，永不删除**

```cpp
// Init() 里创建一次（开机内部 RAM 最充裕）
xTaskCreatePinnedToCore(RadioWorker, "radioPlay", 10240, nullptr, 2, &sTask, 1);

static void RadioWorker(void*) {
  for (;;) {
    uint32_t myGen = sGen;          // ★ 先读代际
    int idx = sWantIndex;           //  再读目标
    if (idx < 0) { sPlayRun = false; ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)); continue; }
    sWantIndex = -1;
    if (sGen != myGen) continue;    //  期间被切台/停止改写 → 本次快照作废
    sStopReq = false;               // ★ 必须清，见坑 1
    sPlayRun = true;
    State endState = DoPlay(idx, myGen);   // 原 PlayTask 主体，改成 return State
    sPlayRun = false;
    if (sGen != myGen) continue;
    sState = endState;
    sStopReq = false;
    if (endState == State::kError && sAutoRetry < 3) { /* 自动跳下一台 */ }
  }
}

// 切台：只登记 + 唤醒，零分配、零回收
inline void PlaySelected(int index) {
  sIndex = index;
  sAutoRetry = 0;
  sGen++;
  sStopReq = true;            // 让当前这趟尽快收尾
  sWantIndex = sIndex;
  sState = State::kBuffering; // 立刻冲掉 UI 上的「错误」
  if (sTask) xTaskNotifyGive(sTask);
}
```

四个必踩的坑：

1. **开播前必须 `sStopReq = false`**。`PlaySelected()` 为了让旧台收尾会置 true；worker 若不清就直接进 `DoPlay`，`while (... && !sStopReq && ...)` 第一轮就不成立 → 刚打印 `>>> PLAYING` 就 `loop exit`，实机现象是「切台后 kbps 恒 0、没有声音」。日志特征：所有 `loop exit` 都是 `sStopReq=1`。
2. **取快照顺序：先 `sGen` 后 `sWantIndex`，再二次校验 `sGen != myGen` 就丢弃**。反了会让 Stop 刚置的 `-1` 被旧台号覆盖，出现「按了停止却又响一声」。
3. **`Stop()` 必须先 `sGen++`、再 `sWantIndex = -1`**，配合上面的二次校验才能真正取消。反过来写存在窗口让 worker 拿旧台号开播。
4. **`DoPlay` 不再写 `sState`、不再 `vTaskDelete`**，改成 `return State::kError / kIdle`，由 worker 在代际匹配时统一写回。这样状态机只有一个写入者，彻底消灭「旧任务覆盖新状态」。

**判定标准**：改完连切 15 次（0.9 s 间隔，含连不上的台）后，日志里 `task create FAILED` 必须为 0；`/radio/api` 的 `kbps` 持续非 0；停止后不再自动重开。这套方案同时把「切台等旧任务 6 秒」「稳定期 120 ms」「pending 4 秒兜底」全部删掉了 —— 不再需要，因为压根没有任务要等。

### 6.9 I2S 写入粒度小于 DMA 描述符 ❌（第十六轮，卡顿的直接原因）

**现象**：电台能连续出声，但每隔几秒有「轻微卡顿/咔哒」。`underrun` 统计为 0，说明缓冲没见底，`ring` 里始终有数据。

**根因**：I2S DMA 配置为 `dma_desc_num=4 × dma_frame_num=240`（每描述符 15 ms，共 60 ms），而解码一轮只产出约 170 samples（10.6 ms 音频）。一次 `Write()` 连一个 DMA 描述符都填不满，DMA 长期处于半空；一旦 UI/WiFi 任务抢占几毫秒，`auto_clear_after_cb` 就会把它填成 0 —— 听感是断一下，不是「数据用完」。

**正确做法：按 DMA 描述符大小成块写 + 加深描述符**

```cpp
static constexpr int kOutChunk = 480;   // 480 samples @16k = 30ms，正好一个描述符
int16_t outAcc[kOutChunk];
int accLen = 0;

// 解码产出 rsN 个样本后累积，攒满 kOutChunk 再 Write 一次
int off = 0;
while (off < (int)rsN) {
  int space = kOutChunk - accLen;
  int n = ((int)rsN - off < space) ? ((int)rsN - off) : space;
  memcpy(outAcc + accLen, pcmOut + off, n * sizeof(int16_t));
  accLen += n; off += n;
  if (accLen >= kOutChunk) { sOutput->Write(outAcc, accLen); accLen = 0; }
}
// voiceBusy 时 accLen = 0，避免恢复后先播旧数据
```

同时把 `dma_frame_num` 240 → 480（每描述符 30 ms，总缓冲 120 ms），给突发式网络推送更多余量，代价约 +4 KB 内部 RAM。

**三条配套**：

1. **预缓冲按实际码率算，别拍脑袋**。8 KB 在 8 KB/s 的源上只有 1 秒，蜻蜓这类突发式推送直接打穿。按「码率 × 想要的抗抖秒数」给，24 KB ≈ 3 秒起步。
2. **播放任务优先级不能太低**。`radioPlay` 优先级 2 时会被 WiFi（23）/ LVGL / WebServer 随时抢占，解码与 `Write` 节奏被打乱。提到 6（仍低于 WiFi，不会饿死 UI）实测明显更稳。
3. **`kbps=0` 不等于断流**。`Write()` 阻塞回压期间不读 socket，下一秒批量读走，统计窗口里就出现 0。判断是否真卡顿要看 `underrun` 计数（`primed && !sVoiceBusy && sRingLen < 1024`），不要看 kbps。
