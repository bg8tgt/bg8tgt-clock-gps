# BG8TGT 呼号时钟（时钟 / 天气 / GPS / 雷达 / 网络收音机 + Web OTA）— 项目说明

> 当前固件 **v1.7.40**（`sketch/src/main.cpp` `FW_VERSION`）。
> 最近一次构建：`.build/main.bin` 1,463,840 B（72%），静态 RAM 108,936 B（33%），
> COM3 @921600 四分区烧录、哈希校验通过，实机连播 4 台均 PLAYING、`underrun=0`（见 [RELEASE_v1.7.40.md](RELEASE_v1.7.40.md)）。

由 Aily Blockly 工程 `huhaoshizhongESP32===TQYB+GPS_301822`（只读参考资产）经修复、清理、功能补全迁移而成的
Aily Coder 源码工程。历次修复见 [FIXES.md](FIXES.md)，维护指引见 [SKILL.md](SKILL.md)，
DAC 音频硬件方案见 [ESP32-32E-DAC-AUDIO-PLAN.md](ESP32-32E-DAC-AUDIO-PLAN.md)。

## 1. 硬件平台与引脚

主板 **ESP32-2432S028R PLUS**（ESP32-WROOM-32E，4MB Flash，**无 PSRAM**，板载无 GPS、无 I2C codec）。

| 功能 | 引脚/参数 | 说明 |
|---|---|---|
| 屏幕 | ST7789 2.8" 240×320，横屏 320×240 | HSPI：MOSI=13 MISO=12 SCLK=14 CS=15 DC=2 RST=-1，80MHz，**BGR** 色序；TFT_eSPI 只编入字体 1/2/4 |
| 背光 | GPIO21 | ledc PWM 5kHz（`TFT_BL=-1`，固件自管；开机 204/255，休眠 12/255） |
| 触摸 | XPT2046 电阻触摸 | 独立 SPI：SCK=25 MISO=39 MOSI=32 CS=33，2.5MHz；压力双阈值 70/30 迟滞，5 帧中值 |
| 音频输出 | **DAC GPIO26** + 功放使能 GPIO4（高电平有效，可配） | 8bit DAC 定时器输出（默认）；可选外部 I2S BCLK=18 LRCK=19 DOUT=23。GPIO25 是触摸 CLK，禁止用作 DAC。配置存 NVS `audio_cfg`，网页 `/audio` 可改 |
| GPS | ATGM336H（外接，**默认关闭**） | 默认 RX=27 TX=26；GPIO26 与 DAC 同脚 → **GPS 与收音机出声互斥**。`/api/gps?en=1&rx=&tx=` 开启；开启后引脚自动探测、9600→115200 协商、5Hz、GPS+BDS |
| RGB 状态灯 | GPIO17=红 GPIO22=绿 GPIO16=蓝 | 共阴极，HIGH=亮（v1.7.24 修正旧注释的 R/B 反写） |
| 电池 ADC | GPIO34（ADC1_CH6） | 2:1 分压，3.0V~4.05V 映射 0~100%，≥4.10V 判充电，8 次平均 |

## 2. 源码结构（sketch/src/）

| 文件 | 职责 |
|---|---|
| `main.cpp` | 入口：6 步开机进度页、初始化、主循环（串口命令 / GPS / 收音机 loop / OTA 服务 / 手势 / 页面分发）、每 5 秒状态日志、页面历史栈 |
| `build_opt.h` | TFT_eSPI 全局编译宏（只能放 `-D` 行，不能写注释），与 `User_Setups/` 内配置保持一致 |
| `ui_widgets.h` | 「SKY GRADIENT」设计系统：天空蓝阶色板、渐变背景/面板/页头/页脚、3D 按钮、球面 FAB、矢量图标、返回键、悬浮坞命中 |
| `cjk_font.h` | 16×16 中文点阵（260 字，全部 PROGMEM），`cjk_drawGlyph()` / `cjk_next()` |
| `wifi_manager.h` | WiFi 多配置 NVS、静默自动连接、AP 配网（`/scan` `/save` `/status` + `/update`）、MTU 1280 兜底、本地 DNS 策略 |
| `touch_input.h` | 屏上键盘：WiFi 选择 / 密码输入 / 标题编辑 |
| `weather_manager.h` | 高德天气 API（实时 + 4 日预报）与天气页（中文走点阵） |
| `gps_manager.h` | GPS 开关与引脚（NVS `gps_cfg`）、NMEA 解析、校时、卫星表、RGB 灯 |
| `gps_view.h` / `radar_view.h` | GPS 信息页（DMS 坐标）/ 卫星天空雷达页 |
| `clock_controller.h` | XPT2046 驱动、手势状态机、11 格配置菜单、删除 WiFi、电池、休眠/深睡策略 |
| `clock_view.h` | 时钟主页：页头 / 日期条 / BJT+UTC 七段 / 状态条 / 6 键悬浮坞 / 页面点 |
| `radio_manager.h` | 收音机核心：130 台表与分组、NVS、常驻播放任务（core0）、DAC/I2S 输出、断流重连、软看门狗、PC 中继 tcp/8099、串口诊断 |
| `radio_decoder.h` | 解码管线：Helix MP3/AAC（本地库 `sketch/libraries/libhelix`）、HLS 清单/TS 解复用、输入/输出环形缓冲 |
| `radio_view.h` | 收音机页：播放器 / 流统计 / 电台表（3 行/页）/ 控制条 |
| `web_ota.h` | Web：状态页、`/api/*`、`/audio*`、`/radio*`、`/update`（HTTPUpdateServer）、48 行日志环 `/api/log` |
| `User_Setups/Setup_CH13613_ESP32_S3_QSPI.h` | 工程级遮蔽文件：TFT_eSPI 板级配置（ST7789 + 字体 1/2/4），详见 FIXES.md §11.3 |

