# 收音机「切一台后全部显示错误」根因与修复

> 复现：重启 → 播第一台正常 → 切下一台 → LCD 显示「错误」→ 之后所有可用台都放不了，状态一直不恢复。
> 时间：2026-11-22　文件：`movecar_114766/sketch/src/web_radio.h`

## 一、先排除的错误方向

| 猜测 | 结论 |
| --- | --- |
| 电台 URL 全部失效 | 否。实测 `http://lhttp.qingting.fm/live/267/64k.mp3` 等返回 `HTTP/1.1 200`、`Content-Type: audio/mpeg`、`Transfer-Encoding: chunked`；130 台清单完整、UTF-8 无损、每行都有合法 URL。 |
| 源码被乱码破坏 | 否。之前读到的「乱码」是终端输出渲染层的干扰，用纯 ASCII 通道导出复核后语法完好，且 `-fsyntax-only` 编译通过。 |
| 节目单 CSV 损坏 | 否。131 行、UTF-8 解码正常、无缺失 URL 行。 |

## 二、真正的根因：代际隔离只做了一半

切台流程 `PlaySelected()` 先 `sGen++`（宣布旧任务作废），再等旧任务退出。但播放任务里 6 处失败分支是这种写法：

```cpp
// 只有第一句受保护，后面三句无条件执行
if (sGen == myGen) sState = State::kError;
sPlayRun = false; sTask = nullptr; vTaskDelete(nullptr); return;
```

上一轮修复只挡住了 `sState`，**没挡住生命周期标志**。于是：

1. 旧任务走到失败分支，`sGen != myGen`，确实不写 `kError`；
2. 但它仍把 `sPlayRun` 清零 —— 而 `PlaySelected()` 等的正是 `sPlayRun` 变 false；
3. `PlaySelected()` 误判「旧任务已退出」，立刻创建新任务；
4. 旧任务还没执行 `vTaskDelete(nullptr)`，两个任务并发改写 ring、解码器与 ES8311；
5. 新台起不来，状态写回 `kError`；而 `Loop()` 里没有任何恢复逻辑，`kError` 永久粘在 LCD 上。

三个叠加缺陷让故障看起来像「全部电台地址都错」：

- **等待条件用错**：等 `sPlayRun`（逻辑运行标志，会被失败任务提前清），而不是 `sTask`（任务句柄，才是「真的删掉自己」的判据）。
- **超时直接放弃**：等旧任务超 6 秒后 `printf("skip switch"); return;`，不建任务也不恢复状态 → 之后每次切台都超时 → 永远卡死。
- **`kError` 无兜底**：`Loop()` 只算码率，不看状态；`Stop()` 超时强制 `sPlayRun=false` 还会留下僵尸任务。

## 三、修复内容（11 处，全部通过计数断言）

1. **统一 `FinishPlay(myGen, endState)`**：状态机（`sState`/`sStopReq`）仅当前代际可写；生命周期标志（`sPlayRun`/`sTask`）无条件清；函数末尾 `vTaskDelete(nullptr)`，之后无语句。6 处失败分支 + 1 处正常收尾全部收敛到它。
2. **等待条件改为 `sTask != nullptr`**（`PlaySelected()` 与 `Stop()` 各一处）。
3. **超时改为登记补发**：`sPendingIndex` + `sPendingSinceMs`，由 `Loop()` 看护在旧任务真正退出后补发切台，不再 `return` 了事。
4. **`Loop()` 状态看护**：`kError`/`kBuffering` 且 `!sPlayRun` 持续 2 秒自动回 `kIdle`；回收悬空 `sTask`；超过 10 秒丢弃未补发请求。
5. **坏台自动跳过**：当前台失败且重试 < 3 次时，自动登记下一台，避免用户被一个失效台卡住；进入 `kPlaying` 时清零计数。
6. **`Stop()` 清理 pending**：按 BOOT 唤醒停止电台后，看门狗不会又把电台打开。
7. **探测只升不降**：`ProbeStation()` 超时不再把已实测的内置台标成 `ok=false`（这是 SCAN 后「所有台显示错误」的诱因）；同时去掉探测请求里的 `Icy-MetaData: 1`（与播放端保持一致，实测 qingting.fm 加这个头会解析失败）。
8. HTTP 响应头读取超时 3 秒 → 5 秒，减少慢源误判。

## 四、验证

- 静态自检：括号 131/131、`FinishPlay` 定义早于全部 8 处调用、`PlaySelected` 有前置声明、无注入残留、130 个 URL 完好。
- `-fsyntax-only` 编译：`EXIT=0`（仅有 LVGL 既有的无害 `#pragma message`）。
- 未编译固件、未烧录 —— 按流程交由用户自行编译下载。

## 五、需要重新烧录后才生效

