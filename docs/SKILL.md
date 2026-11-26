---
name: bg8tgt-clock-gps
description: BG8TGT 呼号时钟（ESP32-2432S028R PLUS：ST7789+XPT2046+高德天气+网络收音机 DAC 出声+Web OTA）Aily Coder 工程维护技能。用于本工程的源码修改、构建、烧录、OTA 与故障排查。
---

# BG8TGT-Clock-GPS 项目技能

## 工程定位

- **工程路径**：`C:\Users\Administrator\Documents\aily-project\bg8tgt-clock-gps_631652`（Aily Coder，type=coder）
- **板卡**：`@aily-project/board-esp32`（声明 ^3.3.10，已装 3.3.12；esp32:esp32:esp32），分区 **no_fs**（app 2MB×2，无 SPIFFS，Flash 占用 72%）
- **当前版本**：v1.7.40（`main.cpp` `FW_VERSION`；`web_ota.h` `CLOCK_FWVER` 仍为 v1.7.39，待同步）
- **依赖库**：`@aily-project/lib-tft-espi` 2.5.54、`@aily-project/lib-ntpclient` 3.2.1、`lib-core-*`（模板依赖）；解码器为工程本地库 `sketch/libraries/libhelix`；其余为 ESP32 核心库
- **来源**：由 Blockly 工程 `huhaoshizhongESP32===TQYB+GPS_301822`（只读资产，勿修改）迁移修复而来；修复史见 docs/FIXES.md，换肤说明见 docs/RELEASE_v1.7.40.md

## 硬件契约（改动引脚必须同步更新多处）

| 外设 | 引脚 | 代码位置 |
|---|---|---|
| TFT(HSPI) | MOSI13/MISO12/SCLK14/CS15/DC2，BGR 色序 | `build_opt.h` 与 `User_Setups/Setup_CH13613_ESP32_S3_QSPI.h` 两处必须一致 |
| 背光 | GPIO21 ledc 5kHz（`TFT_BL` 必须 -1） | main.cpp `ledcAttach(21,5000,8)`；clock_controller.h `checkIdle()` |
| 触摸 XPT2046 | SCK25/MISO39/MOSI32/CS33 | clock_controller.h `beginTouch()`（校准值 _xMin=363 _yMin=247 _xRange=3343 _yRange=3397 _flags=2）；压力窗口 `zInWindow()` 70/30 |
| 音频 DAC | GPIO26 + 功放使能 GPIO4（高有效，可配） | radio_manager.h `audioDacPin/audioAmpPin/audioAmpHigh`，NVS `audio_cfg`；**GPIO25 禁止**（触摸 CLK），`audioLoad()`/`audioSaveEx()` 强制纠正 |
| GPS | Serial1 RX27/TX26，**默认关闭** | gps_manager.h `gpsEnabled/gpsRxPin/gpsTxPin`（NVS `gps_cfg`）；`gps_init()` 发 PCAS01,5 / PCAS03 / PCAS02,200 / PCAS04,5 |
| RGB LED | 红17/绿22/蓝16（共阴 HIGH=亮） | gps_manager.h `gps_init()` / `gps_updateLED()` |
| 电池 | GPIO34 2:1 分压 3.0~4.05V | clock_controller.h `_batMin/_batMax/_batCharge` |

## 修改-验证循环（必须遵守）

1. 改 `sketch/src/` 持久源码 → 等 write/edit 返回 → **回读或 grep 锚点确认落盘**
2. `project_build`（传 project 绝对路径）编译；失败先读诊断里的第一个错误
3. 禁止：改 node_modules 库源（需要改库先 `coder_library_localize`）、改 `.build/`、`preprocess.json`、`target-compile.json`、用 Blockly ABS/ABI 工具；
   也不要改 `sketch/src/.bak_v1739/`（v1.7.39 源码快照，不参与编译）
4. 上传固件 / 烧录前必须经用户确认

## 构建系统的坑（本工程实测踩过）

1. **build_opt.h**：只能包含 `-D` 行，**不能写注释**；内容追加到所有编译单元。TFT 驱动宏只在此处与 `User_Setups/` 遮蔽文件改，两处保持一致。
2. **核心库与第三方解码头必须在 main.cpp 直接 #include**：依赖扫描不追踪本地 .h 的包含（Preferences.h、MP3DecoderHelix.h 同理），否则报 `No such file or directory`。
3. **包含顺序**：main.cpp 保持"网络核心库先于 TFT_eSPI"（SMOOTH_FONT 已关闭，无害但勿调乱）。
4. **改 TFT 配置后必须清 `.build` 重编**，否则缓存的 TFT_eSPI 目标文件让字体裁剪"看起来没生效"。`setTextFont` 只能用 1/2/4。
5. **分区 no_fs**：换分区后首次必须 USB 完整烧录（COM3），OTA 无法改写分区表。
6. **esptool 必须 `--flash_mode dio`（或 keep）**：`qio` 会改写 bootloader 头导致 RTCWDT 循环（FIXES §12.1）。
7. **80 端口互斥**：STA OTA 与 AP 配网都监听 80；进 AP 前 `otaStop()`（MODE_PHONE 已内置），返回后 `if (!otaServer) otaBegin()` 自愈。
8. **无 PSRAM 内存预算**：DMA-capable 堆紧张。不要在 worker 会话里新增大块 malloc；改 ring 尺寸前先用串口 `memp` 看 largest8/DMA；TCP 连接后再分配解码器会碎片化失败（v1.7.9 教训）。
9. **跨任务文本**：worker 不能直接给 `radioTitle`/`radioHlsInfo`（String）赋值，必须走 `radioTitleSet()`/`radioHlsInfoSet()`（固定 char 缓冲 + 版本号），否则堆损坏 panic（v1.7.1 教训）。
10. **worker 在 core0**（v1.7.35 起）：loop/UI 在 core1；别把 worker 挪回 core1（会饿死 UI），也别让 worker 任何一圈无让出自旋。

