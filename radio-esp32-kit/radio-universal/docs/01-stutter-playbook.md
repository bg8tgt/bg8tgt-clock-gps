# 卡顿修复手册（通用 ESP32 系列）

> 这份文档只解决一件事：**声音断断续续 / 每隔几秒卡一下 / 咔哒声**。
> 按「出现概率」排序，每条都给出：症状 → 根因 → 代码改法 → 怎么确认修好了。
> 前 4 条覆盖了实际遇到的 90%。

---

## 先说诊断方法：别靠耳朵猜

在代码里加一个客观计数器，比反复听有用得多：

```cpp
// 环形缓冲已见底（有播放请求、没有语音占用、但没数据可解码）= 真正的欠载
static volatile unsigned long sUnderrun = 0;

// 解码循环里：
if (primed && !voiceBusy && ringLen < 1024) sUnderrun++;

// loop() 里每秒打印：
printf("[Radio] kbps=%d underrun=%lu heap=%u\n",
       kbps, sUnderrun, (unsigned)ESP.getFreeHeap());
```

判读：

| 现象 | 结论 |
| --- | --- |
| `underrun` 一直涨 | 数据没供上 → 看第 1、5、6、10 条 |
| `underrun` 不涨但仍卡 | 数据供上了但输出没喂好 → 看第 2、3、8 条 |
| `kbps` 周期掉到 0 又回升 | 别慌，`Write()` 阻塞回压时不读 socket，下一窗口批量读走。**kbps=0 ≠ 断流** |
| `heap` 缓慢下降 | 有泄漏或碎片 → 第 7 条 |

---

## 第 1 条 · WiFi 省电模式没关（最常见，且最容易被忽略）

**症状**：每 1~3 秒规律性顿一下，间隔几乎固定；换了源也一样；插 USB 供电时好一些。

**根因**：Arduino/IDF 默认开 `WIFI_PS_MIN_MODEM`。射频按 DTIM 周期休眠，AP 把下行包攒着，醒来时一次性突发送达。播放端看到的是「几百毫秒没数据 → 突然来一大坨」。S3 上还能靠 PSRAM 大缓冲吸收，**通用 ESP32 内部 RAM 小、缓冲浅，一突就欠载**。

**改法**：

```cpp
// 连上 WiFi 之后立刻关闭省电
WiFi.setSleep(false);          // Arduino 写法，等价于下面一行
// esp_wifi_set_ps(WIFI_PS_NONE);   // 纯 IDF 写法
```

**代价**：平均电流上升 30~60 mA。电池供电要权衡，插电/车载场景应该无条件关。

**确认**：`underrun` 增长明显放缓或归零；听感上「规律性顿挫」消失。

---

## 第 2 条 · 写 I2S 的粒度小于一个 DMA 描述符

**症状**：细碎、均匀的「嗒嗒」或沙沙声，像老式磁带；`underrun=0` 但就是不好听。

**根因**：I2S 是硬实时通路。DMA 描述符播完时软件还没补上新数据，硬件要么重复最后一帧（爆音），要么按 `auto_clear` 填 0（静音缺口）。如果每次只写十几毫秒，而一个描述符是 30 ms，DMA 长期半空。

**错误写法**（每解码一轮就写一次，一轮只产出约 170 samples）：

```cpp
decOutLen = 解码(...);                 // 约 170 samples = 10.6 ms
sink.Write(out, decOutLen);            // ✗ 比描述符短，DMA 立刻见底
```

**正确写法**（累积到正好一个描述符再写）：

```cpp
static constexpr int kOutChunk = (RADIO_OUT_RATE * 30) / 1000;  // 30ms 的样本数
int16_t outAcc[kOutChunk];
int accLen = 0;

// 每轮解码产出后：
for (每个输出样本 s) {
  outAcc[accLen++] = s;
  if (accLen >= kOutChunk) { sink.Write(outAcc, accLen); accLen = 0; }
}
```

**配套改 I2S 参数**（4 个描述符 × 30 ms = 120 ms 硬件缓冲）：

```cpp
i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
chan_cfg.dma_desc_num  = 4;      // 原来是 2，只有 60ms
chan_cfg.dma_frame_num = 480;    // 16k 下 = 30ms；等于 kOutChunk
chan_cfg.auto_clear    = true;   // 欠载填 0（静音）而非重复旧帧（爆音）
```

**确认**：`underrun` 不变但听感变干净 —— 这条修的是「有数据但喂得不整齐」。

---

## 第 3 条 · 播放任务优先级太低

