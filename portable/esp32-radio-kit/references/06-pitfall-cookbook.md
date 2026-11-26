# 06 · 故障速查手册（症状 → 根因 → 改法）

> 这份是本包的核心。表格里每一条都对应一个**真实发生过、实机复现过**的故障。
> 排查时先按"症状"两字定位，不要从头读。

---

## 速查索引

| # | 症状 | 一句话根因 |
|---|---|---|
| A1 | 声音像慢放、音调拉长 | DAC 无数据保持旧电压 |
| A2 | 第一句正常，之后沙哑卡顿 | 断流时停止解码 |
| A3 | 规律性杂音 + 卡顿 | ICY 元数据未剥离（偏移差 1 位） |
| A4 | 完全没有声音 | 功放使能 / DAC 引脚错（S3 是 17/18） |
| A5 | 声音快放一倍、尖锐 | 采样率不匹配 |
| A6 | 声音断续但界面流畅 | 输出环太小 |
| A7 | 开机 "啪" 一声 / 切台爆音 | 功放开关冲击 |
| A8 | 只有一个声道有声音 | 单声道未复制到双声道 |
| N1 | 连不上任何台 | DNS 污染 / 负缓存 |
| N2 | 连上了但没声音、日志 `bad status []` | `connected()` 误判 |
| N3 | `write` 一直 `EAGAIN` | 设了 `SO_SNDTIMEO` |
| N4 | `available()` 恒 0 | 用了 `DONTWAIT` 探测 |
| N5 | 播 6 秒后断、重试耗尽卡死 | 无 ERROR 自愈 |
| N6 | 第 3 次切台就连不上 | socket 泄漏 |
| N7 | 收到 HTML 却当音频解码 | 未校验 HTTP 200 |
| F1 | 界面卡顿、触摸迟钝、声音正常 | worker 抢占 loop 同核 |
| F2 | 切台卡 4 秒、有时重启 | `radioStop()` 里死等 |
| F3 | 切台必 panic 重启 | 跨核并发操作解码器 |
| F4 | 随机重启、无 panic 信息 | 栈溢出 |
| F5 | 点播放就重启 | 订阅了硬件 TWDT |
| M1 | `begin FAILED low mem`，重启才好 | 堆碎片，解码器反复 begin/end |
| M2 | 播几分钟后崩 | 内存泄漏 / socket 未释放 |
| M3 | 二三十次切台后分配失败 | 环设太大把堆压死 |
| B1 | 改配置不生效 | `.build` 缓存 |
| B2 | 编译卡 49% 不动 | ninja 锁 |
| B3 | COM 口消失 / Code 10 | CH340 驱动 |
| B4 | 串口全静默 | 板子进了下载模式 |
| B5 | OTA 后变砖 | 分区表没跟着改 |
| D1 | 中文显示「口」 | 字模缺字 |
| D2 | 局部重绘出现色块 | 没按背景渐变取色 |
| D3 | 页头文字重叠 | 装饰元素与小字抢位 |

---

## A · 音频

### A1 声音像慢放、音调被拉长 ★最常见

**现象**：人声变成"拖长的、沙哑的"，像磁带没电。
**根因**：DAC 无数据时 ISR 直接 `return`，`dacWrite` 是保持型输出，于是持续输出上一个
采样值 —— 波形被拉成一条水平线，听感就是"慢放"。

```cpp
// ✗ 错
if (t == dacHead) { audioUnderruns++; return; }
// ✓ 对
if (t == dacHead) { if (dacActive) audioUnderruns++; dacWrite(pin, 128); return; }
```

**验证**：`underrun` 每秒暴涨几千到几万，同时 `kbps` 可能还是正常的。

---

### A2 第一句正常，之后沙哑卡顿

**现象**：换台后第一句人声清楚，往后全是沙哑、断续，反复如此。
**根因**：`decFeed()` 被写在 `if (got > 0)` 里面。网络一断，解码器内部还有几十帧积压，
但因为不再调用 `decFeed`，这些积压全烂在手里，PCM 供给中断。

```cpp
// ✗ 错
if (got > 0) { decFeed(decMp3, ring); }
// ✓ 对：每趟都解码
if (primed && !isPcm) { decFeed(decMp3, ring); }
vTaskDelay(1);
```

**指纹**：`underrun` 严格跟随 `kbps=0` 暴涨（10 → 10884 → 55104 → 160677）。

---

### A3 规律性杂音 + 卡顿