设备上跑的是 18:53 编译的旧固件，本次只改了源码。**必须重新编译并烧录 COM5** 才能验证实机效果。

烧录后建议的验证顺序：

1. 重启 → 播第一台 → 出声；
2. 连按 3~5 次下一台（含故意选一个失效台）→ 应自动跳过或 2 秒内回到「停止」，不再永久显示「错误」；
3. 回到任意可用台 → 正常出声；
4. 电台界面按 BOOT → 回主菜单并唤醒小智，电台保持停止、不会被看门狗重新打开。

## 六、同步更新的文件

| 文件 | 变更 |
| --- | --- |
| `movecar_114766/sketch/src/web_radio.h` | 主修复（55231 B），备份 `web_radio.h.bak_statefix` |
| `~/.workbuddy/skills/esp32s3-http-radio/assets/web_radio_reference.h` | 同步为修复版 |
| `~/.workbuddy/skills/esp32s3-http-radio/references/anti-patterns.md` | 6.2 补充根因、正确写法与四条配套规则 |
| `esp32s3-http-radio.zip` / `radio-porting-kit.zip` | 内嵌参考源码与反模式文档同步（含嵌套 zip） |

> 已同步：`radio-porting-kit.zip` 内的 `firmware/main.bin` 已替换为 21:04 的新固件。

## 七、第十四轮：仍然「换台不重连」—— 真正的四条根因（已烧录验证）

> 用户反馈：烧录第十三轮修复后仍「遇到错误不会即停止，换台不重新连接一直是错误」。
> 本轮全部改动均走 **ninja 重编 + COM5 460800 全片烧录 + 实机 HTTP/串口回归**，共 4 版 bin。

### 排查结论

第十三轮只修了「代际隔离」，状态机还有四处硬伤：

| # | 缺陷 | 后果 |
| --- | --- | --- |
| 1 | `PlaySelected()` 同步等旧任务，6s 超时后 `sPendingIndex=...; return;`，留下 `sPlayRun=true && sTask!=nullptr`；而 `Loop()` 恢复条件是 `!sPlayRun && sTask==nullptr` | 两个标志只要有一个不同步，恢复条件永不成立 → pending 永不补发、kError 永不清除 |
| 2 | `xTaskCreatePinnedToCore(..., &sTask, 1)` 用全局句柄作出参 | 坏台极快失败时 `FinishPlay` 先清 nullptr，create 又把已删除任务的句柄写回 → `sTask` 永久非 null |
| 3 | 每个播放任务各自 `malloc/free` decIn/decOut/pcmOut | 实机第 3 次切台起 `[Radio] alloc failed` 连刷（内部 RAM 8KB 连续块不足），自动连跳 3 台后回 IDLE，看起来像「所有台都错」 |
| 4 | `task create FAILED -1` 时写了 `sPendingSinceMs = millis()` | 15s 硬超时被每次重试刷新成永不到期 → 刷 159 行日志、主循环被 `printf` 拖死、WebServer 失去响应 |

### 最终方案（8 条）

1. **登记式切台**：`PlaySelected()` 只登记 `sPendingIndex` + `sGen++` + 把 kError 立刻冲成 kBuffering，不等待、不建任务。
2. **`Loop()` 唯一启动点**：`if (sPlayRun) return;` → 清 `sStopReq` → 120ms 稳定期 + 250ms 节流 → 消费 pending 创建任务。`sPlayRun` 是唯一权威标志（任务自己在 `FinishPlay()` 里清），`sTask` 降级为纯诊断。
3. **台号通过任务参数传**：`(void*)(size_t)(idx+1)` 编码，不读全局 `sIndex`（自动跳台会改它，曾出现 `start idx=5` 却 `PLAY start idx=6`）。
4. **缓冲全局复用**：`sDecIn/sDecOut/sPcmOut` 在 `Init()` 一次性分配，`pcmOut` 仍内部 RAM 供 I2S 实时路径；删除全部 `heap_caps_free`。`esp_mp3_dec_register()` 只注册一次。
5. **代际保护补齐**：`PlayTask` 的 `sState=kBuffering/kPlaying` 加 `if (sGen==myGen)`，循环条件加 `sGen==myGen`。
6. **创建失败不放弃、也不刷屏**：重新登记 pending 下一轮重试，但 `sPendingSinceMs` 恢复为**首次登记时间**；重试节流 250ms、失败日志节流 1s、硬超时 4s，失败时 `vTaskDelay(20ms)` 让 idle task 回收旧任务栈。
7. **`Stop()` 不再强杀**：超时不 `vTaskDelete`（会泄漏 PSRAM/解码器/TCP），开头清 pending，保证 BOOT 唤醒后电台不被看门狗重新打开。
8. **看护**：kError/kBuffering 且无播放任务持续 1 秒自动回 kIdle。