**症状**：刷新屏幕、连 WiFi、串口打印时卡；负载一高就断。

**根因**：FreeRTOS 抢占式调度，同级/低优先级任务会被 WiFi（优先级 23）、LVGL、loopTask 挤掉。优先级 1~2 时，WiFi 收一个包就能把你的解码循环推迟几十毫秒。

**改法**：

```cpp
// 优先级 5~7：高于 Arduino loopTask(1)，低于 WiFi(23)
// 栈不要低于 8192（里面有 1KB 网络块 + 解码器状态 + 30ms 输出累积区）
xTaskCreatePinnedToCore(RadioWorker, "radioPlay", 12288, nullptr, 6, &h,
                        RADIO_MULTICORE ? 1 : 0);
```

双核芯片上**绑到 WiFi 不用的那个核**（通常核 1），避免和 lwIP 抢同一个核。

**确认**：UI 操作时不再卡；`uxTaskGetStackHighWaterMark` 剩余 ≥ 2KB。

---

## 第 4 条 · 单核芯片绑到了核 1（C3 / S2 上必然踩）

**症状**：一点声音都没有，串口只有 `worker create FAILED` 或任务压根没跑起来。

**根因**：`xTaskCreatePinnedToCore(..., coreID=1)` 在单核芯片上无效 —— 只有 core 0。

**改法**：

```cpp
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS > 1)
  #define RADIO_CORE_PLAY 1
#else
  #define RADIO_CORE_PLAY 0
#endif
```

（本包的 `radio_config.h` 已内置这段判断。）

**确认**：串口打出 `platform=ESP32-C3 cores=1` 且 `worker ready`。

---

## 第 5 条 · 无 PSRAM 却照搬 512 KB 环形缓冲

**症状**：启动就崩 / 反复重启；或串口 `ring alloc failed` 后永久无声。

**根因**：无 PSRAM 的 ESP32 只有约 300 KB 内部 DRAM，WiFi 起来后剩 100 KB 左右。512 KB 必然分配失败，回退内部 RAM 也失败 → `sRing = nullptr` → 后续写空指针。

**改法**（按有无 PSRAM 自动选）：

```cpp
size_t psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
size_t ring  = (psram >= 2 * 1024 * 1024) ? (512 * 1024)   // 有 PSRAM
                                          : (48 * 1024);   // 无 PSRAM：64kbps ≈ 6 秒
if (!sRing) sRing = heap_caps_malloc(ring, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
if (!sRing) { /* 降到 32KB 再试；仍失败则拒绝播放并打印原因 */ }
```

**为什么 48 KB 够**：64 kbps ≈ 8 KB/s，48 KB ≈ 6 秒。WiFi 抖动通常 100~500 ms，6 秒余量远超需要。**盲目加大反而更糟** —— 抢走 WiFi/lwIP 的内部 RAM，收包变慢。

**确认**：串口 `tier=internal-48k`，`free heap` 仍 > 40 KB。

---

## 第 6 条 · 预缓冲太浅

**症状**：刚开播就断续，播十几秒后自己稳定了。

**根因**：预缓冲只攒了不到 1 秒就开声，TCP 慢启动阶段供不上。

**改法**：按目标码率算 2~3 秒的字节量，并且**不得超过 ring 的 45%**（否则永远攒不满 → 死等）：

```cpp
size_t prime = 20 * 1024;                        // ≈2.5s @64kbps
size_t cap   = ring * 45 / 100;
if (prime > cap) prime = cap;
```

同时要有超时兜底（极慢源不能永久静音）：`if (ringLen < prime && millis()-t0 < 3000) 等待;`

**确认**：开播后 1~3 秒出声，之后不再因「起步抖动」断续。

---

## 第 7 条 · 解码缓冲每帧 malloc/free

**症状**：播几分钟后越来越卡；串口 `alloc failed` 连刷。

**根因**：堆碎片化。每次 malloc 4 KB / 16 KB 再 free，跑几十分钟后没有足够大的连续块。

**改法**：`Init()` 里一次性分配，全局复用，进程内**永不 free**：

```cpp
sDecIn  = heap_caps_malloc(4096,  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
sDecOut = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
if (!sDecIn)  sDecIn  = heap_caps_malloc(4096,  MALLOC_CAP_INTERNAL);  // 无 PSRAM 回退
if (!sDecOut) sDecOut = heap_caps_malloc(16384, MALLOC_CAP_INTERNAL);
```

**注意**：DMA / I2S 实时路径的缓冲（PCM 输出）**必须放内部 RAM**，不能放 PSRAM —— PSRAM 的 cache miss 会造成周期性断续。