## 功能地图

- 页面 0 时钟 / 1 天气 / 2 GPS / 3 雷达 / 4 收音机；主页 6 键悬浮坞（第 6 键=菜单）；非主页页头返回键 → 上一页（6 层栈）；手势细则见 docs/README.md §3
- 配置菜单 11 格：时钟 / 天气 / GPS / 雷达 / 收音机 / WiFi / 热点 / 删除 / 标题 / 电源 / 返回
- **Web OTA**：STA `http://<IP>/`（状态页）与 `/update`（admin/bg8tgt，改密码在 wifi_manager.h `OTA_USER/OTA_PASS`）；AP 模式 `BG8TGT-Clock`/`12345678` → 192.168.4.1；全部接口见 docs/README.md §4
- NVS：`wifi_cfg`（≤3 组）、`clock_cfg.title`、`gps_cfg`、`audio_cfg`、`radio_cfg`（ver=7 blob）
- 串口 115200：每 5 秒 `[SYS]` `[GPS]` `[WX]` `[RADIO]`；事件前缀 `[BOOT]` `[WiFi]` `[GPS]` `[OTA]` `[CFG]` `[MENU]` `[AP]` `[AUDIO]` `[RADIO]` `[DEC]` `[NET]` `[HEAP]` `[CMD]`
- 串口命令：`t/tN` `s` `n` `p` `st` `raw` `rawto IP PORT [scan]` `sockto IP PORT` `rawhome` `memp` `h`
- 收音机：130 台自动分组（中央/云南/省台/地方/网络），列表 3 行/页，Web 端 24 台/页；PC 中继 tcp/8099

## 常见任务

| 任务 | 做法 |
|---|---|
| 换天气城市/Key | weather_manager.h 顶部 `WEATHER_API_KEY` / `WEATHER_CITY`（高德 adcode） |
| 加 16×16 中文字模 | 加入 `cjk_font.h`（`cjk_cp[]` 码点表 + 对应位图，更新 `CJK_COUNT`），绘制用 `cjk_drawGlyph()` / `cjk_next()`（**不能**用 drawBitmap——它要求列优先） |
| 新增/调整电台 | 默认表在 radio_manager.h `radioDefaults()`（`{"名称","url"}`），分组由 `radioGroupOfName()` 按台名推断；新台名用字要先补 cjk_font.h；**必须实测可播再加**，避免"点了没声音" |
| 调音频模式/引脚 | Web `/audio` 页或 NVS `audio_cfg`；DAC 脚不能是 25 |
| 开 GPS | `/api/gps?en=1&rx=27&tx=26`（与收音机 DAC 出声互斥，GPIO26 共用） |
| 校准触摸 | clock_controller.h `beginTouch()` 的 _xMin/_yMin/_xRange/_yRange |
| 电池校准 | clock_controller.h `_batMin/_batMax/_batCharge` |
| GPS 模式/频率/波特率 | gps_manager.h `gps_init()` 的 PCAS 命令（**PCAS03 字段序是 GGA,GLL,GSA,GSV,RMC,VTG,ZDA…**，改错会关掉 RMC → 无日期/不校时） |
| 新增控件 | ui_widgets.h `ui_panel()/ui_hdr()/ui_bar()/ui_chip()/ui_btn3d()/ui_fab()`；配色只从天空蓝阶 `C_SKY_*` 取，异常态才用 `C_WARN`/`C_RED` |
| 调整时钟版式 | clock_view.h 顶部 `clk_dx[]`、`CLK_DW/DH/DT`、`CLK_Y1/Y2` 与各段 y 值 |
| 新增页面 | 在 gps_view/radar_view 同级新建视图头文件；main.cpp `setPage()/gotoPage()` 与 loop `switch(currentPage)` 增加分支；clock_controller.h `checkButtons` 增加手势返回码并在 loop 处理 |
| 改版本号 | `main.cpp` `FW_VERSION` **和** `web_ota.h` `CLOCK_FWVER` 两处同步；`preprocess.json`/`target-compile.json` 是生成物，勿手改 |
| OTA 升级固件 | 浏览器 /update 上传 `.build/main.bin` |
| 手工烧录 | 复制 `flash_v1731.bat` 改版本说明（COM3 / dio / 921600 / 四分区） |

## 验证状态（如实告知用户）

编译通过 ≠ 实机正确。

- **v1.7.40**：编译 1,463,840 B（72%）/ 静态 RAM 108,936 B（33%）；COM3 四分区烧录哈希通过；实机启动正常、WiFi 已连、130 台加载、连播 4 台 PLAYING、`underrun=0`、无 panic/abort（docs/RELEASE_v1.7.40.md）
- v1.7.40 上**未复测**：触摸校准、天气拉取、OTA 上传与回滚、电池、深睡唤醒、外接 GPS
- 已知不一致：`web_ota.h` `CLOCK_FWVER` = v1.7.39（Web 显示旧版本号）；`docs/ui-preview/` 为旧版 TECH HUD 预览，未随换肤更新

`docs/ui-preview/` 的 PNG 由 `ui_sim*.py` 按旧版绘制逻辑离屏重放生成，只用于布局对照，不代表 v1.7.40 实际配色。