### 实机回归结果

- 连续切台 7 次全部「播放中」，kbps 57~172；`alloc failed` = 0、无崩溃、无错误粘滞。
- `/cmd?k=wake`（BOOT 等效）后电台状态正确回「停止」，未被重新打开。
- 极端压力（3.5s 间隔连切 8 次后立即跳台）偶发 `task create FAILED -1`（内部 RAM 连续块不足以分配 10240B 任务栈），4 秒兜底回「停止」后可立即重按。彻底消除需改为常驻播放任务，属可选后续优化。

### 最终固件

`main.bin` **5,216,384 B**（21:04），SHA256 `a7086f5b81597fa9247014cfec0814e9b3a90657dc380e5346954e7ac9363249`，
COM5 460800 全片烧录 `Hash of data verified.`。`web_radio.h` 60,924 B。
技能包参考源码、`references/anti-patterns.md` 6.7、两个 zip 与 `firmware/main.bin` 均已同步。

---

## 第八节（2026-11-22 21:31）：第十五轮 —— 播放任务改常驻，彻底消除 `task create FAILED`

### 实机现象

上一版（第十四轮）烧录后，用户报：**切换频道时若某台无法马上播放，就卡在该频道；继续切换也不再响应。**

用 HTTP 控制接口复现，串口日志：

```text
[Radio] switch -> 0 (gen=27)
[Radio] task create FAILED -1, retry
[Radio] switch -> 1 (gen=28)
[Radio] task create FAILED -1, retry
...
[Radio] pending switch timed out, drop
[Radio] watchdog: clear sticky state -> IDLE
```

### 根因

`xTaskCreatePinnedToCore(PlayTask, "radioPlay", 10240, ...)` **永久**返回 `-1`。播放任务每次切台都新建 10240 B 栈、跑完自杀，等 idle task 回收；反复几十次后内部 RAM 被切成碎片，**连续 10 KB 块再也凑不出来**。重试、稳定期、让出 CPU 全部无效 —— 因为限制不在调度时序，而在堆碎片。

前十四轮的所有补丁（等待、稳定期、重试、超时兜底）都是在给「按需创建任务」这个错误模型打补丁。

### 本轮改法：常驻播放任务

| 项 | 旧 | 新 |
| --- | --- | --- |
| 任务生命周期 | 每切一台 `xTaskCreate` + 自己 `vTaskDelete` | `Init()` 创建一次，`for(;;)` 永不退出 |
| 切台 | 登记 `sPendingIndex`，`Loop()` 决定何时创建 | 置 `sWantIndex` + `sGen++` + `xTaskNotifyGive()` |
| 每趟结束 | `FinishPlay()` 写状态 + 删任务 | `DoPlay()` `return State`，worker 代际匹配时统一写回 |
| `Loop()` | 状态机驱动（等待/稳定期/重试/兜底） | 只做 sticky 看护 + worker 未创建时重试 |
| 删除的代码 | — | `FinishPlay`、`sPendingIndex/sPendingSinceMs/sIdleSinceMs/sLastTryMs/sLastFailLogMs`、全部 `xTaskCreate` 重试逻辑 |

### 四个必踩的坑（全部实测踩过）

1. **开播前必须 `sStopReq = false`**。`PlaySelected()` 会置 true 让旧台收尾，worker 若不清，`while (... && !sStopReq && ...)` 第一轮就不成立 → 刚打印 `>>> PLAYING` 就 `loop exit`，现象是「切台后 kbps 恒 0、没声音」。日志特征：所有 `loop exit` 都是 `sStopReq=1`。
2. **取快照顺序：先 `sGen` 再 `sWantIndex`，然后二次校验 `sGen != myGen` 就 `continue`**。反了会让 `Stop()` 刚置的 `-1` 被旧台号覆盖，出现「按了停止却又响一声」。
3. **`Stop()` 必须 `sGen++` 在前、`sWantIndex = -1` 在后**，配合上面的二次校验才能真正取消。
4. **`DoPlay` 内所有 `sState = ...` 只保留 `if (sGen == myGen)` 保护，不再写 `sPlayRun`、不再 `vTaskDelete`**。状态机只有 worker 一个写入者。

### 实机回归（`192.168.10.20` + COM5 日志）

| 场景 | 结果 |
| --- | --- |
| 单台长播 20 秒 | 稳定「播放中」，kbps 122 / 76 / 77 / 151 / 147 |
| 快切 15 次（0.9 s 间隔，含连不上的台） | 仍「播放中」，kbps 51，不卡不停 |
| 静置 9 秒 | kbps 171 / 66 / 63，持续出声 |
| 卡住后再切 | 正常切换并出声 |
| 直连曾「连接中」的 t=14 | 1 秒内「播放中」，kbps 167 |
| BOOT 唤醒（`/cmd?k=wake`） | 1 秒内回「停止」，kbps 归 0，不被看门狗重开 |
| 唤醒后再播 | 正常出声（kbps 531 瞬时，随后回落） |

