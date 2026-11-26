# 04 · FreeRTOS 调优：双核、栈、优先级、看门狗

这一层的错误不会让程序崩溃，而是让**界面卡、触摸迟钝、声音断**。
本工程花了三个版本才定位到"worker 抢占 loop"这一个根因。

---

## 1. 双核划分（最重要的一个决定）

```
core0：WiFi / lwIP 任务 + 音频 worker（prio 6）
core1：Arduino loop()（UI 刷新 + 触摸采样，prio 1）+ DAC 定时器 ISR
```

### 1.1 错误示范与真实症状

v1.7.22 把 worker 绑在 **core1**（"应用核"），prio 6：

| 症状 | 原因 |
|---|---|
| 界面严重卡顿、整屏刷新一顿一顿 | 整屏刷新 ~15ms@80MHz 被 prio6 抢占 |
| 触摸灵敏度极差、经常点不动 | 8ms 触摸采样被饿死，XPT2046 的 IRQ 得不到响应 |
| 声音反而正常 | worker 优先，它自己不受影响 |

**这是最坑的地方：声音好、界面烂**，很容易误判为"UI 代码写得差"或"屏幕太慢"。

### 1.2 正确做法

```cpp
#define RADIO_PLAY_CORE  0     // 与 WiFi/lwIP 同核，WIFI 大部分时间在阻塞等 DMA，有空隙
#define RADIO_PLAY_PRIO  6
#define RADIO_PLAY_STACK 8192
xTaskCreatePinnedToCore(radioWorker, "radioPlay", RADIO_PLAY_STACK, nullptr,
                        RADIO_PLAY_PRIO, &radioTaskH, RADIO_PLAY_CORE);
```

迁核后实测：

```
迁移前 st 响应 1.8~2.1s（脚本判成 2 秒）
迁移后 st 响应 166~171ms 稳定
```

### 1.3 为什么不是"音频核 = core1"

ESP32 双核的惯例分工是 **core0 协议栈 / core1 应用**。但 Arduino 框架把 `loop()` 钉在 core1，
而 UI + 触摸是**硬实时**的（用户能感知 30ms 以上的延迟），音频 worker 反而是**软实时**
（有 743ms 环形缓冲做后盾）。所以把缓冲厚的那个放 core0 跟 WiFi 挤，把缓冲薄的 UI 独占 core1。

> C3 只有单核，这个方案不成立：必须靠 `vTaskDelay(1)` 主动让出 + 把输出环加到 ≥1.5s。

---

## 2. 任务栈：实测，不要猜

```cpp
dlogf("[RADIO] worker stack hwm=%u B",
      (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
```

实机输出 `hwm=12232/16384` → **峰值只用了 4152 字节**，于是从 16384 减到 8192，
仍留 4KB 余量，省下 8KB heap（无 PSRAM 板子上这 8KB 很关键）。

经验值：
- 只做 socket + 解码调用：**6144** 足够
- 内含 `String` 拼接、`printf`、TLS 握手：**8192**
- 跑 HLS + TS 解析 + AAC：**10240**
- 带 Web 服务器 / OTA：**12288**

**必须实测**。栈溢出在 ESP32 上的表现是"随机重启 + 无 panic 信息"或"变量莫名变 0"，
比崩溃更难查。开启：
```
CONFIG_FREERTOS_CHECK_STACKOVERFLOW_CANARY=y
CONFIG_COMPILER_STACK_CHECK_MODE_NORM=y   // 开发期用，量产可关
```

---

## 3. 优先级

| 任务 | 优先级 | 理由 |
|---|---|---|
| WiFi / lwIP | 18~23（系统） | 不能动 |
| 音频 worker | **6** | 高于 loop(1)，低于协议栈 |
| Arduino loop（UI/触摸） | 1 | 框架默认 |
| 空闲任务 | 0 | — |

- worker 不要设到 10 以上：会压过 lwIP 的 TCP/IP 任务，导致 ACK 延迟 → 吞吐反而下降。
- 不要在 worker 里用 `vTaskDelay(0)`：不释放 CPU，等于忙等。用 `vTaskDelay(1)`（1 tick，
  默认 1ms @1000Hz）。

---

## 4. 看门狗：**别订阅硬件 TWDT**

### 4.1 为什么

ESP-IDF 的 Task Watchdog 默认 5s。而网络层合法阻塞叠加就超了：

```
DNS 首次解析   最长 10s
connect        3s
HTTP header    4s
单次 send      2s
```

订阅 TWDT → 正常连接过程就 `abort()` → 用户看到"点播放就重启"。

### 4.2 用软看门狗

