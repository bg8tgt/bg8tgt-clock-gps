# API 速查（通用版）

命名空间 `web_radio`，全部 `inline`，单头文件。相对 S3 专用版，**只有 `Init()` 的参数类型变了**，其余 API 完全一致。

---

## 1. 生命周期

| 函数 | 说明 | 注意 |
| --- | --- | --- |
| `void Init(radio_sink::RadioSink* dev)` | 分配缓冲（按平台自动选大小）、读 NVS、加载电台表、创建常驻播放任务 | 必须在 WiFi 连上后调用；**只调一次** |
| `void Loop()` | 码率统计、状态看护、任务兜底重建 | 每次 `loop()` 都调，配 `delay(10)` |
| `void StartScan()` | 异步探测电台可用性 | 播放/缓冲中调用会被忽略 |

`Init()` 创建 `radioPlay` 任务：栈 `RADIO_STACK_PLAY`（默认 12288）、优先级 `RADIO_PRIO_PLAY`（默认 6）、绑核 `RADIO_CORE_PLAY`（双核 1 / 单核 0），**永不删除**。

---

## 2. 播放控制

| 函数 | 说明 |
| --- | --- |
| `void PlaySelected(int index = -1)` | 播放指定台；`-1` = 重播当前。非阻塞，只登记请求 + 唤醒任务 |
| `void Stop()` | 停止。阻塞最多 1500 ms 等音频设备释放（给 TTS 让路） |
| `void Next()` / `void Prev()` | 上/下一台，首尾回绕 |
| `void Toggle()` | 播放中 → 停；否则 → 播 |

连续快切安全：每次切台 `sGen++`，旧的一趟自行收尾，只有最后一次生效。

---

## 3. 状态查询

| 函数 | 返回 |
| --- | --- |
| `State GetState()` | 状态枚举 |
| `UiData Snapshot()` | 全量 UI 数据（推荐，避免多次读取中间态） |
| `int StationCount()` / `int AvailableCount()` | 电台数 |
| `Station StationAt(int i)` | 第 i 台副本；越界返回空 |
| `bool IsScanned()` | 是否完成过一次扫描 |
| `const char* StateText(State)` | `停止 / 搜台中 / 连接中 / 播放中 / 错误` |
| `bool VoiceBusy()` | 语音是否占用音频 |

```cpp
enum class State { kIdle, kScanning, kBuffering, kPlaying, kError };

struct UiData {
  State state; int index; int count; int volume; int kbps;
  String title; String station_name; bool voice_busy;
};
struct Station { String name; String url; bool ok; int probes; };
```

---

## 4. 语音共存与音量

| 函数 | 说明 |
| --- | --- |
| `void SetVoiceBusy(bool)` | `true` = 让出音频设备；`false` = 恢复 |
| `void SetVolume(int 0~100)` | 软件音量，写 NVS 持久化 |

时序必须「先 `SetVoiceBusy(true)`，再打开 TTS 输出」，否则两边抢 I2S 出杂音。

---

## 5. 配置宏（`radio_config.h`）

| 宏 | 默认 | 说明 |
| --- | --- | --- |
| `RADIO_OUT_RATE` | 16000 | 输出采样率。改这一处，重采样/输出/抗混叠全跟着变 |
| `RADIO_RING_KB` | 0（自动） | 环形缓冲 KB。0 = 有 PSRAM 512 / 无 PSRAM 48 |
| `RADIO_PRIME_KB` | 0（自动） | 预缓冲 KB。0 = 20 KB 或 ring 的 45% |
| `RADIO_STACK_PLAY` | 12288 | 播放任务栈，不低于 8192 |
| `RADIO_PRIO_PLAY` | 6 | 高于 loopTask(1)、低于 WiFi(23) |
| `RADIO_STACK_SCAN` / `RADIO_PRIO_SCAN` | 6144 / 1 | 扫描任务 |
| `RADIO_CORE_PLAY` / `RADIO_CORE_SCAN` | 自动 | 双核 1/0，单核 0/0 |
| `RADIO_MULTICORE` | 自动探测 | 可强制 0/1，用于在双核板上验证单核路径 |
| `RADIO_I2S_BCLK/WS/DOUT/MCLK` | 26/25/22/-1 | **必按板子改** |

