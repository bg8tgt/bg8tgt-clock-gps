# 移植指南：把收音机装进另一个工程

## 0. 移植前核对表

| 项目 | 本工程基线 | 目标不同时改哪里 |
|---|---|---|
| 技术栈 | Arduino-ESP32 + Aily builder（`.build_radio` + ninja） | 纯 ESP-IDF v5.4 需替换 `WiFiClient`/`String`/`Preferences`/`HTTPClient` 为 `esp_http_client`/`nvs`/cJSON；`xTaskCreatePinnedToCore`、`heap_caps_malloc` 可沿用 |
| 主控 | ESP32-S3-WROOM-1-N16R8（16 MB Quad Flash + 8 MB **Octal** PSRAM） | sdkconfig 中 `CONFIG_SPIRAM_MODE_OCT=y`；Flash 16 MB Quad ≤80 MHz |
| 音频输出 | ES8311，固定 **16 kHz 单声道** | 改 `OpenOutput(16000)`、`stepQ` 分母 16000、`fc=8000/inRate` |
| I2S | I2S0，`dma_desc_num=4`、`dma_frame_num=480`、stereo slot，**与小智 TTS 共用** | 独占 I2S 时可重新评估架构，但仍建议从单任务起步 |
| 解码器 | `esp_audio_simple_dec` + `esp_mp3_dec_register()`，AAC 兜底 | 必须显式注册，见 §2 |
| 内部 RAM | 239 KB，最大连续块约 31 KB | 宽裕则可恢复 HTTPS/WSS，源选择范围扩大 |
| 电台数量 | 130，`kMaxStations=160` | `kMaxStations` 必须 ≥ 台数 + 余量 |

## 1. 文件与改动点

| 文件 | 动作 |
|---|---|
| `src/web_radio.h` | 拷入目标工程 `src/`，改 include 路径为目标的 `audio_device_*` 与 `esp_audio_simple_dec.h` 路径 |
| 主入口（本工程 `main.cpp`） | 调用 `Init` / `Loop`；注册网页路由、MCP 工具、按键回调、LCD 刷新 |
| 语音引擎状态机 | 在 `Listening`/`Speaking` → `SetVoiceBusy(true)`，`Idle`/`Standby` → `false` |
| 显示模块 | 新增收音机页；`UpdateRadio(station, state, title, vol, kbps, index, count)` |
| 电台表 | 由 `data/stations.csv` 生成 `kBuiltinUrls[]` / `kBuiltinNames[]` |

## 2. 必须照做的初始化

```cpp
// 1) 输出设备指针（实现 OpenOutput / CloseOutput / Write）
//    内部会分配 512KB ring(PSRAM) + decIn/decOut(PSRAM) + pcmOut(内部RAM)，
//    并创建**常驻**播放任务 RadioWorker（12288B 栈、优先级 6、绑核 1，只创建这一次）
web_radio::Init(g_audio_device_es8311.get());

// 2) 主循环只做状态维护，不放死循环
void loop() { web_radio::Loop(); /* 其他 UI/事件处理 */ }

// 3) 解码器注册在 DoPlay 内、open 之前，只注册一次（static 门闩）
esp_mp3_dec_register();                       // 漏掉则 esp_audio_simple_dec_open 必然失败
esp_audio_simple_dec_cfg_t cfg = {};
cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
esp_audio_simple_dec_open(&cfg, &dec);
```

`Init()` 内部会 `heap_caps_malloc(512*1024, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)` 建 ring，并从 NVS 读回音量与上次选台，最后 `xTaskCreatePinnedToCore(RadioWorker, ...)`。

> **切台不要再建任务**。任何控制入口（网页 / 按键 / MCP）都只调 `PlaySelected(idx)`，内部只做
> `sGen++` + `sWantIndex=idx` + `xTaskNotifyGive()`。每切一台 `xTaskCreate(10240B)` 然后让任务自杀，
> 几十次后内部 RAM 碎片化，`xTaskCreate` 会**永久**返回 `-1`，切台彻底哑掉。
> 详见 `anti-patterns.md` 6.8 与 `success-factors.md` 6.1b。