**根因**：`icy-metaint` 用 `substring(11)` 解析，少算了冒号后的空格，
导致整个流错位，元数据块（`StreamTitle='...'`）被当成 MP3 数据喂进解码器。

```cpp
int mi = header.indexOf("icy-metaint:");
int metaInt = header.substring(mi + 12).toInt();   // ★ 12 不是 11
```

**注意**：这个 bug **不产生任何错误日志**，只是让声音变脏。只能靠耳朵 + 核对下标发现。

---

### A4 完全没有声音

按顺序查：
1. 功放使能脚电平（`AUDIO_EN` 高有效？量一下）。MAX98357A 的 `SD` 悬空 = 静音。
2. **DAC 引脚对不对**：32E 是 25/26，**S3 只有 17/18**。写 26 在 S3 上不报错、就是没声音。
3. 定时器在跑吗？ISR 里加计数器，1 秒后看是否 ≈ 采样率。
4. `dacRingUsed()` 一直是 0 → 问题在网络/解码，不在音频。
5. 环里前 32 字节打成 hex：全 `0x80` = 流本身是静音帧；全相同 = 解码失败；随机 = 正常。

---

### A5 声音快放一倍 / 尖锐

**根因**：流是 22050Hz，DAC 定时器还按 44100Hz 输出（或反之）。
**改法**：解码器每帧回报真实采样率，收到就重配定时器闹钟（不重建定时器）。

```cpp
if ((int)audioDacRate != rate) timerAlarm(dacTimer, 5000000UL / rate, true, 0);
```

---

### A6 声音断续但界面流畅

**根因**：输出环太小，吸收不了网络抖动。

| 环大小 | 可覆盖空窗 @44.1kHz | 实机表现 |
|---|---|---|
| 4 KB | 93 ms | underrun 10 秒涨 43 万 |
| 8 KB | 186 ms | 仍不够 |
| **32 KB** | **743 ms** | 稳定 |
| 64 KB | 1.49 s | 更稳，但占 RAM |

实机抓到最长网络空窗约 920ms。**宁可多占 24KB 静态 RAM，也不要持续卡顿。**

---

### A7 开机"啪"一声 / 切台爆音

**根因**：功放反复开关 + DAC 从 0 突跳到 128。
**改法**：
1. 切台**不关功放**，只清环（`dacHead = dacTail = 0`）。
2. 启动时先 `dacWrite(pin, 128)` 再拉功放使能。
3. 停止后延迟 3~5 秒再关功放。

---

### A8 只有一个声道有声音

**根因**：MP3 多数是单声道（或 joint stereo 解出单声道），直接按双声道 I2S 输出时只填了一个 slot。
**改法**：写 I2S 前把单声道样本**复制两份**再交错。

---

## N · 网络

### N1 连不上任何台（DNS）

**现象**：`WiFi.status()` 正常、能 ping 网关，但域名解析全失败；换热点就好。
**根因**：运营商/路由器 DNS 污染 + lwIP **负缓存**（一次 NXDOMAIN 缓存半小时）。

```cpp
dns_clear_cache();                          // ① 清负缓存
for (int i = 0; i < 3; i++) {               // ② 重试 3 次
  if (WiFi.hostByName(host, ip) == 1 && ip != INADDR_NONE) break;
  dns_clear_cache(); delay(300);
}
radioWarmupDns();                           // ③ 连上 WiFi 后预热一次主力域名
```

**辅助**：打印 DNS 服务器槽（`ipaddr_ntoa(dns_getserver(0))`），
若是路由器地址，建议用户改 `223.5.5.5`。

---

### N2 连上了但没声音，日志 `bad status []`

**根因**：`connected()` 里判断了 `getsockopt(SO_ERROR)`，而 connect 成功后 `errno`
会**残留 128（非致命）**，导致 header 循环第一行就退出，`statusLine` 为空。

```cpp
uint8_t connected() override { return fd >= 0 ? 1 : 0; }   // 只看 fd
```

真正的断开由 `read() <= 0` 和 header 循环 4s 总超时兜底。

---

### N3 `write` 一直返回 `EAGAIN`

**根因**：设了 `SO_SNDTIMEO`。lwIP 会把它映射成 `netconn->write_timeout`，
超时即 `ERR_TIMEOUT → EAGAIN`，把"pbuf 暂时分配不出来"误判成永久失败。

实机对照：loop 里的 rawsock（不设此选项）write 96B 一次成功收到 200；
worker 里设 1s 后，`select` 报可写但 `lwip_write` 一直 `EAGAIN(11)`。

