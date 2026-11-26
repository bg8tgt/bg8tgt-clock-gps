# 把收音机接进你自己的工程

目标：30 分钟内让一块新板子出声。**先跑通最小骨架，再加 UI。**

---

## 1. 文件清单与包含顺序

```
main.cpp
  #include <Arduino.h>
  #include <WiFi.h>              // 必须先于 radio_manager.h
  #include <WiFiClientSecure.h>
  #include <Preferences.h>
  #include <lwip/sockets.h>
  #include "lwip/dns.h"
  #include "ESP_I2S.h"           // 用 I2S 时
  #include "radio_manager.h"     // 内部会 include radio_decoder.h
  #include "radio_view.h"        // 可选：TFT 播放页
```

`radio_decoder.h` **不要**在 `main.cpp` 里单独 include —— 它由 `radio_manager.h`
在 `radioHttpOpen()` 之后包含（依赖其 `static` 函数）。

---

## 2. 你需要改的 4 个变量（在 `radio_manager.h` 内部，不用外部提供）

这 4 个变量由 `radio_manager.h` 自己定义，默认值是**本工程那块 32E 板**的接线。
换板子只改这里：

```cpp
int  audioDacPin  = 26;     // 32E: 25/26；★ S3: 只有 17/18
int  audioAmpPin  = 4;      // 功放使能脚，没有功放填 -1
bool audioAmpHigh = true;   // true = 高电平使能；低有效填 false
int  audioDacRate = 22050;  // 运行时由解码器自动更新，初值随意
```

除此之外**没有别的前置依赖**——网络、解码、任务、缓冲全在头文件内部自洽。
唯一的外部条件是 **WiFi 必须已连上**（`radioSession()` 内部检查 `WiFi.status()`）。

> 如果你确实想从外部传进来，把这 4 行改成 `extern` 并在 `main.cpp` 定义即可，
> 但没必要，反而多一处不一致的风险。

---

## 3. 五步接入

### 第 1 步：库

Arduino 库管理器装 **`arduino-libhelix`**（作者 pschatzmann）。
它同时提供 `MP3DecoderHelix.h` 与 `AACDecoderHelix.h`。

### 第 2 步：改三个宏（`radio_manager.h` 顶部）

```cpp
#define RADIO_PLAY_CORE  0        // 双核板绑 core0；C3 只能 0
#define RADIO_PLAY_PRIO  6
#define RADIO_PLAY_STACK 8192     // 跑 HLS 建议 10240
```

### 第 3 步：改电台表

`radio_manager.h` 里的 `kDefaultStations[]`，格式 `{"台名", "流地址"}`。
或者直接改 `assets/radio/stations.csv` 后用脚本生成：

```python
import csv
rows = list(csv.DictReader(open('stations.csv', encoding='utf-8')))
for r in rows:
    name, url = r['台名'].replace('"',''), r['流地址'].replace('"','')
    print(f'  {{"{name}", "{url}"}},')
```

**加台前必须实测能播**。猜出来的频道 id 会表现为"点了没声音"，
比报错更难查（服务器返回 404 的 HTML，被当音频喂解码器）。

### 第 4 步：`setup()` 里初始化

```cpp
void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);              // ★ 省电模式会让延迟飙到 300ms+
  WiFi.begin(SSID, PASS);

  radioLoad();          // 读 NVS / 载入默认表
  // 等 WiFi 连上再启动（也可以放到 loop 里的状态机，避免开机黑屏）
  while (WiFi.status() != WL_CONNECTED) delay(200);
  radioWarmupDns();     // 预热 DNS，减少首次连接失败
  radioWorkerStart();   // 分配环 + 预热解码器 + 建任务（立即返回）
}

void loop() {
  radioLoop();          // 码率统计 / 自愈 / 电平显示
  // ...你自己的 UI / 触摸...
  delay(5);
}
```

### 第 5 步：控制播放

```cpp
radioTune(0);          // 播第 0 台
radioTune(radioIndex + 1);   // 下一台
radioStop();           // 停止（立即返回，不阻塞）
radioVolumeUp();       // 音量
radioSetStation(n, "台名", "http://...");   // 编辑表项
radioSave();           // 落 NVS
```

---

## 4. 三种集成深度

| 深度 | 需要文件 | 工作量 | 效果 |
|---|---|---|---|
| 只出声 | `radio_manager.h` + `radio_decoder.h` + `minimal_main.cpp` | 30 分钟 | 串口命令控制播放，无屏幕 |
| 加屏幕 | 上面 + `radio_view.h` + `ui_widgets.h` + `cjk_font.h` | 2 小时 | 完整播放页 + 中文台名 |
| 全功能 | 上面 + 自己的菜单/设置/OTA | 1~2 天 | 产品级 |

---

## 5. 裁剪指南（不要硬删，会连带出错）

| 想删的东西 | 正确做法 |
|---|---|
| TFT 播放页 | 删 `radio_view.h` 的 include，保留 `radio_manager.h`。**不要**动 `radio_manager.h` 里的任何代码 |
| HLS 支持 | 删 `radio_decoder.h` 里 `HLS_*` 分支 + AAC 环；`RS_HLS` 类型的台会播不了 |
| PCM 中继（8099 端口） | 删 `radioPcmService()` 及其调用；不影响主流播放 |
| I2S 路径 | 只留 DAC；删 `RADIO_I2S_ENABLE` 相关分支 |
| 中文电台名 | 台名改英文，`cjk_font.h` 整个不用（省 8KB Flash） |

---

## 6. 换成 I2S 功放要改哪里

只有 `radio_manager.h` 里 `dacPushSample()` 之后的一段：

```cpp
// 现在：攒够 DAC_PRIME 才 dacActive = true（保留，用于 UI 显示"已开播"）
// 改为：把样本写进 I2S
static inline void dacPushSample(int32_t v) {
  int16_t s16 = (int16_t)v;
  int16_t frame[2] = { s16, s16 };            // 单声道复制双声道
  radioI2S.write((uint8_t*)frame, sizeof(frame));
  if (!dacActive) dacActive = true;
}
```

同时：
- 删 `dacStart()/dacStop()/dacIsr()/dacTimer` 与 `dacRing`
- 保留 `audioUnderruns` 的语义（I2S 写失败/超时时 +1）
- `dacSetRate()` 改为 `i2s.end(); i2s.begin(I2S_MODE_STD, rate, 16BIT, STEREO);`
- DMA 缓冲用 `heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)`

---

## 7. 快速验证是否接对了

```cpp
// 在 loop 里每 5 秒打印
Serial.printf("[CHK] st=%d kbps=%d used=%d underrun=%u state=%d\n",
              radioPlaying(), radioKbps, (int)dacRingUsed(),
              (unsigned)audioUnderruns, (int)radioState);
```

| 现象 | 判断 |
|---|---|
| `kbps=0` 且 `used=0` | 网络层没通（DNS / 状态码 / socket） |
| `kbps>0` 但 `used=0` | 解码器没工作（begin 失败 / 格式不支持） |
| `used>0` 但没声音 | 音频输出层（功放使能 / DAC 引脚 / 采样率） |
| `underrun` 持续涨 | 输出环太小，或 worker 被抢占 |

---

## 8. 一句话总结

**先把 `kbps / used / underrun` 三个数字打出来**，再动手改代码。
这三个数字能把"没声音"精确定位到网络 / 解码 / 输出三层中的某一层，
比看代码猜快十倍。