## 3. 控制入口接入

### 3.1 网页（保持 API 契约）

| 路由 | 返回 / 参数 |
|---|---|
| `GET /radio` | 控制页 HTML（PROGMEM） |
| `GET /radio/api` | JSON：`state,index,vol,kbps,voice,title,station,list[{n,ok}]` |
| `GET /radio/api?lite=1` | 同上但 `list=[]`（轮询用，避免每次拼约 7 KB） |
| `GET /radio/ctl?t=<i>` | 选台（0-based，对应 `stations.csv` 的 `index`） |
| `GET /radio/ctl?c=prev\|next\|stop\|scan\|toggle` | 控制命令。注意 **没有 `c=play`**，播放用 `t=` 或 `toggle` |
| `GET /radio/ctl?v=<0..100>` | 收音机软件音量 |

网页首次加载调 `load(true)` 取全量节目单，之后每 3 秒 `load(false)` 只取状态；服务端 `String::reserve(9000)` 预分配。

### 3.2 MCP / 语音（小智）

注册 `self.radio.play` / `stop` / `next` / `prev` / `scan` / `set_volume` / `toggle` / `get_status` / `get_stations` / `play_by_name`，回调里映射到 `web_radio::*` API。另可注册 `self.screen.get_page` 等设备查询工具。

### 3.3 板载按键

- 短按 A/B：`BUTTON_SINGLE_CLICK` → 收音机页切台 / 其他页翻页
- 长按 A/B：`BUTTON_LONG_PRESS_START` + `BUTTON_LONG_PRESS_HOLD` → 系统硬件音量 ±5（0~100），回调内 `millis()` 做 200 ms 软件节流
- 回调必须是**文件作用域无捕获函数**；`iot_button` 是 C 回调
- 两套音量语义要讲清：长按调 ES8311 硬件总音量（影响小智+收音机），网页滑块调收音机软件音量（只影响电台）

### 3.3b 双击与 BOOT（第十二轮新增）

- 双击 A/B：注册 `BUTTON_DOUBLE_CLICK` → `web_radio::Toggle()`（暂停/继续）。库保证单击与双击互斥。
- BOOT：统一走 `WakeAssistant()`（回主菜单 + 停电台释放音频 + 清 busy + 重试额度复位 + `Advance()`）。**不要在 BOOT 回调里只调 `Advance()`**，电台播放时会唤不醒小智。
- 网页 `/cmd?k=wake` 与 MCP `self.system.wake` 也调用同一入口，保证三种方式行为一致。

### 3.3c MCP 完全控制清单（共 35 个工具）

| 分类 | 工具 |
|---|---|
| 电机 | `go_forward` / `go_back` / `turn_left` / `turn_right` / `stop` / `set_speed` / `set_steering` / `vector` |
| 收音机 | `play`(index 0~129) / `stop` / `next` / `prev` / `scan` / `set_volume` / `toggle` / `get_status` / `get_stations`(offset/limit 分页) / `play_by_name` |
| 屏幕 | `set_page` / `get_page` / `set_brightness` / `get_brightness` |
| 音量/LED | `self.audio_speaker.set_volume` / `get_volume`、`self.led.set` / `get` |
| 网络 | `set_wifi` / `set_hotspot` / `get_status` |
| 系统 | `get_car_status` / `get_status` / `get_diag` / `wake` / `clear_wifi` / `reboot` |

扩容节目单后必须同步 `self.radio.play` 的 `index.max`，否则小智点不到新增台。

### 3.4 LCD

`UpdateRadio()` 需要 `index` 与 `station_count` 来换算刻度指针与以当前台为中心的 5 个预设卡片。vol 参数传系统硬件音量，长按才有实时反馈。

## 4. 语音共存（不可省略）

```cpp
case ChatState::kListening:
case ChatState::kSpeaking:  web_radio::SetVoiceBusy(true);  break;
case ChatState::kIdle:
case ChatState::kStandby:   web_radio::SetVoiceBusy(false); break;
```