**改法**：删掉 `SO_SNDTIMEO`，只保留 `select` 等可写 + 有界重试（5×20ms）。

---

### N4 `available()` 恒返回 0

**根因**：用 `MSG_DONTWAIT` 探测，在非 `loop()` 任务上下文里恒 `EAGAIN`
（实机 `conn=1 avail=0`，但同样的 socket 在 loop 里阻塞 read 能拿 268B）。

**改法**：阻塞 `MSG_PEEK` + `SO_RCVTIMEO` 限时。

---

### N5 播 6 秒断流，重试耗尽后永久卡死

**根因**：`ERROR` 状态没有人管，只能等用户手动按播放。
**改法**：`radioLoop()` 看护，`ERROR` 停留 12s 且 worker 空闲时自动重连，
连续 5 次失败才停手。

```cpp
#define RADIO_ERROR_RECOVER_MS 12000UL
#define RADIO_AUTO_RECOVER_MAX 5
```

---

### N6 第 3 次切台开始连不上

**根因**：socket 泄漏。lwIP 的 `MEMP_NUM_TCP_PCB` 有限，失败分支没走到 `close`。
**改法**：每个错误分支都 `shutdown(fd, SHUT_RDWR); close(fd); fd = -1;`，
在切台/停止时打日志确认 `[LWI] close fd=N`。

---

### N7 收到 HTML 却当音频解码

**根因**：电台停播时返回 302/404 的 HTML 页面，字节直接灌进 MP3 解码器。
**改法**：校验状态行包含 `200`，并跟随最多 2 次 302（读 `Location`）。

---

## F · FreeRTOS

### F1 界面卡顿、触摸迟钝、但声音正常 ★最坑

**现象**：用户描述"界面严重卡顿、触摸灵敏度非常差、整屏刷新卡顿"，但声音正常。
很容易误判为 UI 代码差或屏幕慢，实际是**音频 worker 抢占了 UI**。

**根因**：worker 绑在 core1（Arduino `loop()` 所在核）且 prio 6，
解码时持续抢占 prio 1 的 loop，8ms 触摸采样和 15ms 整屏刷新被饿死。

**改法**：worker 移到 **core0**（与 WiFi 同核）。理由：音频有 743ms 环缓冲兜底是软实时，
UI 是硬实时。

**验证**：串口发 `st`，测响应时间。迁移前 1.8~2.1s，迁移后稳定 166~171ms。

---

### F2 切台卡 4 秒，有时重启

**根因**：`radioStop()` 里 `while (radioPlayRun && millis()-t0 < 4500) delay(2);`
在 loop 里死等 worker 收尾，UI/触摸冻结最长 4.5 秒。

**改法**：纯信号、立即返回。

```cpp
void radioStop() {
  radioGen++;              // 先递增代际，再登记请求
  radioWant = -1;
  radioStopReq = true;
  if (radioTaskH) xTaskNotifyGive(radioTaskH);
  dacActive = false;       // 立即门控静音
  radioState = RADIO_OFF;
}
```

---

### F3 切台必 panic 重启

**根因**：F2 的超时分支里，从 loop 无条件 `decStopAll()`，而 worker 还在解码
→ 两核并发访问同一解码器/环形缓冲 → 状态撕裂 → `Guru Meditation`。

**改法**：会话收尾全部放到 worker 自己上下文：

```cpp
radioSession(idx, myGen);
radioClose();
decStopAll();                    // worker 上下文，安全
if (radioWant < 0) needDacOff = true;      // 停止 → 下一轮 idle 关 DAC
else { dacHead = dacTail = 0; }            // 切台 → 保持 DAC，清残留 PCM
```

---

### F4 随机重启、无 panic 信息

**根因**：任务栈溢出。表现可能是"变量莫名变 0"、"随机 HardFault"。
**改法**：`uxTaskGetStackHighWaterMark(NULL)` 实测，按 `04-freertos-tuning.md` 的表配。

---

### F5 点播放就重启

**根因**：订阅了硬件 TWDT（默认 5s），而 DNS(≤10s)+connect(3s)+header(4s) 合法阻塞就超时。
**改法**：取消 TWDT 订阅，改软看门狗 15s + 每个长阻塞前 `RADIO_WDT_FEED()`。

---

## M · 内存

### M1 `begin FAILED low mem`，只有重启能好