其他目录：`radio-esp32-kit/`、`portable/` 为只读参考资产；`sketch/src/.bak_v1739/` 是 v1.7.39 源码快照
（不参与编译，建议移出 `src/` 归档）；`docs/ui-preview/` 为 TECH HUD 时代离屏渲染，**未随 v1.7.40 换肤更新**。

## 3. 页面、悬浮坞与手势

页面：0=时钟 1=天气 2=GPS 3=雷达 4=收音机。非主页页头左上角**返回键**回到上一页（6 层历史栈）。

时钟页版式：页头(0-26) / 日期条+时间源(30) / BJT 七段(50-92) / UTC 七段(98-140) / 状态条(146-176) / 悬浮坞(183-219) / 页面点(230)。
时间源标签：`GPS SYNC` / `NTP` / `NO TIME SRC`。

悬浮坞 6 键（单击直达，前 5 键当前页高亮）：时钟 / 天气 / GPS / 雷达 / 收音机 / 菜单。

| 手势 | 行为 |
|---|---|
| 主页双击上半（y<118） | 配置菜单 |
| 主页双击下半 | → 天气 |
| 主页长按 >650ms | 配置菜单 |
| 主页点悬浮坞 | 直达对应页 / 菜单 |
| 天气页单击 | → 时钟 |
| GPS 页单击（260ms 内无第二击） | → 时钟 |
| GPS 页双击 | → 雷达 |
| 雷达页单击 / 双击 | → GPS |
| 收音机页单击 | 命中控件：播放 / 上一台 / 下一台 / 音量± / 列表翻页 / 选台 |
| 非主页点返回键 | → 上一页 |

双击窗口 330ms / 45px，最短点击 35ms。

配置菜单 11 格（3 列）：时钟 / 天气 / GPS / 雷达 / 收音机 / WiFi（屏上键盘配网）/ 热点（AP 配网）/ 删除（已存 WiFi）/ 标题 / 电源（深睡）/ 返回；底部显示 OTA 地址。

## 4. Web 访问升级（OTA）与 API

**STA 模式**（连上 WiFi 后自动启动，串口打印 `[OTA] ready http://<IP>/`），账号 `admin` / `bg8tgt`：

| 接口 | 说明 |
|---|---|
| `GET /` | 状态页：时间 / 标题 / IP / RSSI / 运行时长 / 堆 / GPS / 时间源 / 电池 / 收音机 |
| `GET /api/status` | 同上 JSON |
| `GET /update` | 固件上传（HTTPUpdateServer），成功自动重启 |
| `GET /radio`、`/api/stations`、`/radio/tune?i=N`（或 `a=stop/next/prev`）、`POST /radio/save`、`/radio/del` | 电台表（24 台/页）、远程选台、增删改（NVS 持久化） |
| `GET /audio`、`/audio/test?ms=`、`/audio/sweep?ms=`、`POST /audio/save` | 音频模式 / 引脚 / 音量 / 测试音 / 引脚扫频 |
| `GET /api/log` | 48 行日志环（串口断开时的远程诊断） |
| `GET /api/net?url=`、`/api/mtu`、`/api/i2c`、`/api/gps?en=&rx=&tx=` | 网络三步诊断 / MTU 调节 / I2C 扫描 / GPS 开关 |
| `POST /reboot` | 远程重启 |

**AP 模式**（菜单「热点」）：SSID `BG8TGT-Clock`，密码 `12345678`，`http://192.168.4.1`（配网页 + `/scan` `/save` `/status` + `/update`）。
进入前自动 `otaStop()` 释放 80 端口，退出后 STA OTA 服务自愈重建。

分区 **no_fs（app0/app1 各 2MB，无 SPIFFS）**；OTA 不改写分区表，换分区后首次必须 USB 完整烧录。

**PC 中继**：设备监听 `tcp/8099` 收裸 PCM（s16le），PC 端一条命令即可播放任意源：
`ffmpeg -i <电台URL> -f s16le -ar 44100 -ac 2 tcp://<设备IP>:8099`

## 5. 网络收音机要点

- 内置 **130 台**（129 蜻蜓 MP3 直连 + RadioParadise https），上限 160；按台名自动归 5 组：
  中央级 2 / 云南本地 8 / 其他省台 66 / 地方城市 53 / 网络 1，列表左缘分组色带 + 组名标签。