模块内部只在写 I2S 前判断 `sVoiceBusy`，网络读取与解码始终运行。**禁止在主循环或播放任务开头因 busy 而 `continue`。**

## 5. 编译与烧录

```bash
# Aily builder：编译的是 .build_radio/main.cpp 预处理副本，改了源文件必须同步
cp sketch/src/main.cpp .build_radio/main.cpp

export PATH="/c/Users/Administrator/AppData/Local/aily-project/tools/esp-x32@14.2.0/bin:/c/Users/Administrator/AppData/Local/aily-project/tools/esptool_py@5.3.1:$PATH"
NINJA="C:/Users/Administrator/AppData/Local/aily-project/npm-global/node_modules/@aily-project/aily-builder/ninja/ninja.exe"
cd .build_radio && "$NINJA"

esptool.exe --chip esp32s3 --port COM5 --baud 460800 --before default_reset --after hard_reset \
  write_flash -z --flash_mode dio --flash_freq 40m --flash_size 16MB \
  0x0 main.bootloader.bin 0x8000 main.partitions.bin 0xe000 boot_app0.bin 0x10000 main.bin
```

- `web_radio.h` 是头文件，改动自动触发依赖重编；`main.cpp` 必须手动 `cp`。
- 烧录中途若报 `No more data to read from the serial port` 或 `port is busy`：多为 USB-Serial-JTAG 重枚举。等几秒确认端口 `PORT_FREE` 后**降波特率**重试（921600 → 460800），不要连续强试。
- 下载优先 USB-Serial-JTAG（GPIO19/20）或 UART0（GPIO43/44），见勘误 USBOTG-4289。
- 最终校验必须出现 `Hash of data verified.`

## 6. 验证清单（必须实际听音）

- [ ] 上电放任意台，**连续听 ≥ 60 秒**不静音、不慢放、不变调
- [ ] 切 3~5 个不同采样率/码率的台（32k / 44.1k / 48k），每台 ≥ 10 秒
- [ ] 小智唤醒说话：语音期间电台让路，说完后**无缝恢复出声**（不是 0 kb）
- [ ] 长按 A/B 音量有反馈；短按切台不误触发
- [ ] 网页首次加载列出全部 130 台，点选能播放；lite 轮询不丢列表
- [ ] **连续快切 15 次（0.9 s 间隔，含连不上的台）仍能出声**，串口 `task create FAILED` 必须为 0
- [ ] 切到一个慢/无效台：1~4 秒内自动跳下一台或回「停止」，再切任意可用台能立即播放
- [ ] BOOT 唤醒后电台回「停止」且不会被自动重开；随后再选台仍能出声
- [ ] 翻页无空白页；LCD 收音机页刻度/预设随选台变化
- [ ] 无重启、无 canary、无 `decoder open failed` / `alloc failed` / `task create FAILED` / `TLS connect FAILED`
- [ ] `python scripts/verify_radio_math.py` 全部通过

> 历次最贵的教训：「状态播放中 + kbps 正常 + 无崩溃」**不等于**有声音。第七轮永久静音就是这样藏了很多轮。

## 7. 出问题时按这个顺序查

1. 听感：完全无声 / 响一下就静 / 慢放 / 卡顿 / 0 kb —— 对应 `success-factors.md` 十五轮表定位
2. 串口日志：`printf` 可见？`mp3 reg` / `mp3 open` / `>>> PLAYING` / `primed ring=` 是否都出现
3. 切台死活：`task create FAILED -1` 出现 → 说明又回到了「每趟新建任务」模型，改常驻（`anti-patterns.md` 6.8）
4. 切台后 kbps 恒 0：看所有 `loop exit` 是否都是 `sStopReq=1` → worker 开播前忘了清 `sStopReq`
5. 数学：`scripts/verify_radio_math.py` 复算溢出周期与时长守恒
6. 源：`curl -m 6 -o /dev/null -w "%{http_code}|%{content_type}" <url>` 必须 200 + audio/mpeg
7. 架构：是否有人偷偷引入了双任务 / PCM 环 —— 立刻回退
8. 对照：烧回已知稳定版，若稳定则问题在新改动；一次只改一个变量