**根因**：每次选台都 `end()` + `begin()` 解码器。跑几次后最大连续块卡在 31732，
`begin()` 需要更大连续块 → 失败 → `beat=0` → 无声。
**改法**：开机堆最干净时 `decMp3Warmup()` 一次常驻，之后只 `reset()`。

---

### M2 播几分钟后崩

**排查**：每秒打印 `heap / largest / min`。持续下降 = 泄漏。
常见泄漏点：
- ICY 元数据用 `String` 拼接（每次 realloc）
- socket 失败分支未 close
- HLS 分片缓冲未释放

---

### M3 二三十次切台后分配失败

**根因**：网络环设太大（48KB）把堆压到 `53KB / 最大块 30KB`。
**改法**：无 PSRAM 用 32KB；预缓冲 ≤ 环 45%。

---

## B · 构建与烧录

### B1 改了配置不生效

`.build` 缓存。**改 TFT 配置、字库、库版本后必须清 `.build` 重编**。
`build_opt.h` 只能写编译选项行（`-D...`），**不能写注释**，否则被当参数传给编译器报错。

### B2 编译卡在 49% / prebuild 不动

ninja 锁死。`Stop-Process -Name ninja` + 删 `.build/.ninja_log.lock`、`.build/.ninja_deps.lock`，重编。

### B3 COM 口消失 / 设备管理器 Code 10

CH340 驱动挂了（常见于 USB 热插拔、串口进程未释放）。

```powershell
Disable-PnpDevice -InstanceId "USB\VID_1A86&PID_7523\..." -Confirm:$false
Enable-PnpDevice  -InstanceId "USB\VID_1A86&PID_7523\..." -Confirm:$false
```

Python 侧遇到 `PermissionError 13`：上一个脚本进程没释放串口，杀掉进程再试。

### B4 烧录成功但串口全静默

板子进了下载模式没复位。手动复位或按正确时序拉 DTR/RTS：

```python
ser.setDTR(False); ser.setRTS(True); time.sleep(0.12); ser.setRTS(False)
```

> **DTR 高会拉低 IO0** → 进下载模式 → 程序不跑。所以烧完必须让 DTR 回低。

### B5 OTA 之后变砖

**分区表不能靠 OTA 改**。换过分区方案后，第一次必须 USB 完整烧录
（bootloader + partitions + boot_app0 + app 四段），之后 OTA 才安全。

---

## D · 显示

### D1 中文显示「口」

**不是编码问题，是字模缺字**。16×16 点阵字库只收录了有限字符，未收录的会画方框占位。
**改法**：扫描源文件里所有字符串字面量（**先剥离注释**，否则会收录一堆用不到的字），
用 `SDK 字体渲染 → 转点阵`，补进 `cjk_font.h`。本工程补齐 46 个字后全部正常。

### D2 局部重绘出现色块补丁

**根因**：全屏是竖向渐变，局部清除时用了单一底色。
**改法**：按 y 取渐变的实际颜色填充。

```cpp
static inline uint16_t ui_bgAt(int y) {
  return ui_mix(C_BG_TOP, C_BG_BOT, (uint8_t)(y * 255 / (SCR_H - 1)));
}
```

### D3 页头文字与小装饰重叠

页头右侧的装饰刻度与 `NET RADIO` / 状态文字抢同一区域。
**改法**：装饰元素要么删，要么限制在左侧 3px 竖条。

---

## 附：一份"健康启动日志"长什么样

对照自己的日志，缺哪个字段就补哪个诊断：

```
[BOOT] fw=v1.7.40
[MEM] heap=83612 largest=31732 min=74200
[NET] dns0=192.168.1.1 dns1=0.0.0.0
[NET] warmup DNS lhttp.qingting.fm -> 123.60.16.94 cost=1247ms
[RADIO] ring=32768 B prime=14745 psram=0 tier=internal heap=83100
[RADIO] worker ready core=0 prio=6
[LWI] sock=52 sockCost=3 connectCost=51 rc=0 errno=0
[NET] hdr ok status=[HTTP/1.1 200 OK]
[RADIO] primed 15348 B in 632ms
[DEC] rate=44100 ch=2 -> MP3 first frame -> PLAYING
[RADIO] state=PLAYING st=playing kbps=136 dacact=1 used=24152 underrun=0
[RADIO] worker stack hwm=4152 B
```

关键三项必须同时存在：**`kbps`（网络供给）、`used`（环水位）、`underrun`（输出缺口）**。
只有这三项齐全，才能一眼区分"网络问题"还是"解码补给问题"。
