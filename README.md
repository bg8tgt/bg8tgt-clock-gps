# BG8TGT-Clock-GPS

ESP32 呼号时钟固件 —— 时钟 / 天气 / GPS / 卫星雷达 / 网络收音机 + Web OTA。

基于 **aily Coder**（Arduino-ESP32）工程，运行于 **ESP32-2432S028R PLUS**（ESP32-WROOM-32E，4MB Flash，无 PSRAM）+ ST7789 2.8" 320×240 触摸屏（XPT2046），DAC 音频输出，可选外接 ATGM336H GPS。当前固件 **v1.7.40**。

> 完整说明见 [docs/README.md](docs/README.md)（引脚、页面/手势、API、NVS、电源策略），修复记录见 [docs/FIXES.md](docs/FIXES.md)，最新发布说明见 [docs/RELEASE_v1.7.40.md](docs/RELEASE_v1.7.40.md)。

## 功能一览

| 模块 | 内容 |
|---|---|
| 时钟页 | 页头 / 日期条 / BJT+UTC 七段 / 状态条 / 6 键悬浮坞；时间源 GPS 优先、NTP 兜底 |
| 天气页 | 高德天气实时 + 4 日预报（Key 配置见下文） |
| GPS / 雷达 | ATGM336H NMEA 解析、校时、卫星表、天空雷达图（默认关闭，网页开启） |
| 网络收音机 | 130 台内置（蜻蜓直连 + RadioParadise），Helix MP3/AAC 解码，HLS/TS 解复用，常驻播放任务、断流重连、软看门狗；网页 / 串口遥控；PC 中继 `tcp/8099` |
| WiFi | 最多 3 组配置 NVS、静默自动连接、屏上键盘配网、AP 配网热点 |
| Web OTA | 状态页 + `/api/*` 诊断（日志环 / 网络 / MTU / I2C / GPS / 音频）、`/update` 固件上传 |
| UI | 「SKY GRADIENT」天空蓝渐变设计系统，16×16 中文点阵（260 字），XPT2046 手势状态机，11 格配置菜单 |

## 目录结构

| 路径 | 说明 |
|---|---|
| `sketch/src/` | 固件源码：入口 `main.cpp`，按模块拆分为 `.h`（`wifi_manager` `weather_manager` `gps_manager` `radio_manager` `radio_decoder` `web_ota` `clock_controller` `clock_view` `*_view` `ui_widgets` `touch_input` `cjk_font`） |
| `sketch/src/User_Setups/` | TFT_eSPI 工程级板级配置 |
| `sketch/libraries/libhelix` | Helix MP3/AAC 解码本地库 |
| `docs/` | 项目说明 / 修复记录 / 维护指引 / 发布说明 / DAC 音频硬件方案 / UI 预览 |
| `portable/esp32-radio-kit/` | 可移植收音机模块提取版（含示例） |
| `radio-esp32-kit/` | 收音机移植文档套件（standalone / universal） |
| `flash_v17xx.bat` | Windows esptool 四分区烧录脚本（需按本机 esptool 路径与 COM 口修改） |
| `package.json` | aily Coder 工程配置（板卡 `@aily-project/board-esp32`，分区 `no_fs`，依赖 `lib-tft-espi` / `lib-ntpclient` / `lib-core-*`） |

## 构建

1. 用 [aily Coder](https://yiyu.pro) 打开本目录（`package.json` 中 `type: "coder"`）。
2. 板卡 `@aily-project/board-esp32`，分区 `no_fs`，入口 `sketch/src/main.cpp`；构建与上传由 IDE 完成。
3. 手工烧录：修改 `flash_v*.bat` 顶部的 esptool 路径与 COM 口后运行。Flash 模式必须 `dio`（本板 `qio` 会触发 RTCWDT 循环）。

详见 `docs/README.md` §6。

## 配置

- **高德天气 Key**：复制 `sketch/src/weather_secrets.example.h` 为 `sketch/src/weather_secrets.h`，填入你的 Key（该文件已加入 `.gitignore`，不会提交）。城市 adcode 在 `sketch/src/weather_manager.h` 顶部 `WEATHER_CITY`。
- 设备 Web OTA 账号与 AP 热点默认口令见 `docs/README.md` §4，建议部署后修改。

## 许可证

本仓库暂未附带 LICENSE 文件。第三方组件（`libhelix` 等）遵循各自许可证。