```cpp
#define RADIO_WDT_FEED()  do { radioWdtFeedMs = millis(); } while (0)

// worker 循环里每圈打点，且在**每个长阻塞之前**打点
RADIO_WDT_FEED();          // DNS 前
RADIO_WDT_FEED();          // connect 前
// 读失败/超时也要喂，否则重连风暴被误判成卡死
if (got <= 0) { vTaskDelay(1); RADIO_WDT_FEED(); continue; }
```

`radioLoop()`（在 core1）检查：`millis() - radioWdtFeedMs > 15000` → 跨任务
`radioClose()` 强行关 socket 解除阻塞。

### 4.3 关键点

- 打点宏必须定义在**第一个使用点之前**（本工程曾因为宏定义在使用点之后而编译失败）。
- 会话结束要 `radioWdtFeedMs = 0` 关闭监控，否则 idle 期会被误判超时。
- 强杀 socket 后 worker 会从 `read` 返回 -1，走正常错误分支，不会崩。

---

## 5. `app_main()` / `setup()` 的边界

```cpp
void setup() {
  Serial.begin(115200);
  ...初始化外设...
  radioLoad();              // 只读配置、分配缓冲、建任务
  radioWorkerStart();       // 内部 xTaskCreatePinnedToCore 后立即返回
}

void loop() {
  // UI 刷新 + 触摸 + 状态轮询，单次执行时间 < 20ms，绝无 while(1)/delay(1000)
}
```

- **禁止在 `setup()` 里等网络**（`while (WiFi.status() != WL_CONNECTED)`）。
  表现是开机黑屏 5~10 秒，用户以为坏了。改成状态机：先显示 UI，联网在后台推进。
- `loop()` 里单次迭代 > 30ms 就会让触摸丢点。耗时操作（OTA、扫描 WiFi）要拆成状态机。

---

## 6. 跨任务共享数据的三种安全模式

音频工程里所有诡异 bug 基本都是这里出的。

### 6.1 单变量：`volatile` + 单写单读

```cpp
volatile int radioWant = -1;       // loop 写、worker 读
volatile uint32_t radioGen = 0;    // 代际号，防止"停了又响"
```

`int` 在 ESP32 上是原子读写，够用。**不要**对 `String` / 结构体用这招。

### 6.2 字符串：双缓冲 + 版本号（见 `03-network-stream.md` §4.3）

### 6.3 环形缓冲：head/tail 各自单写

```cpp
volatile uint16_t dacHead, dacTail;     // 生产者只写 head，消费者只写 tail
```

这是无锁 SPSC 队列的标准做法：**永远不要在两个任务里同时改 head**。

### 6.4 绝对禁止

| 反模式 | 后果 |
|---|---|
| loop 里 `decStopAll()` 而 worker 还在解码 | 状态撕裂 → `Guru Meditation` |
| ISR 里 `dacStop()`（含 `timerEnd`） | 死锁/崩溃 |
| ISR 里 `printf` / `Serial.print` | 阻塞 + 可能死锁 |
| ISR 里写 NVS / Flash | 必然崩溃（Flash 操作会禁用 cache） |
| worker 里调 UI 绘制（`tft.xxx`） | SPI 总线竞争 + 卡顿 |

---

## 7. 卡顿定位方法论（照这个顺序，别凭感觉改代码）

1. **先看 `underrun`**：不增长 = 音频链路没问题，卡顿在 UI 侧；增长 = 供给不足。
2. **再看 `kbps`**：与 underrun 同步掉 → 网络；一直正常但 underrun 涨 → 解码补给。
3. **加水位日志**：`dacRingUsed()` 与输入环 `avail()`。
   实机发现 `used` 掉到 1.4KB 而 `kbps` 正常 → 瓶颈在解码补给而非网络。
4. **加响应时间探针**：串口发 `st`，测从发送到回包的时间。
   这个数字直接反映 loop 是否被抢占（正常 166~171ms，被抢占时 1.8~2.1s）。
5. **最后才怀疑网络**。90% 的"卡顿"是自己代码里的阻塞，不是网速。

---

## 8. 自检清单

- [ ] worker 绑 core0、prio 6；UI 独占 core1
- [ ] 栈用 `uxTaskGetStackHighWaterMark` 实测过，不是拍脑袋
- [ ] 硬件 TWDT 未订阅；软看门狗 15s + 每个阻塞前打点
- [ ] `loop()` 单次迭代 < 30ms，无 `delay(1000)`、无 `while(1)`
- [ ] 解码器的 start/stop 只在 worker 自身上下文调用
- [ ] 字符串跨任务用双缓冲 + 版本号
- [ ] ISR 里只有搬运（读到局部变量 → 写 DAC/寄存器）
- [ ] 有 `underrun` / `kbps` / 水位三项日志，能一眼区分网络问题与解码问题