编译期常量 `RADIO_OUT_CHUNK = RADIO_OUT_RATE * 30 / 1000`（30 ms 样本数，同时是 I2S 描述符帧数）。

---

## 6. 输出层（`radio_sink.h`）

```cpp
class RadioSink {
  virtual bool     OpenOutput(uint32_t rate);
  virtual void     CloseOutput();
  virtual size_t   Write(const int16_t* pcm, size_t samples);  // samples = 采样点数
  virtual uint32_t output_sample_rate();
};
```

两种现成实现：

| 类 | 用途 |
| --- | --- |
| `radio_sink::I2sSink` | 自带通用 I2S 输出（`i2s_std`，全系可用，STEREO 双写兼容经典 ESP32） |
| `radio_sink::ObjectSink<T>` | 包装你已有的 codec 对象（如 `ai_vox::AudioDeviceEs8311`），只要它有上面 4 个同名方法 |

`I2sSink` 的 DMA 配置：`dma_desc_num=4`、`dma_frame_num = RADIO_OUT_CHUNK`、`auto_clear=true` → 120 ms 硬件缓冲。

---

## 7. 内部资源（排查用）

| 资源 | 大小 | 位置 |
| --- | --- | --- |
| `sRing` | 512 KB（有 PSRAM）/ 48 KB（无） | 优先 PSRAM，失败回退内部，再失败降到 32 KB |
| `sDecIn` / `sDecOut` | 4 KB / 16 KB | 同上 |
| `sPcmOut` | 8 KB | **内部 RAM**（I2S 实时路径，不能放 PSRAM） |
| 重采样表 | 32 KB | PSRAM，失败回退内部 |
| 网络读缓冲 | 1 KB（栈上） | 内部 |

NVS 命名空间 `"movecar_radio"`，键 `vol` / `idx`。要避免与其他模块冲突，改 `detail::kNvs()` 一处。

---

## 8. 最小示例

```cpp
#include "radio_sink.h"

static radio_sink::I2sSink g_sink;

void setup() {
  WiFi.begin("ssid", "pass");
  while (WiFi.status() != WL_CONNECTED) delay(200);
  WiFi.setSleep(false);

  web_radio::Init(&g_sink);
  web_radio::PlaySelected(0);
}

void loop() {
  web_radio::Loop();

  static uint32_t t = 0;
  if (millis() - t > 5000) {
    t = millis();
    auto d = web_radio::Snapshot();
    Serial.printf("%s idx=%d kbps=%d %s\n",
                  web_radio::StateText(d.state), d.index, d.kbps, d.station_name.c_str());
    web_radio::Next();
  }
  delay(10);
}
```

---

## 9. 诊断日志

| 日志 | 含义 |
| --- | --- |
| `platform=ESP32-C3 cores=1 psram=0 B tier=internal-48k` | 启动时打印，确认平台识别正确 |
| `buffers ring=0x..(49152 B) prime=20480 ...` | 实际分配的缓冲大小 |
| `FATAL: buffer alloc failed, radio disabled` | 内存不足，看日志里的 free/largest |
| `worker ready (persistent, stack once)` | 常驻任务创建成功（**只应出现一次**） |
| `worker create FAILED at boot` | 多半是单核绑核 1 或内存不足 |
| `switch -> n (gen=x)` | 切台请求登记 |
| `auto-skip dead station -> n` | 坏台自动跳过 |
| `watchdog: clear sticky state -> IDLE` | 错误状态粘滞被清理 |
| `play refused: buffers not ready` | Init 分配失败，播放被拒绝 |