`task create FAILED` = **0**，`alloc failed` = **0**，`Guru Meditation` / `assert failed` = **0**，`pending switch timed out` = **0**。

### 最终固件

`main.bin` **5,216,160 B**（21:30:55），SHA256
`e0497706f2d313a74808f9ec52e743026fcc25e3ebc576386ff702d6a0bea0d3`，
COM5 460800 全片烧录 `Hash of data verified.`。`web_radio.h` 59,278 B / 1,122 行。

技能包 `assets/web_radio_reference.h`、`references/anti-patterns.md`（新增 6.8 节）、
`esp32s3-http-radio.zip`、`radio-porting-kit.zip`（含 `firmware/main.bin`）均已同步为本版。

---

## 第九节（2026-11-22 21:53）：第十六轮 —— 消除「轻微卡顿」

### 定位过程

用户反馈「轻微有点卡顿」。先加客观量化指标再改，避免凭听感瞎调：

```cpp
// primed 之后 ring 见底且无可解码数据 → I2S DMA 播完会被 auto_clear 填 0，听感就是断一下
if (primed && !sVoiceBusy && sRingLen < 1024) { sUnderrun++; /* 每 25 次打印一行 */ }
```

实测：`underrun = 0`，`task create FAILED = 0`，无崩溃。**说明数据通路没断**，问题在输出侧粒度与调度。

### 找到的三处硬伤

| # | 问题 | 事实 | 修复 |
|---|---|---|---|
| 1 | **I2S 写入粒度远小于 DMA 描述符** | DMA 为 `4 × 240 帧`（15ms/描述符，共 60ms）；解码一轮只产出约 170 samples（10.6ms），一次 `Write()` 连一个描述符都填不满，DMA 长期半空 | 加输出累积缓冲：攒满 **480 samples（30ms，正好一个描述符）** 再写 |
| 2 | **预缓冲偏浅** | 8 KB 只够约 1 秒（8 KB/s），蜻蜓源是突发式推送，TCP 首包/突发抖动直接 underrun | 预缓冲 **8 KB → 24 KB**（约 3 秒），超时 2.5 s → 3 s |
| 3 | **播放任务优先级过低** | `radioPlay` 优先级只有 2，WiFi（23）/ LVGL / WebServer 一抢占，解码与 `Write` 就被推迟 | 优先级 **2 → 6**（仍低于 WiFi，不饿死 UI） |

配套：
- 网络每轮读取 **512 B → 1 KB**，减少循环次数（每轮只推进约 10ms 音频时循环开销占比过高）。
- `sBytes` 加 `volatile`：`Loop()` 每秒清零与 `DoPlay` 累加存在竞态，会让 kbps 读数假性归零。
- I2S DMA `dma_frame_num` **240 → 480**（`audio_device_es8311.cpp`）：单描述符 15 ms → 30 ms，总缓冲 **60 ms → 120 ms**。电台解码输出是突发式的，60 ms 在 UI/WiFi 抢占时容易见底；加深后电台与 TTS 都更抗抖动，代价约 +4 KB 内部 RAM。
- 常驻任务栈 10240 → 12288（新增累积缓冲与 1 KB 网络块后，栈上多出约 2 KB）。
- `voiceBusy` 时清空累积缓冲，避免恢复后先播旧数据。

### 修复后实测（`192.168.10.20` + COM5）

| 指标 | 结果 |
|---|---|
| `underrun #` | **0**（整段播放 ring 从未见底） |
| `task create FAILED` / `Guru` / `assert` / `dec buf small` | 全 **0** |
| 长播 30 秒 | 持续「播放中」，切台 3 次全部正常出声 |
| BOOT 唤醒 | 电台停止，TTS 未受 DMA 加深影响 |
| kbps 读数 | 仍会出现 0 值，属**统计假象**：`Write()` 阻塞回压期间不读 socket，下一秒批量读走；`underrun=0` 证明声音连续 |

### 最终固件

`main.bin` **5,217,136 B**（21:53），SHA256
`5f9273f0cd4a2d923ce5ea3d4db9e3eeee67a27cd0ef00e5cb5edbeb62440bac`，
COM5 460800 全片烧录 `Hash of data verified.`

### 若仍有轻微卡顿，下一步只有两条（按代价排序）

1. **预缓冲继续加大到 48~64 KB**：能吸收更长突发，代价是切台起播等待变长（8 KB/s 下 6~8 秒）。
2. **换更低码率/更稳的源**：部分 44.1 kHz 源本身推送节奏不均，换 64k 稳定源可直接消除。