- 常驻播放任务 **core0 / 优先级 6 / 栈 8KB**（core1 留给 UI 与触摸）；MP3 解码器开机预热常驻；
  输入环 32KB（预缓冲 20KB 上限且 ≤环 45%，无 PSRAM 实际 14745 B）；DAC 输出环 32KB（≈743ms@44.1k），预放行 8KB。
- 自愈：读超时 60ms，≈6s 无数据 → 阶梯退避重连 0.5/1/2/4/8s；软看门狗 15s；ERROR 停留 12s 自动重试（≤5 次）。
- 不请求 ICY 元数据；UA `diag`；chunked 自动解包；HLS 状态机保留在 loop（默认表已全为 MP3 直连）。
- 串口命令（115200，回车结尾）：`t`/`tN` 选台、`s` 停、`n`/`p` 切台、`st` 状态、`raw`/`rawto IP PORT [scan]`/`sockto IP PORT`/`rawhome` TCP 诊断、`memp` 堆统计、`h` 帮助。
- 每 5 秒输出 `[SYS]` `[GPS]` `[WX]` `[RADIO]` 四行；`[RADIO]` 含 `dacact`（DAC 已放行）/ `used`（输出环水位）。

## 6. 构建与烧录（aily Coder）

1. 工程 `package.json` type=coder，板卡 `@aily-project/board-esp32`（声明 ^3.3.10，已装 3.3.12），分区 `no_fs`，入口 `sketch/src/main.cpp`。
2. 依赖：`@aily-project/lib-tft-espi` 2.5.54、`@aily-project/lib-ntpclient` 3.2.1、`lib-core-*`（板卡模板依赖）；
   解码用工程本地库 `sketch/libraries/libhelix`；其余 WiFi/WebServer/HTTPUpdateServer/Update/HTTPClient/DNSServer/Preferences 为 ESP32 核心库。
3. `project_build` 编译 → `.build/main.bin`；`project_upload` 烧录（需确认串口）。
4. 手工烧录：根目录 `flash_v17xx.bat`（esptool，COM3，`--flash_mode dio`，921600，四分区 bootloader/partitions/boot_app0/app）。
   **必须 dio 或 keep，勿用 qio**（本板 QIO 下 RTCWDT 循环）。
5. TFT 驱动配置在 `build_opt.h` + `User_Setups/Setup_CH13613_ESP32_S3_QSPI.h`（两处一致）；改后必须清 `.build` 重编。

## 7. NVS 存储

| 命名空间 | 键 | 内容 |
|---|---|---|
| `wifi_cfg` | count / ssid_N / pass_N | 最多 3 组 WiFi（新条目置顶） |
| `clock_cfg` | title | 时钟页标题（默认 BG8TGT） |
| `gps_cfg` | en / rx / tx | GPS 开关与引脚（默认关，27/26） |
| `audio_cfg` | mode / bclk / lrck / dout / rate / dpin / apin / ahigh / drate | 音频输出配置 |
| `radio_cfg` | ver=7 / vol / count / list | 音量；自定义电台表（blob，用户编辑时才写；默认表只在 flash） |

## 8. 电源与超时策略

- 5 分钟无触摸 → 背光降至 12/255（触摸唤醒并全量重绘）。
- WiFi 与 GPS 定位**同时**丢失 15 分钟 → 深度睡眠，30 分钟定时唤醒重试。
- 有 GPS 定位、无 WiFi 时每 20 秒轮换重连已存 WiFi。
- 时间源：GPS 优先；WiFi 在线且 GPS 未同步时 NTP 兜底（10 分钟间隔，首次成功后停用）。时区 `CST-8`。

## 9. 已知行为特征（沿袭原固件，非缺陷）

- 天气拉取为同步阻塞 HTTP（约 2~5 秒，30 分钟一次），仅在无触摸时触发；Key / adcode 在 `weather_manager.h` 顶部宏。
- 本板无 GPS 模块 → 时间源为 NTP；GPS 页无数据是设计现状，不是故障。
- 屏上中文依赖 `cjk_font.h` 点阵，新加文案 / 台名的汉字需先补字模，否则显示方框。
- 蜻蜓 CDN 对短时多次连接限流；固件已做退避与重连上限，连续手动切台仍可能短暂 `tcp fail`。

## 10. 当前状态与待办

- ✅ v1.7.40 实机：启动正常、WiFi 已连、130 台加载、连播 4 台 PLAYING、`underrun=0`、无 panic/abort。
- ⚠️ **版本号不一致**：`web_ota.h` 的 `CLOCK_FWVER` 仍为 `v1.7.39`，`main.cpp` 已是 `v1.7.40` → Web 状态页显示旧版本号，待修正后重编译。
- ⚠️ `flash_v*.bat` 最新只到 v1.7.31，无 v1.7.40 脚本（复制改说明即可）。
- ⏳ v1.7.40 未复测：触摸校准、天气拉取、OTA 上传与回滚、电池、深睡唤醒、外接 GPS。
