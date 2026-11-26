# API 速查

命名空间 `web_radio`，全部 `inline`，单头文件（`#pragma once`）。下表是**全部**公开入口 —— 没有隐藏接口。

---

## 1. 生命周期

| 函数 | 说明 | 注意 |
| --- | --- | --- |
| `void Init(ai_vox::AudioOutputDevice* dev)` | 初始化：分配 512 KB PSRAM 环形缓冲 + 3 块解码缓冲，读 NVS 配置，加载内置电台表，**创建常驻播放任务** | 必须在 WiFi 连上之后、`loop()` 之前调用一次。**只能调一次**（重复调会泄漏 task） |
| `void Loop()` | 码率统计、状态看护、常驻任务兜底重建 | 必须每次 `loop()` 都调用，建议 `delay(10)` |
| `void StartScan()` | 异步探测电台可用性（`radioScan` 任务，6 KB 栈 / 优先级 1 / 核 0） | 播放或缓冲中调用会被忽略（避免抢网络 + 覆盖状态） |

`Init()` 创建的任务：`radioPlay`，12 KB 栈 / 优先级 6 / 绑核 1，**整个固件生命周期只创建一次，永不删除**。

---

## 2. 播放控制

| 函数 | 说明 |
| --- | --- |
| `void PlaySelected(int index = -1)` | 播放指定台；`-1` 表示重播当前台。内部只做「登记请求 + 递增代际 + 唤醒任务」，**不阻塞、不建任务** |
| `void Stop()` | 停止播放。会阻塞最多 1500 ms 等 ES8311 释放（给 TTS 让路），超时不强杀任务 |
| `void Next()` | 下一台（到末尾回绕到 0） |
| `void Prev()` | 上一台（到 0 回绕到末尾） |
| `void Toggle()` | 当前在播放/缓冲 → `Stop()`；否则 → `PlaySelected()` |

连续快速切台是安全的：每次切台 `sGen++`，旧的一趟播放发现代际变了就自行收尾，只有最后一次请求生效。

---

## 3. 状态查询

| 函数 | 返回 |
| --- | --- |
| `State GetState()` | 当前状态枚举 |
| `UiData Snapshot()` | 一次性取全量 UI 数据（推荐，避免多次读取中间态） |
| `int StationCount()` | 电台总数（含 radio-browser 动态补充） |
| `int AvailableCount()` | 同上（历史别名） |
| `Station StationAt(int i)` | 第 i 个电台的副本；越界返回空对象 |
| `bool IsScanned()` | 是否完成过一次扫描 |
| `const char* StateText(State s)` | 中文状态文案：`停止 / 搜台中 / 连接中 / 播放中 / 错误` |
| `bool VoiceBusy()` | 语音是否正占用喇叭 |

### `enum class State`

```cpp
kIdle       // 停止
kScanning   // 搜台中
kBuffering  // 连接/预缓冲（切台后立刻进入，用来冲掉 LCD 上的「错误」）
kPlaying    // 播放中
kError      // 出错（1 秒内无播放会被 Loop() 自动清回 kIdle，不会粘在 UI 上）
```

### `struct UiData`

```cpp
State  state;         // 状态
int    index;         // 当前台号，-1 = 无
int    count;         // 电台数
int    volume;        // 软件音量 0~100
int    kbps;          // 实时码率（每秒算一次）
String title;         // ICY StreamTitle（曲目名）
String station_name;  // 当前电台名
bool   voice_busy;    // 语音占用中
```

### `struct Station`

```cpp
String name;    // 台名
String url;     // 直连地址
bool   ok;      // 探测结果
int    probes;  // 已探测次数
```

---

## 4. 语音共存

| 函数 | 说明 |
| --- | --- |
| `void SetVoiceBusy(bool busy)` | `true` = 语音要说话，电台静音并让出 ES8311；`false` = 恢复 |
| `void SetVolume(int vol)` | 软件音量 0~100（内部夹紧），写入 NVS 持久化 |

调用时序必须是「先 `SetVoiceBusy(true)`，再 `OpenOutput()` 给 TTS」，否则两边抢 I2S 会出杂音。

---

## 5. 编译期常量（要改就改这里）

| 常量 | 值 | 含义 |
| --- | --- | --- |
| `detail::kRingSize` | `512 * 1024` | 网络字节环形缓冲，放 PSRAM。**低于 96 KB 会因网络抖动卡顿** |
| `detail::kPrimeBytes` | `24 * 1024` | 预缓冲阈值，攒够才开声（约 3 秒 64 kbps 音频） |
| `detail::kOutChunk` | `480` | 输出累积块 = 30 ms @16 kHz = **正好一个 I2S DMA 描述符**。改小会卡顿 |
| `kBuiltinStationCount` | 由表长度推导 | 内置电台数（当前 130） |
| `kMaxStations` | `160` | 电台表上限，静态 `.bss` 约 5 KB |

NVS 命名空间：`"movecar_radio"`，键 `vol`（音量）、`idx`（上次电台）。改名可避免与其他模块冲突，改 `detail::kNvs()` 一处即可。

---

## 6. 内部缓冲与任务（排查用）

| 资源 | 大小 / 参数 | 位置 |
| --- | --- | --- |
| `sRing` | 512 KB | PSRAM（失败回退内部） |
| `sDecIn` | 4 KB | PSRAM |
| `sDecOut` | 16 KB | PSRAM |
| `sPcmOut` | 8 KB | **内部 RAM**（I2S 实时路径，不能放 PSRAM） |
| 网络读缓冲 | 1 KB（任务栈上） | 内部 RAM |
| `radioPlay` 任务 | 12288 B 栈 / 优先级 6 / 核 1 | 内部 RAM |
| `radioScan` 任务 | 6144 B 栈 / 优先级 1 / 核 0 | 内部 RAM，用完自杀 |

打印诊断：`[Radio] buffers ...`、`[Radio] switch -> n (gen=x)`、`[Radio] auto-skip dead station`、`[Radio] watchdog: clear sticky state`、`[Radio] worker ready (persistent, stack once)`。

---

## 7. 最小可用示例

```cpp
#include "web_radio.h"

void setup() {
  Serial.begin(115200);
  WiFi.begin(SSID, PASS);                       // 模块不管配网
  while (WiFi.status() != WL_CONNECTED) delay(200);

  InitI2cBus();
  InitEs8311();                                 // 建立 g_audio_device_es8311
  web_radio::Init(g_audio_device_es8311.get());
  web_radio::SetVolume(70);
}

void loop() {
  web_radio::Loop();

  static uint32_t t = 0;
  if (millis() - t > 5000) {                    // 每 5 秒换一台，验证切台不卡死
    t = millis();
    auto d = web_radio::Snapshot();
    printf("state=%s idx=%d kbps=%d %s\n",
           web_radio::StateText(d.state), d.index, d.kbps, d.station_name.c_str());
    web_radio::Next();
  }
  delay(10);
}
```