**确认**：`free heap` 曲线平稳；跑 30 分钟不掉。

---

## 第 8 条 · 在播放关键路径里 printf

**症状**：每秒固定卡一下，频率和日志频率一致。

**根因**：UART 阻塞输出。115200 波特率下，一行 100 字符 ≈ 8.7 ms 阻塞，还会持串口锁。若和 WiFi 日志抢同一 UART，抖动更大。

**改法**：

- 关键路径（解码循环内）**只允许**节流后的错误打印：`if (now - lastLog > 1000) { ...; lastLog = now; }`
- 每帧状态不要打印；用每秒一次的汇总统计。
- 有第二个 UART 的话，把日志挪过去。

**确认**：把日志全关掉，卡顿频率变化 → 就是这条。

---

## 第 9 条 · 播放中写 NVS / Flash

**症状**：调音量、保存设置、OTA 检查的瞬间卡一下。

**根因**：写 Flash 时另一个核访问 flash 会被挂起（cache disabled），持续几十到几百毫秒。解码代码在 flash 里，直接被停。

**改法**：把 `Preferences::put*` / `nvs_commit` 放到「停止播放」或「切台间隙」；不要每调一次音量就写。

**确认**：调音量时不再卡。

---

## 第 10 条 · HTTP 读取块太小

**症状**：`kbps` 抖动大、CPU 占用高、功耗偏高。

**根因**：每次 `read()` 只取 128~256 字节，1 KB 数据要 4~8 次系统调用。TCP 开销 + 任务切换吃满 CPU。

**改法**：单次读 1 KB（栈上 `uint8_t buf[1024]`），读满再处理。

**确认**：同台同码率下 CPU 负载下降，`kbps` 更稳。

---

## 第 11 条 · 软件音量用浮点逐样本乘

**症状**：只在开音量或高码率时卡；16 kbps 单声道没事。

**根因**：每样本一次 float 乘 + 转 int，48 kHz 立体声下每秒近 10 万次，还挤占 I2S 喂数时间。

**改法**：整数乘 + 右移（`(s * vol) >> 7`），或直接调 codec 的硬件音量寄存器（ES8311 支持）。

---

## 第 12 条 · 做了不必要的重采样

**症状**：源是 44.1 kHz、输出也是 44.1 kHz，但 CPU 依然很高。

**根因**：重采样器无条件跑 32 抽头卷积。

**改法**：输入率 == 输出率时直接旁路：

```cpp
bypass = (inRate == 0 || inRate == RADIO_OUT_RATE);
if (bypass) { stepQ = 1u << 16; return; }   // 不建表、不卷积
```

**顺带一条**：输出采样率尽量选和源一致。ES8311 固定 16 kHz 无法改；MAX98357A / PCM5102 可以设 44.1 kHz，直接省掉重采样。

---

## 修复效果对照（本机实测，ESP32-S3 + ES8311）

| 轮次 | 改动 | 结果 |
| --- | --- | --- |
| 13 | 大 ring + 块拷贝 + 定点重采样 | 长播 60 秒稳定，kbps 120~150 |
| 15 | 播放任务改常驻（不反复建/删） | 连切 15 次仍播放，`task create FAILED` = 0 |
| 16 | 输出按 30 ms 成块 + 预缓冲 24 KB + 优先级 6 + DMA 480 | `underrun = 0`，听感无卡顿 |

通用 ESP32（无 PSRAM）上不必追同样的数值，按本文档第 1、2、5、6 条配置即可。

---

## 一页速查

| # | 问题 | 一行修复 |
| --- | --- | --- |
| 1 | WiFi 省电 | `WiFi.setSleep(false)` |
| 2 | 写入粒度太小 | 累积到 `dma_frame_num` 再写，`dma_desc_num=4` |
| 3 | 优先级太低 | 优先级 6，绑到非 WiFi 核 |
| 4 | 单核绑核 1 | `portNUM_PROCESSORS` 判断 |
| 5 | ring 照搬 512 KB | 无 PSRAM 用 48 KB |
| 6 | 预缓冲太浅 | 2~3 秒码率，且 ≤ ring 45% |
| 7 | 反复 malloc | Init 一次性分配 |
| 8 | 循环里 printf | 节流到 1 秒一次 |
| 9 | 播放中写 Flash | 挪到停止后 |
| 10 | read 太小 | 1 KB |
| 11 | 浮点音量 | 整数乘移 |
| 12 | 无谓重采样 | 源率==输出率时旁路 |
