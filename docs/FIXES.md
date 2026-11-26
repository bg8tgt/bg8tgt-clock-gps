# 修复 / 清理 / 新增 清单

对照只读参考资产 `huhaoshizhongESP32===TQYB+GPS_301822`（原 Blockly 工程）。
**重要事实：参考工程中"新版"源码（wifi_manager_new.h / touch_wifi_new.h /
clock_controller.h 组合）从未编译通过**——存在多处字段名与访问级别错误，
最后一次成功构建（2026-09-16）对应的是更早版本。本工程以可用功能为准修复。

## 一、修复的编译错误（原新版源码无法编译）

| # | 位置（原文件） | 问题 | 修复 |
|---|---|---|---|
| F4 | touch_wifi_new.h、clock_controller.h | 读取 `wifiList[].pass`，而 `WiFiConfig` 字段为 `password` → 编译失败 | 统一改为 `.password`（touch_input.h / clock_controller.h） |
| F7 | clock_controller.h | `waitTouch` 为 private，文件末尾桥接函数 `clockCtrl_waitTouch()` 调用它 → 编译失败 | 移至 public |
| F8 | clock_controller.h `checkSignalTimeout` | 重连使用 `wifiList[retryIdx].pass`（同 F4） | 改为 `.password` |

## 二、修复的逻辑缺陷

| # | 位置（原文件） | 问题 | 修复 |
|---|---|---|---|
| F1 | wifi_manager_new.h `wifiInit()` | 开机无 WiFi 时自动 `startAPMode()`，但主循环从不调用 `handleClient/processNextRequest` → 热点页面完全无响应，且常开 AP 耗电 | 新增 `wifiBootInit()`：只加载+静默自动连接；AP 仅从菜单 Phone 进入（其循环正确服务 Web+DNS+触摸退出） |
| F2 | wifi_manager_new.h `/save` + `handleAPWebServer()` | 连接成功后服务器对象被删除置空，`handleAPWebServer()` 先判指针永远返回 false → 手机配网成功后时钟卡在等待页 | 先判 `WiFi.status()==WL_CONNECTED` 再判指针；成功由调用方统一 `stopAPMode()` 清理 |
| F3 | wifi_manager_new.h `/save` 失败分支 | 递归 `startAPMode()` 重复 `new WebServer/DNSServer`（内存泄漏+旧指针覆盖） | 失败仅重启热点本身，服务器对象复用 |
| F5 | clock_controller.h `MODE_TITLE` | 新版为 TODO 空实现，菜单 Title 按钮无效（功能回退，旧版有 inputTitle） | `TouchWiFiInput` 补 `inputTitle()`（复用键盘、预填当前标题），保存 NVS 后重绘 |
| F6 | gps_manager.h `gps_init()` | `setRxBufferSize(2048)` 写在 `Serial1.begin()` 之后，核心要求之前调用才生效 → 2048 缓冲未启用 | 调整为先 setRxBufferSize 再 begin |
| F9 | 时钟页/菜单显示 | AP 配网屏显示的热点名 `BG8TGT_Setup` 与实际 `BG8TGT-Clock` 不一致 | 统一 `AP_SSID` 宏，两处共用 |

## 三、迁移到 Aily Coder 的构建适配

| # | 问题 | 处理 |
|---|---|---|
| B1 | 原 Blockly 工程靠 package.json `MACROS` 向所有编译单元传 TFT_eSPI 驱动宏 | 新建 `sketch/src/build_opt.h`（构建钩子复制为全局编译选项，对所有 TU 生效，含 TFT_eSPI 库单元）；**文件内只能放编译选项行，不能放注释** |
| B2 | Aily 依赖扫描只从 `main.cpp` 直接 `#include` 解析核心库 | Preferences/WebServer/DNSServer/HTTPUpdateServer/Update/HTTPClient 全部在 main.cpp 顶部直接包含 |
| B3 | `TFT_eSPI`（SMOOTH_FONT 路径）`#define FS_NO_GLOBALS` 后包含 FS.h，使 `using fs::FS` 失效；`WebServer.h:227` 用非限定 `FS` → 编译失败 | main.cpp 中所有网络核心库置于 `TFT_eSPI.h` **之前**（原 Blockly 工程靠 web_config.h 的包含顺序碰巧规避） |

## 四、新增功能

| 功能 | 实现 |
|---|---|
| **Web 访问固件升级（OTA）** | `web_ota.h`：STA 模式 WiFi 连接后启动 `http://<IP>/`（状态页：时间/GPS/电池/信号）与 `http://<IP>/update`（HTTPUpdateServer 固件上传，Basic Auth `admin`/`bg8tgt`，定义于 wifi_manager.h）；AP 配网模式经 `apOtaUpdater` 同挂 `/update`（192.168.4.1/update）；配置菜单底部常显 OTA 地址；版本号 `CLOCK_FWVER`（web_ota.h） |

## 五、清除的无用代码/文件（未带入本工程）

| 类别 | 内容 |
|---|---|
| 死文件（与新版重复/冲突） | `simple_wifi_manager.h`（与 wifi_manager_new.h 重复定义 `clock_title/title_load/title_save`，同时包含即重定义冲突）、`touch_wifi.h`（旧触摸配网：自带第二套 XPT2046 SPI 与主驱动争用；`connectWiFi()` 内**硬编码测试 WiFi 18908769090-wifi/bg8tgt12345 的调试残留**）、`web_config.h`（旧 AP 配网，被 wifi_manager_new 取代） |
| 损坏备份 | `ABIBAK_gps_manager.h`（drawGPSPage 整段被拼接进 gps_parseNMEA 函数体中段，文件结构性损坏）及全部 `ABIBAK_*`、`project.abi.pre-project-data.bak` |
| 生成脚本 | `gen_*.ps1` 字模生成脚本（保留位图数据在源码中，脚本不入库） |
| 死代码 | `weather_manager.h`：`jsonFieldInt()`、`arrow_l/arrow_r`；`gps_manager.h`：未引用字模 `gp_yi/gp_weiNo/gps_sat24`；`clock_controller.h`：全 0 位图 `battery_icon/battery_outline/battery_fill_*`（20~40 档，均为全零数据）、`pageSwitchTime`、兼容包装 `setupWiFi()/handleButton()/bootConnectWiFi()`、未引用的 `showNoWiFi()/showAutoConnect()`；`clockCtrl_isPressed()` 桥接 |
| 依赖清理 | `lib-fastled/lib-esp32-webserver/lib-esp32-wifi/lib-esp32-preferences/lib-bg8gt-clock` 等原 Blockly 依赖未带入（核心库直接可用/无对应使用） |

## 六、结构重组（文件映射）

| 原文件（新版组合） | 新文件 |
|---|---|
| sketch.ino | main.cpp |
| wifi_manager_new.h | wifi_manager.h（+AP 模式 OTA 挂载） |
| touch_wifi_new.h | touch_input.h（+inputTitle） |
| weather_manager.h | weather_manager.h（去死代码） |
| gps_manager.h | gps_manager.h（解析/状态） + gps_view.h（GPS 页） + radar_view.h（雷达页） |
| clock_controller.h | clock_controller.h + ui_icons.h（图标拆分） |
| — | web_ota.h（新增） |

## 七、验证情况

- ✅ `project_build` 编译通过（esp32:esp32:esp32，esp32-libs 3.3.10，18 依赖）
- ✅ 源码逐文件落盘回读校验（锚点 + 关键修改点 grep 复核）
- ⚠️ 未做实机行为验证（未连接设备/未授权上传）：触摸校准、GPS 定位、天气拉取、
  OTA 上传流程均需烧录后经串口（115200）与浏览器确认

## 八、第二轮复查（兼容性与逻辑审计，2026-10-04）

### 新发现并已修复

| # | 位置 | 问题 | 修复 |
|---|---|---|---|
| F10 | web_ota.h / clock_controller.h | **80 端口冲突**：时钟 STA 在线时 otaServer 已占用 80 端口，进菜单 Phone 配网时 startAPMode() 再绑 80 会失败 → AP 配网页死 | MODE_PHONE 进入前先 otaStop() 释放端口；新增 web_ota.h::otaStop()，wifi_manager.h 前置声明 |
| F11 | main.cpp | **OTA 无法自愈重建**：otaStarted 静态标志在 otaStop 后仍为 true，服务永不重建 | 改为 `if (!otaServer) otaBegin()` 自愈式启动（AP 配网结束/取消且 STA 恢复后自动重建） |
| — | web_ota.h | 头注释分区描述与实际不符（写 min_spiffs，实际默认分区） | 修正为默认分区（ota_0/ota_1 各 1.31MB，同样支持 OTA） |

### 复查通过项（未发现问题）

- **API 兼容（arduino-esp32 3.3.10）**：ledcAttach/ledcWrite、Serial1.setRxBufferSize（已在 begin 前）、
  WiFi.scanNetworks(bool,bool)、Preferences 命名空间限长、analogRead 12bit 默认、
  HTTPClient.begin(https) 无证书降级路径（与原工程一致，依赖 NetworkClientSecure 已链接）
- **资源**：drawRadarPage 栈上 SatInfo[32]≈768B；GPS RX 缓冲 2048B；otaServer/apServer 生命周期互斥不重叠
- **缓冲区**：sprintf 目标缓冲均足量（infoBuf48/latBuf16 等）；NMEA 行缓冲上限 200 字符；
  strncpy 后均补 '\0'（weather_manager.h）
- **逻辑**：AP 配网成功/取消两路径均 stopAPMode；/save 失败仅重启热点不重建服务器；
  wifiLoad 对 NVS 异常 count 钳位到 MAX_WIFI；双击/单击状态机与原工程一致
- **阻塞点（已知非缺陷）**：weatherFetch 同步 HTTP（约 2~5s/30 分钟）；开机自动连接最多 3 组×15s；
  NTP 兜底仅 GPS 未同步时生效

### 待实机验证清单

触摸校准精度 / GPS 定位与时间同步 / 天气 HTTPS 拉取 / OTA 上传与重启回切 /
AP 配网（含从 STA 在线状态进入 Phone，验证 F10 修复）/ 电池电压 / 深度睡眠唤醒（需复位键或重新上电）

## 九、第三轮（V2）：UI 3D 化 + 触摸/GPS 性能优化（2026-10-23）

> 构建验证：aily-builder 1.2.17（esp32:esp32:esp32 / SDK 3.3.10 / esp-x32 14.2.0）
> 改动前 1,239,863 B(95%) → 改动后 1,243,883 B(95%)，RAM 52,296 → 52,960 B(16%)。
> **实机行为仍需烧录验证**（见 §十）。

### 9.1 GPS：搜星速度 / 精度（根因修复）

| # | 问题（改动前） | 影响 | 修复 |
|---|---|---|---|
| G1 | `$PCAS03,1,1,1,1,0,1,0,...` 按 CASIC 字段序 = GGA,GLL,GSA,GSV,**RMC=0**,VTG=1,ZDA=0 → RMC 被关闭 | `gps_syncSystemTime()` 只在 RMC 分支调用 → **GPS 校时从未生效**；无日期、无 RMC 坐标；只能靠 NTP | 改为 `$PCAS03,1,0,1,1,1,0,0,0,...`（GGA+GSA+GSV+RMC），并加 NMEA 校验和 |
| G2 | 9600bps + 双模 2Hz 全语句集 ≈1.6KB/s > 960B/s | 句子上溢丢字/截断，坐标与时间偶发错乱 | 启动时自动协商 **115200**（`$PCAS01,5`），失败自动回退 9600 并把频率降为 1Hz |
| G3 | 2Hz | 定位收敛与校时反应慢 | 115200 下 **5Hz**（`$PCAS02,200`） |
| G4 | 逐字符 `String` 拼接、无校验和 | 堆碎片 + 被截断的句子污染数据 | 128B 定长缓冲 + XOR 校验和校验，非法句子直接丢弃 |
| G5 | `settimeofday` 随句到即设，相位误差 ~0.5s | 秒显示偶尔跳变 | 只在"秒变化且与系统秒不一致"时同步，误差 ≤1 个语句周期（≤0.2s @5Hz） |
| G6 | 卫星表仅按 PRN 索引 | GPS/BDS 同号 PRN 互相覆盖，雷达图缺星 | 按 `(星座, PRN)` 去重，容量 32→48，清理改 5s 定时（原为每句 GSV） |

> 波特率探测以"收到一整条合法 NMEA（以 `$` 开头、含逗号与 `*XX` 校验位、全部可打印）"为准，
> 避免错误波特率下的随机 `0x24` 造成误判。

### 9.2 触摸：灵敏度与响应

| # | 问题 | 修复 |
|---|---|---|
| T1 | 每次坐标读取都 `beginTransaction/endTransaction`，且 4 次采样各插一次压力判断 | 一次事务内完成"压力+丢弃首帧+5 帧坐标"，事务开销降约 70% |
| T2 | 4 帧算术平均，抖动 | 5 帧**中值**滤波 |
| T3 | 按下阈值 100，轻触识别不到 | 70/30 双阈值迟滞（按下需 >70、释放需降到 ≤30，两端越界即未按） |
| T4 | `checkButtons` 每 200ms 才跑一次；`waitTouch` 固定 `delay(50)`、无界 while | 轮询节流 8ms；去掉固定延时，全部改为**有界等待**（waitPress/waitRelease，超时 2~4s 不会卡死） |
| T5 | 单击/双击窗口 400ms、最短点击 80ms、GPS 页延迟 350ms | 330ms / 35ms / 260ms |
| T6 | WiFi 重连每 3s 轮换一次 | 3s→**20s**（原值会在握手完成前重开连接，导致长期连不上） |
| T7 | 按键无按下反馈 | 按下即重绘"下沉态"，松手才执行 |

### 9.3 UI：3D 化

- 新增 `sketch/src/ui_widgets.h`：渐变色工具、圆角渐变填充、**3D 按钮**（投影+顶部高光+底部暗边，按下下沉 2px）、
  **球面 FAB**（逐行渐变+高光点+发光环）、3D 卡片、页面指示点、10 个**矢量图标**（替换原 16×16 位图，
  原 `gps_icon` 等位图数据仅 5 行有效）。
- 新增 `sketch/src/clock_view.h`：时钟主页重排为
  `状态栏(0-23) / 标题(24-50) / 日期+时间源(49-66) / BJT 七段(70-116) / UTC 七段(128-174) / 3D 悬浮坞(182-228)`。
  悬浮坞 5 个 FAB：时钟 / 天气 / GPS / 雷达 / 菜单，当前页高亮发光环，**单击直达**（不再只依赖双击手势）。
- 配置菜单：3×3 3D 按钮 + 渐变深色背景 + 3D 标题条；删除 WiFi 页、Phone 配网页、开机进度条同步 3D 化。
- 时钟页刷新策略：状态栏仅数值变化时重绘（原每 200ms 全量 clears → 闪烁+SPI 浪费），
  数字按时/分/秒分别重绘。
- 日期行右侧新增**时间源指示**：`GPS SYNC` / `NTP` / `NO SYNC`。

### 9.4 其他修复

| # | 位置 | 修复 |
|---|---|---|
| V1 | `gps_view.h` 经度 | 用 `gps_latValid` 判断经度有效性 → 新增 `gps_lonValid` 独立判断 |
| V2 | `clock_controller.h` 深度睡眠 | 无唤醒源会永久睡死 → 增加 30 分钟定时唤醒（自动重试定位/WiFi） |
| V3 | `main.cpp` NTP | `update()` 默认 60s 一次、每次可阻塞 1s → 改 10 分钟 + 首次成功后停用 |
| V4 | `main.cpp` 天气 | 同步 HTTP 可能与触摸重叠 → 仅在未触摸时拉取 |
| V5 | 电池 ADC | 单次读取抖动 → 8 次平均 |


---

## 十、待实机验证清单（V2 新增项）

| 项 | 验证方法 | 预期 |
|---|---|---|
| GPS 波特率协商 | 串口看 `[GPS] init done, baud=115200 ...` | 冷启动先探 115200 失败→9600 发 PCAS01,5→切 115200 成功 |
| GPS 校时 | 断电重启后看串口 `[GPS] Time synced: ...` | 首次定位（30~40s 冷启动）后出现，日期正确 |
| 5Hz 输出 | 秒显示应与 GPS 秒同步跳动，无卡顿 | 秒位每秒变化一次，无丢秒 |
| 触摸灵敏度 | 轻触 FAB / 菜单按钮 | 轻触即响应，按下有下沉反馈，松手执行 |
| 触摸不误触 | 静置 1 分钟 | 无自行翻页/误入菜单 |
| 悬浮坞 | 单击 5 个 FAB | 切换页面/打开菜单，当前页 FAB 有高亮环 |
| 长按菜单 | 时钟页长按（>650ms）空白处 | 进入菜单 |
| 布局 | 目视 | 标题/日期/两行数码/坞不重叠（可用 `docs/ui-preview/clock.png` 对照） |
| WiFi 重连 | 断开路由器 1 分钟再恢复 | 20s 内自动重连成功（原 3s 轮换可能永远连不上） |
| 深度睡眠恢复 | 菜单 Power | 睡 30 分钟后自动重启尝试定位 |

> `docs/ui-preview/` 内的 PNG 由 `ui_sim.py` 按同一套绘制逻辑离屏重放生成，
> 仅用于布局/配色对照（字体为系统字体，字模位图为占位方块），不能替代实机截图。


## 十一、第四轮（V3）：清理无用代码 + 存储空间扩容（2026-10-23）

### 11.1 结果

| 指标 | V2（上一轮） | V3（本轮） | 变化 |
|---|---|---|---|
| Flash 占用 | 1,243,883 B | **1,227,343 B** | **-16,540 B** |
| 可用 Flash 上限 | 1,310,720 B（default 分区） | **2,031,616 B**（no_fs 分区） | **+720,896 B** |
| 占用率 | 95% | **60%** | -35 pt |
| 可用余量 | 66 KB | **803 KB** | +737 KB |
| RAM | 52,960 B (16%) | 52,856 B (16%) | -104 B |
| OTA | 支持 | **仍支持**（app0/app1 各 2MB + otadata） | — |

### 11.2 空间从哪来的

| 手段 | 位置 | 省下 | 说明 |
|---|---|---|---|
| 去掉浮点格式化 | gps_view / web_ota / gps_manager | **6,232 B** | `%05.2f`/`%.1f`/`dtostrf`/`String(double,2)`/`atof` 全部改为整数定点运算；调用点消失后不再内联整套软浮点格式化 |
| 裁剪 TFT_eSPI 字体与可选功能 | `sketch/src/User_Setups/Setup_CH13613_ESP32_S3_QSPI.h`（遮蔽库内同名文件） | **10,292 B** | 只保留 font 1/2/4；去掉 font 6/7/8（48/48/75px，未使用）、`LOAD_GFXFF`、`SMOOTH_FONT` |
| 死代码清理 | gps_manager.h / ui_icons.h | 约 150 B | 删除未使用的 `gps_hasSignal()`、`gps_fixType`、`gps_satsTracked`、`gps_lastDataTime`；关闭不用的 GSA 输出（省 UART 带宽）；删除整个 `ui_icons.h`（已被 ui_widgets.h 矢量图标取代） |
| 切换分区方案 | `package.json` → `projectConfig.PartitionScheme = "no_fs"` | **+720,896 B 上限** | `No FS 4MB (2MB APP x2)`：本工程完全不用 SPIFFS/FATFS，把 1.5MB 的 SPIFFS 分区还给 APP；仍为双 OTA 分区，OTA 能力不变 |

> ⚠️ **分区表变更必须用 USB 串口（COM3）完整烧录一次**，不能走 OTA：
> OTA 只写 APP 分区，不会改写分区表，用旧分区表的设备 OTA 到新固件会无法启动。
> Aily 的 `project_upload` 走 esptool 完整烧录（bootloader + 分区表 + APP），该路径安全。

### 11.3 关于 User_Setups 遮蔽文件（重要）

`sketch/src/User_Setups/Setup_CH13613_ESP32_S3_QSPI.h` 是**故意**与 TFT_eSPI 库内文件同名的工程文件：

- 库内 `User_Setup_Select.h` 启用的是 `<User_Setups/Setup_CH13613_ESP32_S3_QSPI.h>`（一块 480x480 QSPI AMOLED 板），
  与本机 ST7789 无关，却把全部字体、FreeFonts、平滑字体都编进固件；
- 编译时 `-I<project>/sketch/src` 排在 `-I<lib>/TFT_eSPI` 之前，因此同名文件优先命中工程文件；
- 工程文件内的驱动/引脚/频率与 `build_opt.h` **完全一致**（即使遮蔽失效，build_opt.h 仍能兜底跑起来）；
- 副作用：**改了 TFT 配置后必须清理 `.build` 再编译**（缓存的 TFT_eSPI 目标文件不会因头文件替换而失效，
  增量编译可能仍用旧字体集，表现为"体积没变"）；已用 `nm` 验证字体符号为 0。
- 若哪天库更新换了启用行，本文件会被忽略（功能不受影响，字体体积回到原样），删掉它即可回退。

### 11.4 本轮代码复核（第三轮审核）

| 级别 | 位置 | 结论 |
|---|---|---|
| 已修 | `clock_view.h` 标题基线 | 标题 y=24 与日期带（y=49 起）存在 1px 交叠风险 → 上移到 y=22 |
| 已修 | `clock_view.h` 状态栏重绘 | 卫星数在 5Hz 下 ±1 抖动会每 120ms 重绘整条状态栏（闪烁+SPI 浪费）→ 状态色变化立即重绘、纯数值变化节流 1.5s、电池 2% 迟滞 |
| 已修 | `clock_controller.h` 菜单未命中 | `waitRelease(80)` 太短，按住空白处会空转 → 改 400ms |
| 已验证 | gps_manager.h | 语句集/波特率协商/校验和/校时/卫星去重逻辑自洽；`gps_probe` 以"完整合法 NMEA 行"判定，乱码不会误判 |
| 已验证 | clock_controller.h | 触摸压力窗口 70/30 双阈值；所有等待均有超时上界，无死等 |
| 已验证 | web_ota.h | `otaFmtCoord/otaFmtVolt` 整数定点格式化，缓冲区 16/12 B 足够 |
| **未修（需硬件/产品决策）** | weather_manager.h 天气文案 | TFT_eSPI 字体 1/2/4 无中文字库，高德返回的中文天气（"晴"/"多云"）在屏上无法正确显示，只能靠图标表达。要显示中文需另加 16×16 字模（现有 gps_view 的做法） |
| **未修（行为权衡）** | weatherFetch 同步 HTTP | 仍在主循环内阻塞 2~5s（30 分钟一次，且已避开触摸时刻）；彻底非阻塞需重构成状态机 |

## 十二、第五轮（v1.2.0）：TECH HUD 全站 UI + 网络收音机 + OTA/热点增强（2026-10-23）

### 12.1 实机验证结果（COM4 @115200，实测）

| 项 | 结果 |
|---|---|
| 烧录 | 成功：write-flash --flash-mode keep，1,273,211 B，Hash verified |
| 启动 | 成功：串口每秒输出 2026-10-23 BJT:02:02:52 UTC:18:02:52 sats=0 fix=0 trk=0 baud=9600 |
| WiFi | 已连 192.168.10.146，RSSI −43dBm |
| 内存 | heap 200 KB；Flash 1,273,211 / 2,031,616 = 63% |
| OTA | / 200、/api/status 200、/radio 200、/update 无认证 401 / 带认证 200、/favicon 204 |
| GPS | 失败：trk=0、nmeaAge=999999 —— 一条合法 NMEA 都没收到（硬件侧无数据） |
| 收音机 | 框架与接口正常；无 MP3 解码器，状态显示 NO DECODER（见 12.4） |

**烧录踩坑（重要）**：esptool 的 --flash-mode qio 会把 bootloader 头部从 02(DIO) 改写成 00(QIO)，
本板 flash 在 QIO 下起不来 → RTCWDT_RTC_RESET 重启循环。必须用
--flash-mode keep --flash-freq keep --flash-size keep。回读对比可确认：本地 E9 03 02 2F vs 烧后 E9 03 00 2F。

### 12.2 UI：TECH HUD 设计系统

新增 ui_widgets.h（设计系统）+ cjk_font.h（16×16 中文点阵，由 simhei 生成，71 字）：

- 统一：深空渐变背景 + 32px 网格 + 顶部光带；页头 26px / 页脚 22px；面板四角科技角标；面板标题统一右上角
- 控件：面板 ui_frame、进度条 ui_bar、标签芯片 ui_chip、深色玻璃按钮 ui_btn3d（按下内陷）、
  球面 FAB ui_fab（激活发光环）、页面点 ui_dots
- 中文：cjk_drawGlyph / cjk_draw / cjk_next，解决天气文案无法显示的老问题
- 页面：开机（MISSION CLOCK + 20 段进度条）、时钟（状态头 + 日期周几 + BJT/UTC 七段 + 状态条 + 6 键悬浮坞）、
  天气（实况 + 指标 + 4 日卡）、GPS（三宫格 + DMS + 时间）、雷达（极坐标 + 列表）、
  收音机（播放器 + 流统计 + 电台表 + 控制条）、菜单（3×4 中英混排）、键盘/配网页/删除页
- 修复：面板标题压中文标签、页头右侧文字压电池、菜单 ASCII 标签（GPS/WiFi）未绘制

### 12.3 OTA 与热点增强

| 接口 | 说明 |
|---|---|
| GET / | 状态页：时间/标题/IP/RSSI/运行时长/堆/GPS/时间源/电池/收音机 |
| GET /api/status | JSON：fw/uptime/heap/rssi/ip/sats/fix/baud/trk/nmeaAge/bat/volt/radio |
| GET /update | 固件上传（Basic Auth，实测 401/200） |
| GET /radio、POST /radio/save、POST /radio/del | 电台增删改（NVS 持久化） |
| POST /reboot | 远程重启 |
| AP 配网 | 科技风页面 + /scan JSON + /save JSON（返回 ok/ip 或 err）+ 失败自动恢复热点 |

### 12.4 网络收音机（能力边界）

已实现：电台管理（NVS，最多 6 个）、HTTP/ICY 连接、响应头解析、缓冲与码率统计、
I2S(PCM-L16) 输出与软件音量、Web 配置、UI 控制。

未内置 MP3/AAC 解码器（ESP32 固件无可用解码器）→ MP3 电台保持连接、显示码率，但不出声，
界面显示 NO DECODER。接入解码库后把 PCM 交给 radioWritePCM() 即可出声。
I2S：BCLK=18 / LRCK=19 / DOUT=23（接 MAX98357 或 PCM5102）。

### 12.5 GPS 诊断结论

新增 trk（GSV 跟踪星数）与 nmeaAge（距最近合法 NMEA 的毫秒数）。实测 trk=0 / nmeaAge=999999 / baud=9600：
固件在 115200 与 9600 下都收不到完整 NMEA（校验通过才算）。排查顺序：
1) 模块 3.3V/5V 供电；2) 模块 TX → GPIO27 是否有波形；3) GPIO26 → 模块 RX 是否接上（协商依赖它）；
4) 若模块实际接在别的引脚，改 gps_manager.h 里 Serial1.begin(...,27,26) 与 gps_probe() 的引脚。

## 十三、第六轮（v1.3）：可用收音机 + GPS 引脚自动探测 + 全页返回（2026-10-23）

### 13.1 网络收音机：真出声的落地方案

私有 npm 源不可用（@aily-project 不在 npmjs 上，AILY_NPM_REGISTRY 未配置）→ 无法安装 MP3 解码库。
改为三条通路，实测可用：

| 通路 | 说明 | 状态 |
|---|---|---|
| ICY/MP3 流 | 连接、头解析、ICY 元数据(曲名)、码率统计 | 可用（无解码器不出声） |
| PCM/L16 直通 | content-type 为 pcm/l16/wav 的 HTTP 流直接进 I2S | 可用 |
| **PC 中继（推荐）** | 设备 tcp/8099 收裸 PCM，PC 用 ffmpeg 解码任意电台 | **已实测** |

PC 端一条命令即可播放任意 MP3/AAC 电台：

    ffmpeg -i http://ice1.somafm.com/groovesalad-128-mp3 -f s16le -ar 44100 -ac 2 tcp://192.168.10.146:8099

实测：推送 352,800 字节 PCM（440Hz 正弦 2s）→ 设备状态 PC RELAY、码率 1411kbps；断开后自动 STOPPED。
I2S：BCLK=18 / LRCK=19 / DOUT=23（MAX98357 或 PCM5102）；无 DAC 时数据仍会接收但不发声。

默认电台（可在 /radio 页面编辑，NVS 持久化）：GrooveSalad / DroneZone / Lush / RadioPara / SpaceStation / DeepSpaceOne。

### 13.2 GPS：引脚自动探测 + 结论

新增开机自动探测：依次在 8 组引脚对上以 9600 试听 320ms，只有收到**通过校验的完整 NMEA** 才认定命中：
{27,26} {26,27} {16,17} {17,16} {4,5} {5,4} {18,19} {23,19}。

实测结果：**全部 8 组都收不到任何 NMEA** → 回退 RX27/TX26。串口打印：
    [GPS] init done RX=27 TX=26 baud=9600 1Hz
    nmeaAge=999999

结论：不是引脚接错，而是**模块侧完全没有输出**。排查：模块供电 → 模块 TX 是否有波形 → 模块是否损坏。

### 13.3 每页返回 + 页面历史

- 页头左上角统一返回键（27×18，命中区放大 3px），点击回到**上一个页面**（不是固定回主页）
- 页面历史栈 6 层：主页 → 天气 → GPS → 雷达 → 收音机 逐级可回退
- 主页在返回键位置画信号条 logo 作为视觉占位；其它页标题右移 28px 避让

### 13.4 构建与烧录

- 编译：1,275,971 B / 2,031,616 = **63%**，RAM 56,088 B (17%)
- 烧录：COM4 @115200，`write-flash -z --flash-mode keep --flash-freq keep --flash-size keep`，Hash verified
- 启动日志：`[RADIO] PCM link on tcp/8099`、`[OTA] ready http://192.168.10.146/`

## 十四、第七轮（v1.4.0）：央广/云南电台接入 + HLS 清单解析（2026-10-23）

### 14.1 电台列表（16 个，上限 24）

| # | 名称 | 地址 | 设备实测解析 |
|---|---|---|---|
| 0 | 中国之声 | ngcdn001.cnr.cn/live/zgzs/index.m3u8 | HLS .ts |
| 1 | 经济之声 | ngcdn002.cnr.cn/live/jjzs/index.m3u8 | HLS .ts |
| 2 | 台海之声 | ngcdn005.cnr.cn/live/zhzs/index.m3u8 | HLS |
| 3 | 神州之声 | ngcdn006.cnr.cn/live/szzs/index.m3u8 | HLS |
| 4 | 大湾区之声 | ngcdn007.cnr.cn/live/hxzs/index.m3u8 | HLS |
| 5 | 经典音乐 | ngcdn004.cnr.cn/live/dszs/index.m3u8 | HLS |
| 6 | 老年之声 | ngcdn011.cnr.cn/live/lnzs/index.m3u8 | HLS |
| 7 | 乡村之声 | ngcdn017.cnr.cn/live/xczs/index.m3u8 | HLS |
| 8 | 环球资讯 | satellitepull.cnr.cn/live/wxhqzx01/playlist.m3u8 | HLS |
| 9 | 轻松调频 | sk.cri.cn/915.m3u8 | HLS |
| 10 | 云南新闻 | satellitepull.cnr.cn/live/wxynxwgb/playlist.m3u8 | HLS v1 220k |
| 11 | 云南交通918 | satellitepull.cnr.cn/live/wxynjtgb/playlist.m3u8 | HLS v1 217k |
| 12 | 云南音乐 | satellitepull.cnr.cn/live/wxynyygb/playlist.m3u8 | HLS v1 213k |
| 13-15 | GrooveSalad / DroneZone / RadioPara | SomaFM / RadioParadise | MP3 (ICY) |

### 14.2 设备端 HLS 能力

解析主清单/媒体清单，输出：变体数(v)、目标码率(k)、分片后缀(.ts/.aac/.m4s)。状态显示 HLS LINKED。
无 MP3/AAC 解码器，因此不出声；出声走 PC 中继（见 13.1）。

**两个真实坑（都已修）**：
1. `WiFiClient::connected()` 在服务器发完即 close 时会提前变 false，导致响应头/正文读不到 →
   改为 `while (connected() || available())`。两条读取路径（跳头、读清单）都有此问题。
2. HLS 探测原先在 HTTP 请求处理函数里同步执行，阻塞数秒 → 改为延迟到 radioLoop 异步探测。

### 14.3 新增接口

| 接口 | 说明 |
|---|---|
| GET /api/stations | 电台表 JSON（i/name/url/kind） |
| GET /radio/tune?i=N | 远程选台；a=stop/next/prev 也可 |
| GET /api/net?url=... | 三步网络诊断：DNS / TCP / HTTP 首行 |
| GET /radio | 每台附带一键 ffmpeg 中继命令 + 增删改 |

### 14.4 构建与验证

- 编译：1,286,263 B / 2,031,616 = 63%
- 烧录：COM4 @115200，keep 模式，Hash verified
- 实测：`/api/net` → DNS 12ms / TCP 25ms / HTTP 200；`/radio/tune?i=10` → HLS v1 220k；
  状态 `HLS LINKED`；`/api/stations` 16 台且中文正常；`/radio` 页面含 16 条 ffmpeg 命令

## 十五、音频输出（v1.4.1）：I2S 测试音 + 引脚扫频 + I2C 探测（2026-10-23）

### 15.1 现场结论

| 探测 | 结果 |
|---|---|
| I2C 扫描（8 组引脚：18/19、18/23、19/23、4/5） | **无任何器件响应** → 板上不是 ES8388/ES8311 这类 I2C codec |
| I2S 初始化（18/19/23 @44.1k） | 成功（`i2s:true`），外设可用 |
| 推断 | 板上应为**纯 I2S 功放**（MAX98357/PCM5102 类，无需 I2C），或模拟/PWM 通路 |

### 15.2 新增工具

| 接口 | 说明 |
|---|---|
| GET /audio | 音频状态页：I2S 状态、音量、引脚、一键测试音、引脚扫频、配置表单 |
| GET /audio/test?ms=N | 播放 1kHz 测试音（默认 500ms） |
| GET /audio/sweep?ms=N | 依次在 6 组 (BCLK,LRCK,DOUT) 上放音，串口打印序号，用户听音定位 |
| GET /api/i2c | 8 组引脚 I2C 扫描（已避开背光/触摸/GPS，结束后恢复外设） |

扫频 6 组：1) 18/19/23  2) 23/19/18  3) 4/5/18  4) 5/18/19  5) 26/25/22  6) 5/25/26

### 15.3 注意

- 扫频/扫描会临时借用背光(21)、RGB(22)、GPS(26/27)、触摸(25) 引脚，结束后已自动恢复（ledc + RGB + Serial1）。
- 引脚组确认后写入 audio_cfg（NVS），`/audio` 表单即可持久化，重启不丢。
- 若 6 组都无声：可能功放带 AMP_EN 使能脚、或为模拟输入通路，需要板卡型号/原理图再定位。

## 十六、主板识别与音频输出方案（v1.5.0-cyd，2026-10-23）

### 16.1 主板确认（依据官方手册 PDF）

型号：**ESP32-2432S028R PLUS**（商品名 ESP32-2432S0248R-PLUS），ESP32-WROOM-32E / 4MB / 2.8" 电阻触摸。

手册 GPIO 映射表关键行：

| 模块 | 信号 | GPIO | 方向 | 说明 |
|---|---|---|---|---|
| 音频 | AUDIO_IN | **GPIO26** | 输入/ADC | 音频输入预留（同脚即 DAC2） |
| 音频 | AUDIO_EN | **GPIO4** | 输出 | 音频/功放使能预留 |
| LCD | LCD_BL | GPIO21 | 输出 | 背光（与本工程一致） |
| 触摸 | RTP_SCK/CS/DIN/DO/IRQ | 25/33/32/39/36 | — | 与本工程一致 |
| RGB 灯 | R/G/B | **17/22/16** | 输出 | 原代码 R/B 接反，已修正 |
| SD 卡 | CS/MOSI/MISO/SCK | 5/23/19/18 | — | 本工程未使用 |
| 扩展 SPI | SPI_CS | GPIO27 | 输出 | CN3 的 CS 脚 |

**CN3 不是 I2S**：放大板图后读针脚丝印为 `IO27(CS) IO18(SCK) IO12(MISO) IO23(MOSI)` —— 是 SPI 扩展口。
板上没有 I2C codec（`/api/i2c` 扫描 8 组引脚全空可佐证）。

### 16.2 音频方案（已实现）

结论：**声音走 ESP32 内置 DAC（GPIO26）→ 外部功放 → 喇叭**，与手册 AUDIO_IN/AUDIO_EN 定义一致。

接线（用户自备功放模块，如 PAM8302 / LM386 / TPA2016）：

| 板子 | 接到功放 |
|---|---|
| **GPIO26（CN1 音频脚 / AUDIO_IN）** | 功放 音频输入（LIN） |
| **GND** | 功放 GND（必须共地） |
| **GPIO4（AUDIO_EN）** | 功放 使能/静音脚（高电平使能，可留空） |

> CN1 是 2.0P 音频口；若板上已有功放芯片，CN1 即为喇叭输出，此时请从 GPIO26 取信号给外部功放。

### 16.3 固件实现

- 新增 DAC 输出模式（默认）：`hw_timer` 1MHz 计数、22.05kHz 采样中断驱动 `dacWrite(GPIO26)`，
  2KB 环形缓冲（约 93ms），中断里只做取数+写寄存器，不阻塞主循环。
- `AUDIO_EN(GPIO4)` 播放时拉高、停止时拉低（极性可配）。
- 16bit 立体声 PCM → 混单声道 → 8bit DAC；PC 中继/HTTP PCM 播放均走此通路。
- 网页 `/audio`：模式切换（DAC / 外部 I2S）、DAC 引脚、使能脚、采样率、音量、测试音、欠载计数。
- GPS 在本板不存在 → 默认关闭（`gps_cfg.en=0`），腾出 GPIO26 给 DAC；需要时 `/api/gps?en=1&rx=&tx=` 打开。
- 编译：1,330,795 B / 2,031,616 = 66%，RAM 61,760 B (19%)。

### 16.4 手册另外两条值得注意

1. 手册明确要求 TFT 用 **BGR** 色序（`TFT_RGB_ORDER TFT_BGR`），本工程当前是 `TFT_RGB`。
   若屏上红蓝相反，把 `sketch/src/User_Setups/Setup_CH13613_ESP32_S3_QSPI.h` 里改成 TFT_BGR 即可。
2. 背光 GPIO21 与工程一致，无需调整。

## 十七、第八轮（v1.6.0）：收音机本地解码出声（2026-10-23）

### 17.1 根因与库选型

- **根因**：固件从未内置 MP3/AAC 解码器，中文台全是 HLS(AAC) → 只“连通+显示”不出声（v1.3~v1.5 时代限制）。
- 目录检索（coder_library_search，aily + registry 两范围）：ESP32-audioI2S 两个包（schreibfaul1 v4）标注 **PSRAM + 外部 I2S DAC**；本机 WROOM-32E 无 PSRAM、音频走内置 DAC GPIO26 → 缺关键能力，排除；其余为外置串口 MP3 模块/I2C codec 驱动；registry 无 ESP8266Audio → **能力缺口成立，走本地库**。
- 方案：`sketch/libraries/libhelix`（pschatzmann/arduino-libhelix v0.9.4，Helix MP3 + AAC 含 SBR），完整库根复制（保留 library.properties/License/README/src；删除 examples 内 7MB 内嵌示例音频数据）。

### 17.2 实现

| 文件 | 改动 |
|---|---|
| `sketch/src/radio_decoder.h`（新增） | ① ICY/MP3：字节流→Helix MP3→PCM（首帧解码成功转 PLAYING，12s 无首帧判 NODEC）② HLS：主清单→变体→媒体清单状态机（相对/绝对 URL 解析、MEDIA-SEQUENCE 用 strtoull 防 32 位溢出、段队列≤4、失败 4s 自愈重试）→分片增量下载→**MPEG-TS 解复用**（PAT/PMT/PES，stream_type 0x0F=ADTS AAC、0x03/04=MP3）→Helix AAC→PCM ③ PCM 统一混单声道+音量缩放→DAC 环形缓冲 |
| `radio_manager.h` | DAC_RING 2048→8192（185ms@44.1k）；新增 dacSetRate()（按流采样率重配 DAC 定时器，8k–48k）；**dacPushPCM 补上音量缩放**（原 DAC 通路音量无效）；HLS 选台先 radioAudioBegin 再拉流；删除已无用的 radioHlsProbe；ICY 曲名过滤非 ASCII（屏无 UTF-8 字库） |
| `main.cpp` | 直接 include MP3DecoderHelix.h/AACDecoderHelix.h（本构建依赖扫描只认 main.cpp 直接 include，同 B2）；FW_VERSION → v1.6.0 |
| `radio_view.h` | 播放中无曲名时 STREAM 区显示编码信息（STEREO 44100Hz 等） |

### 17.3 CDN 实测事实（宿主机 curl，2026-10-23）

- 中国之声 `ngcdn001.cnr.cn/live/zgzs/index.m3u8` = **媒体清单直出**，相对 `.ts` 分片 10s/片，TS 内为 **ADTS AAC-LC**（`ff f1` 同步字）。
- 云南 `satellitepull.cnr.cn` = 主清单 1 变体（116.53.37.115，带 wsSession token 绝对 URL）→ 媒体清单 3s/片；token 每次拉取刷新，逐轮重拉清单即可跟随。

### 17.4 资源

| 项 | 值 |
|---|---|
| Flash | 1,458,240 / 2,031,616 = **71.8%**（v1.5.0-cyd 为 65.5%，+127KB） |
| 静态 RAM | .dram0.data 27,188 + .bss 77,240 ≈ 104KB；解码器状态运行时 malloc（MP3 ~15KB，AAC+SBR ~40KB，heap 充足） |
| 链接验证 | nm 确认 MP3Decode/AACInitDecoder 已链入 main.elf；.build/library/libhelix/*.o 全部编译 |

### 17.5 验证与未验证

- ✅ `project_build` 通过（esp32:esp32:esp32 / no_fs）
- ✅ 库目标文件编入 + 解码器符号链接确认
- ⚠️ **实机出声未验证**：需烧录后选台观察串口 `[DEC] AAC/MP3 first frame -> PLAYING` 与扬声器
- ⚠️ **COM4 当前应答的固件与本工程不符**（见 17.6），烧录前必须确认目标板

### 17.6 串口日志异常（log_2026-10-23T08_23_08_042Z.txt）

- 日志格式 `up=/az=/el=/tb=/mag=/https=/net=/ap=/ma=/voice=STANDBY`、IP 172.16.1.66、up≈23h。
- 本工程固件从不输出此格式（本工程为 `BJT/UTC/sats/fix/trk` 行 + `[GPS]/[RADIO]/[DEC]` 标签；历史记录 IP 为 192.168.10.x）。
- 结论：**当前 COM4 应答的是另一套固件/另一台设备**。在其上验证收音机/GPS 前必须先确认目标，避免误刷。

### 17.7 串口全量状态输出（v1.6.0 追加）

每秒 1Hz 输出四行（UTF-8 直出，串口终端可显中文）：

```
[SYS]   日期 BJT/UTC src=GPS/NTP/NONE title mode(STA/AP) rssi ip bat(% mV chg) heap uptime
[GPS]   sats fix trk baud sync lat lon
[WX]    城市 天气 温度 湿度 风向风力 预报天数（无数据时 no data）
[RADIO] state st(电台名) kbps vol dac rate underrun info(解码信息) title
```

替换原单行日志；已编译通过，bin 1,459,296 B = 71.8%（+1KB，%.5f 浮点格式化回链）。
### 17.8 实机调试记录（v1.6.1，2026-10-23）

实机（COM6/CH340）迭代中发现并修复：

| # | 问题 | 修复 |
|---|---|---|
| R1 | **HLS 状态被误判 ERROR**：radioLoop 仍检查 ICY 的 radioClient（HLS 用自己的 hlsCli，必然未连接）→ 首圈即 ERROR 并 radioAudioEnd 停 DAC → 永不出声（即“全部 error”） | 断线检测加 `hlsPhase==HLS_IDLE` 条件；HLS 20s 无首帧才判 ERROR |
| R2 | **每秒串口日志只在时钟页输出**（收音机页每圈 return） | 日志块移到 120ms 显示节流之前，任何页面都输出 |
| R3 | satellitepull 系（环球资讯/云南）变体 token 过期 → waiting 死循环 | 连续 3 次无新段自动回主清单重取 token；RETY 同样回主清单 |
| R4 | 点击选台瞬间开 DAC/功放 → 电流冲击，且无数据时 ISR 空转百万次 underrun | **DAC/功放改为首帧解码成功后开启**（decOnMp3/decOnAac 回调）；PCM 直通/中继仍立即开 |
| R5 | **PES 提取零输出（in=0）**：tsPesPayload 凑头分两段，9B 后即 return 丢弃本包剩余字节，后续 continuation 包也被丢 | 重写：连续积累至 `9+pesBuf[8]`，跨包不丢字节；tsDemux 对 `pesLen>0` 的同 PID 包继续送入 |
| R6 | USB 串口在大流量时频繁 DEVICE_DISCONNECTED，诊断盲区 | 新增 **dlog 环形缓冲（48 行）+ `/api/log` 接口**，WiFi 下远程看完整日志；新增 [BOOT] 复位原因、PMT 节流、分段下载统计（in/fed/ring） |

诊断链路验证：清单✓ → 分片 252KB×N 完整下载（1457kbps）✓ → TS/PMT pid=257 AAC✓ → 解码器 begin✓；R5 修复后待稳定供电复测 in/fed/first-frame。


### 17.9 供电欠压（记录，后由用户改善供电解决）

- `reset=9`（欠压类）：大流量发射时电池 3.47V 塔陷复位；软件已降发射功率 + 首帧才开功放。
- 用户改善供电后（3.80V 稳定）恢复正常；期间发现 15dBm 降功率会导致**上行丢包**（拉流断续/no header/Web 无响应），已恢复默认功率。

### 17.10 实机迭代（v1.6.3，2026-10-23）

| # | 问题/需求 | 处理 |
|---|---|---|
| R7 | ngcdn HLS 对频繁新建连接限流（间歇 no header/no media，大部分台 no media） | **换源**：采用用户实测的 16 台蜻蜓 MP3 直连清单（单长连接对抖动容忍度高）；NVS ver→5 强制刷新默认表；删除当前网络全灭的 8 个死台 |
| R8 | UA 被蜻蜓按浏览器 UA 拦截 | 两处 HTTP 请求 User-Agent 换为 Mozilla/5.0 |
| R9 | **断流无自动恢复**（免费源间歇停发→永久静音） | 新增**断流自动重连**：TCP 死或 6s 无新数据→静默重连当前台（最多连续 5 次，首帧恢复后清零）；DAC/功放首帧才开 |
| R10 | 新台名汉字不在字模表（屏上缺字/乱码） | cjk_font.h 重建为 **112 字**（GDI+ AntiAlias 15px 黑体，覆盖全部台名用字）；原 SingleBit 渲染笔画断裂已修复 |
| R11 | DAC 定时器 1MHz 整数截断：48kHz 实际跑 50kHz（音调偏高 4%） | 定时器改 5MHz 计数，误差降至 +0.16% |
| R12 | 缓冲扩容与 DRAM 预算 | MP3 进料环 16KB（≈0.8s），AAC 环 32KB（HLS 备用），DAC 环 4KB；DRAM 118K/36% |

验证：蜻蜓中国之声 PLAYING（kbps 146→67 波动为免费源固有供给波动，断流自动重连兜底）；字模已覆盖新台名全部用字。实测源清单见 `.assets/网络广播源_实测可用_2026-10-23.md`。


### 17.11 GPS“无显示”的已知背景（v1.5 起即如此，与本轮无关）
- v1.4 实测：8 组引脚均收不到任何合法 NMEA（模块侧零输出，见 §13.2）；v1.5 起 **GPS 默认关闭（`gps_cfg.en=0`）**，腾出 GPIO26（GPS_TX 与 DAC 同脚）给音频 → GPS 页无数据是**记录在案的硬件/设计现状**。
- GPS_TX 与内置 DAC 同为 GPIO26：**GPS 与收音机出声互斥**，需要取舍（可用 `/api/gps?en=1` 重启 GPS，但收音机 DAC 通路会被占用）。

## 十八、第十轮（v1.7.0）：radio-esp32-kit 卡顿修复移植 + 130 台频道同步（2026-11）

外部参考包 `radio-esp32-kit/radio-universal`（同机另一工程抽出的收音机模块，含 12 条卡顿修复手册与 130 个实测可用电台）移植进本工程。

### 18.1 卡顿根因与修复对照（卡顿手册 docs/01-stutter-playbook.md）

| # | 根因（旧代码） | 修复 |
|---|---|---|
| P0 | **icy-metaint 解析错位**：`line.substring(11)` 连冒号一起 `toInt()` → 恒 0 → 请求了 ICY 元数据却从未剥离，元数据块直接灌进 MP3 解码器（规律性杂音/卡顿） | 偏移改 12；元数据正常剥离，曲名恢复显示且流干净 |
| #3 | 拉流+解码全在 `loop()`，与 TFT 重绘/GPS/Web 服务器抢同一个任务，刷屏阻塞即断音 | **常驻 radioPlay 任务**（核1/优先级6/栈12KB，RadioWorker 模型：代际计数 + 任务通知，全生命周期只创建一次） |
| #5 | MP3 进料环解 16KB 静态（≈2s@64kbps），无预缓冲 | 运行时规划：无 PSRAM 48KB（回退 32KB）；**预缓冲 20KB（≤环 45%，3s 超时兜底）** |
| #6 | 起步即解码，TCP 慢启动阶段必抖 | 预缓冲后再开声（见上） |
| #9 | 每次调音量 `radioSave()` 整表写 NVS（130 台时代会写爆分区且闪存写卡顿） | `radioSaveVol()` 只写 int；整表只在用户编辑时以 **blob** 持久化（ver=7） |
| #10 | 单次网络读 384B + 环形缓冲逐字节搬运 | 1KB 块读 + DecRing 块 memcpy（回绕分段） |
| #2 | DAC 环 4KB ≈ 185ms | 加深到 8KB（≈372ms @22.05kHz） |
| — | 非 200 响应（错误页/重定向）直接喂解码器 | 状态行校验（ICY 200 / “ 200”），非 200 走重连 | 
| — | 断流看护逻辑分散在 radioLoop（与 worker 化冲突） | 会话内自愈：TCP 断/6s 无数据→重连（≤5 次，首帧恢复清零）；12s 无首帧→NODEC；重试耗尽→ERROR |

已具备（无需改）：#1 `WiFi.setSleep(false)`（setup 已有）；本轮在 `wifiConnect()` 成功后补设，覆盖 AP 配网重连路径。

### 18.2 架构变化

- `radio_manager.h` v5：ICY/PCM 直连流全部移入 worker；HLS 状态机与 PC 中继仍在 loop（互斥不重叠）；切台/停止 = 代际 + 通知 + 等收尾（≤6.5s），不再每台建/杀任务（防堆碎片）。
- `radio_decoder.h`：DecRing 重写（32 位单调索引、非 2 的幂容量、块拷贝）；`decMp3Ring` 由 `radioWorkerStart()` 按内存规划绑定（PSRAM 512KB / 内部 48KB / 回退 32KB），分配失败时拒绝播放并写日志，不空指针。
- 电台表：NVS ver=7，整表单 blob（130 台约 7.5KB，远小于旧方案 260+ 键）；默认表只存 flash，不写 NVS。

### 18.3 频道同步（130 台）

- 内置表替换为 radio-esp32-kit 实测清单（129 蜻蜓 `lhttp .../64k.mp3` + RadioParadise）；旧表中的 AsiaFM/CRI 劲曲/第一财经等未在实测清单内，一并移除。名称个别异体字规范化（沉阳→沈阳、寧波→宁波、寧夏→宁夏）。
- `RADIO_MAX_STATIONS` 24→160；Web `/radio` 页改分页（24 台/页）；`/api/stations` 加大预留。
- **字库**：`cjk_font.h` 保留原 115 字 SimHei 位图，新增 99 字（GNU Unifont/WenQuanYi 16x16 点阵，hex 原样存 flash、首绘解析进 RAM 3.2KB），全部 130 台名用字可显；hex 数据已逐字与 unifont.hex 源校验（99/99 全匹配）。

### 18.4 验证状态

- 编译通过：Flash 1,446,768B（71%），DRAM 117,840B（36%，余 209,840B）。
- 实机未刷写。上机自检要点（串口）：`[RADIO] loaded 130 stations`、`[RADIO] ring=49152 B prime=20480 psram=0 tier=internal`、`[RADIO] worker ready core=1 prio=6`；播放中 `primed ... in ...ms` 后 `[RADIO] state=PLAYING`，`underrun` 计数应基本不涨（每秒 [RADIO] 行）；刷屏/调音量时不应断音。

### 18.5 实机反馈：播放中自动重启（v1.7.1 热修）

现象：v1.7.0 刷入后收音机播放触发整机重启。无串口回溯，按代码审查修复可确认的缺陷：

| # | 问题 | 处理 |
|---|---|---|
| H1 | **跨任务 String 竞争**（worker 化引入的新风险类别）：worker 直接给 `radioTitle`/`radioHlsInfo`（堆上的 String）赋值，与 loop 侧（radio_view / 每秒串口日志 / web）读取并发；撕裂的指针可致堆损坏 → panic 重启 | 任意任务写固定 char 缓冲（临界区 + 版本号），只有 loop 任务把文本落到 String（`radioTextApply()`，loop 自己调用 setter 时立即生效） |
| H2 | 重连后 `decFirstFrameMs` 已非 0 → 首帧回调不再触发 → 状态卡在 CONNECTING（有声音但 UI 不回 PLAYING） | 重连成功后清 `decFirstFrameMs`，下一帧重新置 PLAYING |
| H3 | worker 栈 12KB 余量未知 | 加到 16KB；会话结束打印 `worker stack hwm=` 剩余字节 |
| H4 | 重启原因只在注释里说明、且映射有误 | 开机按 `esp_reset_reason()` 打印 HINT：4=panic 5/6=看门狗 9=欠压 |

仍需实机确认的根因分支：**reset=9 → 供电/功放冲击**（见 §17.9，与软件无关）；**reset=4 → panic**，需串口 Guru Meditation 回溯定位。

### 18.6 实机反馈：不重启但屏幕冻住/触摸无响应（v1.7.2 热修）

现象：v1.7.1 刷入后不再重启，但播放时屏幕卡死、触摸无响应、无法返回。根因（代码审查定位）：

| # | 问题 | 处理 |
|---|---|---|
| H5 | **worker 拉流环缺无条件让出**：`vTaskDelay(1)` 原在 `if (got > 0)` 分支内；当 socket 处于 `available()>0` 但 `read()≤0` 的异常态（半开连接/复位竞态）时，worker 以优先级 6 在核 1 全速自旋，饿死同核 loopTask（优先级 1）→ 屏幕冻住/触摸不响应；IDLE1 不在任务看门狗监视内 → 不重启。与 v1.7.0「播放即重启」（v1.7.1 修复的 String 竞争）为两个不同缺陷 | `vTaskDelay(1)` 改为每趟无条件执行；连续 50 次读失败直接断线重连（read err）；响应头解析与 HLS 读循环同样补上读失败让出 |
| H6 | `radioStop()` 无条件关 worker 的连接：若等待超时（worker 还在 DNS/connect），两任务同时重赋 `radioClient` 有并发风险 | 仅 worker 空闲时才由 loop 关连接；否则记日志，worker 会话结束时自己关；头解析段（最长 4s 无代际检查）出口补代际检查，停止等待上限降到 4.5s |
| H7 | `radioClient` 读超时兑底 | 连接后 `setTimeout(1000)`（默认 30s） |

验证状态：编译通过（Flash 71%，DRAM 36%）。实机待复测：播放时 UI 应持续可触摸、可返回，切台/停止无长时间冻屏。

### 18.7 实机反馈：电台连接 ERROR、无法播放（v1.7.3 热修）

根因（结合 radio-esp32-kit 实测注释定位）：蜻蜓收到 `Icy-MetaData: 1` 请求时返回 **chunked+ICY 混合流**（kit 原文：实测 qingting.fm 必现）。旧固件 metaint 解析有 bug、从不剥离也从不去 chunk，靠 Helix 硬同步硬吞——那正是最初卡顿的根源；v1.7.x 修好了 metaint 解析后，剥离逻辑与 chunk 边界系统性错位，解码器拿到的是损坏数据流 → 播放失败报 ERROR。

| # | 处理 |
|---|---|
| H8 | **不再请求 Icy-MetaData**（对齐 kit 实测结论：不请求则蜻蜓返回纯 MP3 流）。旧固件因解析 bug 从未显示过曲名，无功能损失 |
| H9 | 新增 **chunked 解包兑底**（transfer-encoding 检测 + 十六进制块长度状态机 + 0 长度块收尾），任何强制 chunked 的源也能拿到纯流字节 |
| H10 | 会话启动打印 heap/最大连续块（定位「MP3 begin FAILED」类堆不足）；开机网络环分配失败时选台前自动重试 |

验证状态：编译通过。实机待复测：选台 → CONNECTING → ~3s 内 primed+PLAYING 出声。

### 18.8 实机反馈：v1.7.4–v1.7.7 迭代（串口实锤链）

| 版本 | 现象 | 根因（串口证据） | 处理 |
|---|---|---|---|
| v1.7.4/5 | 选台后 `reset=6`（任务看门狗）/ 不重启但冻屏 | `line += ch` 用了 `int` 重载：`"HTTP/1.1 200 OK"` 被拼成 `7284848047…` 十进制文本 → 恒报 `bad status` → 5 次 60ms 连打触发 CDN 限流；worker 以优先级 6 自旋饿死 loopTask | `(char)ch` 强转；每趟无条件 `vTaskDelay(1)`；连续 50 次读失败断路 |
| v1.7.6 | 蜻蜓「响应头后零数据」6s stall → 重连 `tcp fail` | 蜻蜓 CDN 对本机公网 IP **限流**（数十次测试连接触发：先软限流=头后不发体，再硬限流=拒连）。`/api/net`（UA=diag）同时能收数据，证明源与设备网络均正常 | 改用 kit 实测 UA `movecar-radio/1.0`（v1.7.7）；**重连指数退避 0.5/1/2/4/8s**（v1.7.9，原 60ms×5 会把 IP 打进黑名单） |
| v1.7.7/8 | RadioParadise 选台后 **`reset=4` PANIC**，`last step=hdr` | 串口 `abort() was called at PC 0x401a2ad3 on core 1`。用 `.build/main.map` 符号化回溯：`radioWorker → radioSession → decStartMp3 → CommonHelix::begin → Vector::resize_internal → operator new[] → operator new → __cxa_throw(bad_alloc) → std::terminate → abort`。**解码器 7 块结构体分配后堆碎片化，`pcm_buffer.resize(5120)` 的 `new` 失败；ESP-IDF 禁用异常展开，连 `nothrow new` 也拦不住 → terminate → 重启。** v1.7.8 只在 memset 前判空，崩点在 resize 内部，守护永远到不了 | v1.7.9：① libhelix `Vector::newArray/deleteArray` 改 `calloc/free`（失败返回 NULL，不抛）；`resize_internal` 失败保留旧缓冲不 assert；基类 `Allocator::allocate` 的 `while(1)` 改返回 nullptr ② **解码器在 TCP 连接前预分配**（连接后 lwip pbuf/头部 String 会切碎堆）；`begin()` 失败 → 干净 ERROR `low mem` 并打印 heap/最大块 |

### 18.9 v1.7.10：第三类崩溃（任务看门狗 abort）与最终收敛

串口实测（v1.7.9 重连 #1 后）：

```
E (297616) task_wdt: Task watchdog got triggered … - radioPlay (CPU 1) … Aborting.
rst:0xc (SW_CPU_RESET)
```

根因：硬件 TWDT=5s（sdkconfig `CONFIG_ESP_TASK_WDT_PANIC=y`）对有界网络阻塞的叠加（DNS≤10s / connect 3s / send 1s）太紧；限流中的 CDN 边缘节点对 SYN/数据「吞而不答」时叠加超 5s → abort 重启。

处理：**不再订阅硬件 TWDT，改软看门狗**——worker 每圈 `RADIO_WDT_FEED()` 打点；`radioLoop()` 发现会话期 15s 无打点 → 跨任务 `radioClose()` 关 socket 解除阻塞（阻塞中的 connect/send/recv 立即返回错误）→ worker 走 `giveup_or_retry` 的 stuck 分支干净收尾（ERROR + `stuck`），不重启。

### 18.11 v1.7.16："没有声音"最终定位——宽带出口对 80 明文 HTTP 大流量限速

实测证据链（同网络 PC 与设备同症状）：

| 测试 | 结果 |
|---|---|
| HTTPS 大页面（baidu 264KB，PC） | ✅ 完整 |
| 纯 HTTP 极小页面（detectportal ~60B，PC） | ✅ 通过 |
| 纯 HTTP 大文件（neverssl / cachefly / tele2，PC） | ❌ 卡死/超时 |
| 蜻蜓/RP 流（80 端口，设备+PC） | ❌ 200 头后零正文（MTU 压到 1280 后仅 ~24kbps 渗流） |
| 天气 API（HTTP 大响应，设备） | ❌ 整夜 no data |

→ 判定：出口（光猫/运营商 DPI）对 80 端口持续下行限速，与固件/CDN 无关。昨日深夜起恶化（此前可播）。对策：

1. 用户侧重启光猫/路由器（此类限速多为局端会话级）；无效则用手机热点验证（应立即出声）；再无效向运营商报修。
2. 固件侧 https 绕行（v1.7.14）：两家电台 443/TLS 均验证可用（按主机名连接带 SNI），但 mbedtls 双 16.4KB 缓冲 + 解码器 37KB 在无 PSRAM 的 ESP32 上无法共存（运行时堆碎片差 ~100B，`SSL - Memory allocation failed`，干净失败不崩溃）。启动时预留 34KB 的方案（v1.7.15）实测引发静默重启循环，已回退；TLS 代码保留（表内 RadioParadise 为 https 源，堆宽裕时可用）。

### 18.12 v1.7.16 稳定性验证

- ✅ 启动循环解除（uptime 连续 10→186s，无重启）
- ✅ 会话全程：预分配 → tcp fail → 退避 0.5~8s → 干净 ERROR，UI 正常
- 另修：DNS 缓存 10 分钟 TTL + 失败即失效（曾拿着限流窗口的旧边缘 IP 连 6 小时）；/api/mtu + /api/net cap/ms 扫参诊断接口

### 18.10 当前验证状态（v1.7.10，历史）

- ✅ 选台不再重启、不再冻屏（三类崩溃根因全部消除：① bad_alloc abort；② TWDT abort；③ 自旋饿死）
- ✅ 解码器 TCP 连接前预分配（session heap 69396→32428，37KB 结构体+缓冲完整落入 36852 连续块）
- ✅ 退避重连 0.5/1/2/4/8s；软看门狗兑底；ERROR/NODEC 状态干净、电台名保留、UI 可继续操作
- ⏳ **出声验证被 CDN IP 限流阻塞**：本机公网 IP 被 lhttp.qingting.fm（及 RadioParadise）临时限流（软限流=回 200 头后不发体；硬限流=拒连）。同 IP 的 PC 直接拉流同样超时，证实为 IP 级限流（非 UA/固件问题）。约 2 小时内 ~60 次测试连接触发，冷却时间未知（通常 30 分钟～2 小时）。冷却后单次 tune 即可验收。
- 已知外部约束：短时多次连接会被封 IP；固件侧退避+预分配+软看门狗已把自身连接频率降到安全水平

## 十九、v1.7.19：无声音/连不上流/连不上电台 根因修复（2026-11-23）

v1.7.18 实机（COM3 串口 + HTTP 192.168.10.15）抓到决定性证据，先是定位三大根因，烧录 v1.7.19 后再次抓日志又发现更直接的**根因 0（DNS 解析 0.0.0.0）**。此前常把故障误判为「CDN 限流 / 宽带出口限速」，本轮证据链证明网络与 CDN 均正常（宿主机同网连续 6 次 curl 全 200），**v1.7.16 的出口限速结论在本次被推翻**；故障在设备自身——堆碎片化 / 诊断接口卡死 / 诊断环淹没见根因 1–3，而「连不上服务器 / 连不上流」的直接真因是根因 0 的 DNS 坏 IP。

### 19.1 决定性证据链（实机抓取）

设备持续 `[RADIO] state=ERROR / state=CONNECTING`，`info=low mem`，`beat=0`（worker 从未真正拉流）。完整日志：

```
[BOOT] fw=v1.7.18 reset=1 heap=196088
[RADIO] ring=32768 B prime=14745 psram=0 tier=internal heap=93652
[RADIO] worker ready core=1 prio=6
[RADIO] session '上海经典947' gen=2 heap=66752 largest=31732
[DEC] MP3 begin FAILED (heap?)  ×2
[RADIO] decoder prealloc failed heap=67852 largest=32756
[RADIO] worker stack hwm=12232 B
```

另一轮（解码器偶发 begin 成功时）：heap 66488→33800，随后 `[NET] bad status []`、`tcp fail lhttp.qingting.fm:80`、auto reconnect #1/#2。

对照实验（宿主机同网同请求，HTTP/1.0，UA=diag，直连 IP 123.60.16.94）：拿到 `200 OK` + chunked 流，12 秒 144KB；连续 6 次全部 200 → **证明 CDN 未限流、网络正常**，故障在设备侧。

### 19.2 根因 1–3 与修复（堆碎片化 / WebServer 卡死 / 诊断环淹没）

| # | 现象 | 根因（证据） | 修复 | 文件 |
|---|---|---|---|---|
| 1（主因） | 无声音 / 选台 `low mem`（堆耗尽） | MP3 解码器在**选台时**才 `decMp3.begin()` 分配 ~32KB 连续块，`radioStop` 又 `decStopAll→end()` 释放；在已碎片化的运行时堆上反复分配。`largest=31732` 卡在需求边界 → `begin()` 时好时坏 → `low mem` → worker 直接 `return` → `beat=0` → 永不拉流 | 解码器改为**开机堆最干净时（196KB）预热常驻**（`radioWorkerStart` 里 `decMp3Warmup()`）；切台/停止只 reset 状态，不再 `end()/begin()`；PCM 直通另设 `decMp3Release()` 显式释放 | radio_decoder.h、radio_manager.h |
| 2 | 一调 `/api/net` 就 Empty reply，需复位恢复 | `otaApiNet` 里 `resp += (char)c.read()`，`read()` 返回 `-1` 时追加 0xFF 垃圾，且循环最长阻塞 15s，卡死 `loop()` 中的 `handleClient` | `read<0` 则 `continue`、超时压到 2s、无条件让出（yield）、`c.stop()` 兜底 | web_ota.h |
| 3 | 关键 `[NET]`/session 日志被挤掉，难以定位 | 每秒 `[SYS]` 行用 `dlogf` 写 48 行环形缓冲，8 分钟全覆盖 | SYS 锚点行改 `Serial.printf` 不进 ring；DNS 解析后加 `[NET] connect host->ip:port` 日志，便于定位 CDN 边缘节点 | main.cpp、radio_manager.h |

### 19.3 根因 0（主因补充）：DNS 解析 0.0.0.0 ——"连不上服务器/去不到流"的直接真因

烧录 v1.7.19 后立即抓启动 + 选台日志（验证三大根因修复是否生效，同时暴露真因）：

```
[BOOT] fw=v1.7.19 reset=1 heap=196088
[DEC] MP3 warmup OK (resident) heap=61148   ← 解码器预热修复确认生效
[RADIO] worker ready core=1 prio=6
[OTA] ready http://192.168.10.15/
[RADIO] session '上海经典947' gen=2 heap=34244 largest=30708
[NET] connect lhttp.qingting.fm -> 0.0.0.0:80   ← 决定性证据
[NET] tcp fail lhttp.qingting.fm:80
auto reconnect #1/#2
```

`[NET] connect lhttp.qingting.fm -> 0.0.0.0:80` 是决定性证据：设备 DHCP 下发的本地 DNS 把域名解析成 `0.0.0.0`，且 `WiFi.hostByName()` 返回 `true`，被旧代码当成有效 IP 接受并缓存 10 分钟，导致持续 `tcp fail`。

对照实验：宿主机同网 `nslookup lhttp.qingting.fm`（DNS 222.172.200.68）= `123.60.16.94`，`curl` 直连 `200 OK` + chunked 流 → 域名与 CDN 均正常，坏 IP 出在设备侧 DNS 解析环节。

→ **结论修订**：「连不上流」的直接真因是 DNS 0.0.0.0，不是 CDN 限流、不是网络出口。FIXES.md 早期 v1.7.16 的「宽带出口对 80 端口限速」结论在本次被推翻（宿主机连续 6 次 curl 全 200，网络正常）。

修复（v1.7.19 第二轮，文件 wifi_manager.h、radio_manager.h）：

| # | 处理 |
|---|---|
| D1 | `wifiConnect` 成功后 `WiFi.setDNS(223.5.5.5, 119.29.29.29)` 改用公共 DNS（阿里主、腾讯备），只改 DNS 不改 IP/网关 |
| D2 | `radio_manager.h` 新增 `ipIsValid()` 拦截 `0.0.0.0`/非法 IP；`dnsCacheValid` 增加 IP 有效性判断，杜绝坏 IP 缓存；`dnsCacheDrop` 清 `dnsCacheMs` |
| D3 | 两处解析点（`radioHttpOpenOnce`、`radioSession`）解析失败或 `0.0.0.0` 时重试一次再失败 |

### 19.4 验证状态

- 版本 v1.7.18 → **v1.7.19**（main.cpp、web_ota.h、sketch/preprocess.json 已同步；第二轮 DNS 修复涉及 wifi_manager.h、radio_manager.h）
- ✅ 编译验证：`aily-builder compile` 通过，Flash 1451824 B（71%），DRAM 118088 B（36%），输出 `.build/main.bin`
- ✅ 解码器预热生效：`[DEC] MP3 warmup OK (resident) heap=61148`（v1.7.19 实机日志确认）

## 二十、v1.7.20：DNS 投毒/污染根因修复（2026-11-23）

第十九轮 v1.7.19 已用 `ipIsValid()` 挡住 0.0.0.0 并改公共 DNS，但实机仍出现 `dns fail/invalid`。本轮依据实机日志 + Arduino core / lwIP 源码 + 独立复核，把根因坐实为**本地 DHCP DNS 对目标域名返回 NOERROR + A=0.0.0.0 的投毒/污染应答**，改用 UDP 直查公共 DNS 绕开污染链路。

### 20.1 症状与证据链

| 证据 | 结果 |
|---|---|
| v1.7.19 实机选台 | `[NET] dns fail/invalid lhttp.qingting.fm -> 0.0.0.0`，选台卡 ~9s 后 `RADIO_ERROR` |
| 同设备 NTP | `pool.ntp.org` 解析成功（日志 `src=NTP`）→ 设备 DNS 链路本身可用，仅该域名被污染 |
| 宿主机直查 `223.5.5.5:53` | 同域名 1~3ms 返回干净 A 记录 `123.60.16.94`（TTL 60，无 CNAME）→ 出口 UDP53 正常、域名本身正常 |

→ 判定：不是出口限速、不是 CDN 故障、不是固件解析笔误，而是**本地 DHCP DNS 对该域名的应答被投毒**，且旧固件全盘信任该应答。

### 20.2 根因链（源码级）

| # | 环节 | 机理 |
|---|---|---|
| 1 | 投毒应答被当合法结果 | 本地 DHCP DNS 返回 `NOERROR + A=0.0.0.0`；lwIP 把全 0 当合法结果写进 `dns_table` 并返回 `ERR_OK`；Arduino `NetworkManager::hostByName`（NetworkManager.cpp:117-135）不校验直接 `return 1` → 「返回 true 但 IP=0.0.0.0」 |
| 2 | 公共 DNS 被 DHCP 回退 | `WiFi.setDNS()` 写入的 MAIN/BACKUP 槽会被 DHCP 续租写回本地 DNS，开机设一次必被回退；且 `setDNS` 只换服务器、不清已缓存的 0.0.0.0 负缓存 |
| 3 | 换 DNS 不触发清缓存 | Arduino core 只在 IP 状态变化时清缓存（NetworkManager.cpp:80-86），换 DNS 不触发 |
| 4 | 负缓存长期沿用 | 命中 0.0.0.0 负缓存 → 每次解析直接拿到全 0 → 持续 `tcp fail` / `RADIO_ERROR` |

### 20.3 修复（v1.7.20）

| # | 处理 | 文件 |
|---|---|---|
| a | `setDNS(223.5.5.5/119.29.29.29)` 后显式 `dns_clear_cache()` 丢弃旧负缓存；新增 `#include "lwip/dns.h"` | wifi_manager.h |
| b | 自实现 UDP DNS 直查 `radioDnsQueryUdp()`：手工构造标准 DNS A 查询报文，经 `WiFiUDP` 向 223.5.5.5 / 119.29.29.29:53 各查一次；三重校验（事务 ID、应答源 `remoteIP` 必须是目标 DNS、A 记录 `ipIsValid()` 非 0）；`dnsSkipName()` 处理 CNAME / 压缩指针 | radio_manager.h |
| c | `radioDnsResolve()` 统一入口：UDP 直查优先（1~3ms），全失败才退回 `hostByName` 用本地 DNS（离线 / 局域网兜底） | radio_manager.h |
| d | `radioHttpOpenOnce()` 与 `radioSession()` 两处解析路径改走 `radioDnsResolve()`；core1 播放任务路径传 `guardGen=myGen`，DNS 等待循环内可切台 / 停止打断，避免卡 5s | radio_manager.h |
| e | `radioGen` / `radioStopReq` 定义前移到 DNS 区之前（消除前向声明与 static 冲突） | radio_manager.h |
| f | 版本号 v1.7.19 → v1.7.20（main.cpp / web_ota.h / preprocess.json 共 4 处） | main.cpp、web_ota.h、preprocess.json |

### 20.4 验证状态

- ✅ 编译：`aily-builder compile` SUCCESS，Flash 1453680 B（72%），DRAM 118184 B（36%）
- ⏳ 实机验证进行中：编译通过后正在烧录 COM3，待补「选台 → 解析出 `123.60.16.94` → 拉流出声」结果

## 二十一、v1.7.21：首帧超时基准错误 + TCP DNS 兜底停用（2026-11-23）

v1.7.20 已修复 DNS 投毒（`setDNS` 公共 DNS + `dns_clear_cache`，实机稳定解析 `123.60.16.94`）、`/radio/tune` 的 WebServer `bad_alloc` abort、MP3 解码器常驻预热，但选台后仍「连不上流 / 没声音」，状态停在 `LINKED` / `NO CODEC`，`info=no audio`。本轮定位为**首帧超时基准错误（致命）**与**TCP DNS 兜底误判（有害）**，均属回归 bug。

### 21.1 决定性证据

| # | 证据 | 结论 |
|---|---|---|
| E1 | `.log/serial-debugger/20261123/verify_v1720_noabort.txt:39-40`：`[NET] connect lhttp.qingting.fm -> 123.60.16.94:80` 紧接 `[RADIO] no first frame in 12s -> NODEC`，且 `beat=1`（拉流主环只转 1 圈） | TCP 刚连上就立刻判「12 秒无首帧」 |
| E2 | 全工程日志检索：`first data got` / `hdr ok` / `primed` / `state=PLAYING` 从未出现（唯一 PLAYING 为 2026-10-23 `.assets` 旧日志的 AAC/HLS 路径） | 回归 bug，直连 MP3 路径从未成功拉到 body |
| E3 | 宿主机 192.168.10.145 同网段对照（2026-11-23）：DNS `lhttp.qingting.fm` → `123.60.16.94`；TCP `123.60.16.94:80` 连接 49~67ms、10 次快速连接 10/10 全成功；`GET /live/267/64k.mp3`（UA=diag）→ `HTTP/1.1 200 OK` / `Content-Type: audio/mpeg` / 真实 MP3 帧，12s 持续拉流 66064 B；UDP 53 → 223.5.5.5(13ms) / 119.29.29.29(1ms) / 192.168.10.1(2ms) 全部 51 字节应答；**TCP 53 → 223.5.5.5 / 119.29.29.29 宿主机同样 3s 超时** | 推翻 v1.7.18「CDN 短时限流」假设；本网络本就不通 TCP 53；网络与源站正常，问题全在设备固件 |
| E4 | code-reviewer 源码级复核（arduino core 3.3.12 / esp-lwip）：`WiFi.hostByName()` 底层 `lwip_getaddrinfo → tcpip_send_msg_wait_sem → dns_gethostbyname` 的 `sys_sem_wait()` **无应用级超时**；`radioDnsResolve` 两轮 `hostByName` + TCP DNS 兜底全程不打 watchdog，累计 >15s → loop 侧软看门狗误判 stuck 并 `radioClose()` 打断会话；且 `radioClose()` 只关 `radioClient`，关不掉 `radioDnsQueryTcp` 持有的裸 lwIP fd | DNS 阶段卡死无法自愈 |

### 21.2 根因（按重要性）

| # | 级别 | 根因 |
|---|---|---|
| A | **致命·确定性** | **首帧超时基准错误**：`radio_manager.h` 旧 1325 行 `millis() - sessStart > 12000`，`sessStart` 是会话起点，含 DNS 解析、TCP connect 及 3/12/30s 阶梯重连退避。任何一次重连后连上时 12s 预算早已耗尽 → 主环第一圈立即判 NODEC 并 `return` 终止会话，流数据根本没机会被读。即 `LINKED` / `NO CODEC` / `no audio` / `beat=1` 的直接原因 |
| B | 有害·已证伪 | **TCP DNS 兜底**：v1.7.20 误判「只有 TCP 53 可用」，但该网络宿主机 TCP 53 都超时，设备 `[DNST]` 从未成功（`connect FAIL errno=119` / `len-hdr fail` / `short resp`）。每次白耗 ~6s，放大 15s 卡死，且看门狗无法解除其裸 socket 阻塞 |
| C | 有害 | DNS 阶段全程不打 watchdog；`radioWdtFeedMs` / `RADIO_WDT_FEED` 宏定义在 `radioDnsResolve` 之后，无法在 DNS 里喂狗 |
| D | 有害 | `tcp fail` 时 `dnsCacheDrop()` 导致每轮重连重新做无界 `hostByName`，但该域名只有 1 个 A 记录，重解析换不出新 IP，只有代价无收益 |

### 21.3 v1.7.21 修复（sketch/src/radio_manager.h）

| # | 处理 |
|---|---|
| 1 | 新增 `streamStart = millis()`（响应头读完、进入拉流主环时），首帧超时改 `millis() - streamStart > 12000`；每次重连进入该块都会重置，每趟连接有独立 12s 预算。超时由 `return` 改 `break` 走重连自愈，不再永久停在 NODEC；超时日志打印已收字节数 `radioBytes` |
| 2 | `radioDnsResolve`：停用 `radioDnsQueryTcp` 调用，只保留 `hostByName` → 无效清缓存重试一次 → 失败即返回；两轮之间加 8s 有界守卫（第一轮过慢则跳过第二轮，避免叠加 >20s）；每个阻塞调用前后 `RADIO_WDT_FEED()`；guard 增加 `radioStuckReq` 检查；打印 DNS 耗时 |
| 3 | 软看门狗 `radioWdtFeedMs` / `radioStuckReq` / `RADIO_WDT_FEED` 宏前移到 774 行（DNS 区之前），删除 1038 行处重复定义 |
| 4 | `tcp fail` 不再 `dnsCacheDrop()`，改为打印 `ip` / `heap` / 当前 MTU 便于定位；保留缓存让退避后直接重试 connect |
| 5 | `radioDnsQueryTcp` + `dnsSkipName` 用 `#if 0  // RADIO_TCP_DNS_FALLBACK` 封存备查，不参与编译、不占固件空间；784 行处旧注释同步更正为「v1.7.21 实测推翻」 |
| 6 | 版本号：`main.cpp` FW_VERSION、`web_ota.h` CLOCK_FWVER、`preprocess.json` 4 处编译宏，统一 v1.7.20 → v1.7.21 |

### 21.4 验证

- ⏳ **待实机验证**：编译 / 烧录 / COM3 抓日志 / 选台出声（结论由 team-lead 后补）

### 21.5 未决

- 设备间歇 `tcp fail` 的 `errno` / `SO_ERROR` 仍需实机打印确认（宿主机同网段 10/10 成功，属设备侧）。
- 手机热点 AP 客户端隔离导致设备 192.168.10.15 从宿主机 ping 不通、Web API 超时，选台只能靠设备触摸或串口触发。
- MTU workaround 默认 1280（MSS 1240）对当前网络是否仍必要未定论。

---

## 二十二、v1.7.22：ERROR 自愈 + 串口测试通道 + TCP 收流故障深度定位（2026-11-24）

设备换到新网络（`192.168.10.12`，AP 客户端隔离、宿主机 ping/HTTP 不通），串口（COM3 / CH340）仍双向可用。机械板仍是 BG8TGT 经典 ESP32-WROOM-32E（非当前 S3 工作区工程），按硬件实况继续修。症状从 v1.7.21 的 `dns fail` 变为 `state=CONNECTING info=stalled beat=6001`：TCP 连上、HTTP 头 200 OK，但 body 零字节 → 6s 断流 → 阶梯重连 → 停 ERROR 不恢复。

### 22.1 已确认修复（本轮落地，实机验证有效）

| # | 修复 | 证据 |
|---|---|---|
| 1 | **ERROR 自动恢复看护**：`radio_manager.h` 新增 `radioErrorSinceMs` / `radioAutoRecoverCnt`，`radioLoop()` 中 ERROR 且 worker 空闲停留 >12s 自动 `radioTune(radioIndex)` 重连（上限 5 次，成功播放清零）。从 S3 工程 `web_radio.h` 的 `kError→kIdle` 看护移植 | 实机日志出现 `[RADIO] auto-recover #1/5 -> retune idx=0`，确认自愈触发 |
| 2 | **串口测试命令通道**：`main.cpp` 新增 `radioSerialCmd()`，非阻塞解析 `t/tN/s/n/p/st/raw/rawsock/memp/rawhome`。HTTP 被 AP 隔离时仍能通过 COM3 触发选台并抓全链路日志 | `h`/`st`/`t0` 回显验证通过 |
| 3 | **移除开机 TCP 自检 `radioNetSelfTest()`**：该诊断每次开机做两次 TCP connect/stop（MTU 1280/1500），PCB 进 TIME_WAIT 占用 DMA-capable pbuf，把 DMA 区 largest 连续块从 ~7412 压到 196B。删除后 largest 恢复到 1972B | 实机 `[HEAP]` 统计前后对比 |
| 4 | **版本号**统一 v1.7.21 → v1.7.22（main.cpp / web_ota.h / preprocess.json 4 处） | 编译宏日志确认 |

### 22.2 TCP 收流故障的决定性诊断链（尚未根治，根因已收敛）

| # | 实验 | 结果 | 结论 |
|---|---|---|---|
| E1 | `t0` 选台抓全链路 | `[NET] hdr ok [HTTP/1.1 200 OK] metaInt=0` 后 `first data got` 从未出现，beat 每秒 +1000 空转，6s → `stalled` | body 读不到，非 DNS/TCP connect 层面 |
| E2 | 宿主机（192.168.10.145）同刻 raw socket GET | connect 49ms、`HTTP/1.1 200 OK` + `icy-metadata:1`/`Server: elb`、**无 Content-Length**、recv 8460B body/0.89s | 网络与 CDN 源正常；设备独有故障 |
| E3 | `raw`/`raw3`/`raw1500`/`raw576` 在 loop 任务用 WiFiClient 做同样 GET | connect 时好时坏；成功时 `WiFiClient::write(req)` 返回 **0/96**（请求发不出）、recv=0；MTU 1280/1500/576 全一样 | 排除 MTU；指向 Arduino `WiFiClient` 封装层 |
| E4 | `rawsock` 在 loop 任务用 **lwIP 原生 socket** 做同样 GET | `connect=0(51ms) write=96/96 recv=268 "HTTP/1.1 200 OK"` **稳定成功** | 铁证：lwIP TCP 栈正常，故障在 WiFiClient C++ 封装 |
| E5 | `memp` heap 统计 | `total=243808 free=~34000`，`largest INTERNAL=30708`（内部 RAM 充足），但 `largest 8BIT/DMA=196~1972`（DMA-capable 区几乎耗尽），socket 只能开 1 个 | 无 PSRAM 板 DMA 区紧张；lwIP netconn/pbuf 分配受限 |
| E6 | 尝试用 `LwipTcpClient`（自实现 lwIP socket 适配 Client 接口）替换 radioClient | loop 任务成功；但 **radioWorker 任务里** `lwip_socket()` 波动返回 -1（errno=128），或 connect 成功后 header 循环 `available()`/`connected()` 语义异常 → 15s 软看门狗 → `bad status []` | 核心矛盾转移到「worker 任务上下文的 socket 收发异常」 |
| E7 | worker 绑核 0 / 优先级 1 / connected() 恒真 / available() 改 MSG_PEEK 等多组实验 | 均未能稳定收流 | 未根治，已回退 LwipTcpClient |

### 22.3 结论与未决

- **DNS（v1.7.21 core0 预解析）、ERROR 自愈、WebServer abort、MP3 解码器常驻均已修复并验证。**
- **剩余唯一故障点**：选台后 worker 任务里 TCP 连上但读不到 body（`bad status []` / `stalled`）。已逐层排除 DNS、MTU、CDN、decoder、ICY 解析、堆总量；收敛到 **Arduino WiFiClient / lwIP socket 在特定任务上下文下的收发异常 + 无 PSRAM 板 DMA 区紧张**。
- **强环境相关因素**：新网络 AP 客户端隔离，宿主机 ping/HTTP 全不通，无法远程读诊断环；设备 UDP（DNS/NTP）通、TCP 下行不稳。建议换一个非隔离网络（手机热点关闭 AP 隔离 / 直连路由器）复测，以区分「环境问题」与「固件 socket 问题」。
- **v1.7.22 交付状态**：编译/烧录成功，设备稳定运行、串口通道可用、ERROR 自愈生效；收音机出声在此隔离网络下仍未验证成功。
- 现场可用串口命令 `raw`/`rawsock`/`memp` 现场复测 TCP 收流状态（见 `main.cpp` `radioSerialCmd()`）。

---

## 廿三、v1.7.26：收流故障根因最终收敛 + SO_LINGER 空操作修复（2026-11-25）

### 23.1 决定性证据（推翻"出口 DPI 限速"误判）

本轮双路只读复核 + 实机日志交叉验证，得出与 v1.7.16 章节**相反**的最终结论：

| 证据 | 数据 | 说明 |
|---|---|---|
| 设备 → 本机 PC `192.168.10.13:8100` | `connect=1 cost=7ms`、`recv=399`（HTTP 200 + 8400B body 完整） | **设备 TCP 收流栈完全正常**，lwIP 配置/MSS/PCB 均无问题 |
| 宿主机 → 蜻蜓 IP `123.60.16.94:80`，设备完全相同的 96B 请求 | `0.086s` 返回 268B `200 OK` | 请求字节格式、源 URL、CDN 均正常 |
| 设备 → 蜻蜓同 IP | `connect` 成功（372ms/3876ms）、`write=96/96`、`recv=0` | 仅"连蜻蜓"这一特定连接读不到回包 |
| v1.7.19 证据（docs/FIXES.md:694） | 宿主机同网连续 6 次全部 200，12s 144KB | 明确推翻 v1.7.16「出口 DPI 限速」结论 |

**口径更正**：v1.7.16 的"出口光猫/运营商 DPI 对 80 端口限速"结论**不成立**（若整条出口被限，宿主机 86ms 拿 200 不可能）。真实故障是**服务端/中间链路按连接指纹对特定 TCP 连接静默**（回 200 头后不发正文），或设备与 CDN 间特定会话被黑洞；设备 TCP 栈与固件收流逻辑已证明无缺陷。

### 23.2 确定性 bug 修复：SO_LINGER 空操作

- **发现**：`.build/sdkconfig:2087` 为 `# CONFIG_LWIP_SO_LINGER is not set`，lwIP 未编译 SO_LINGER；但 v1.7.25 在 `radioTcpAbortiveClose()` 与 `rawsock` 两处调用 `lwip_setsockopt(SO_LINGER)` 且忽略返回值（恒 -1/ENOPROTOOPT）——v1.7.25 声称的"RST 关闭免 TIME_WAIT、防 PCB 池耗尽"是**空操作**。
- **修复**：保留调用但检查返回值并打日志；改用已编译生效的 `SO_REUSEADDR`（`sdkconfig:2088 CONFIG_LWIP_SO_REUSE=y`），配合现有 3/12/30/60/120s 阶梯退避（>60s TIME_WAIT）确保 PCB 可复用。文件：`radio_manager.h` `radioTcpAbortiveClose()`、`main.cpp` `rawsock` 分支。
- **新增诊断**：`sockto <ip> <port>` 参数化原生 lwIP socket 测试（原 `rawsock` 硬编码蜻蜓 IP，测不出设备真实收流能力）。

### 23.3 下一步（需设备在线）

设备本轮全程离线（COM3 端口在、esptool/ping/串口均无应答），无法实机验收。恢复供电后：
1. 烧录 v1.7.26（双击 `flash_v1726.bat`）
2. 运行 `python .log/serial-debugger/20261123/auto_verify_stream.py --no-flash`，一键完成 `rawto`/`sockto` 本机对照 + 外网 CDN 对照 + `t0` 选台
3. 判定：本机收得到+外网收不到 → 锁定 CDN/出口对该连接静默，换网络（手机热点）或联系 CDN；两者都收不到 → 回到设备侧排查

## 廿四、v1.7.31：系统性优化（UI 重绘 / 内存碎片根因 / 无用代码）（2026-11-25）

### 24.1 worker socket 实验的最终结论（v1.7.27 → v1.7.30 归档）

| 版本 | 改动 | 实机结果 | 结论 |
|---|---|---|---|
| v1.7.27 | `WiFiClient` → `LwipTcpClient`（原生 lwIP socket）绕过 `FIONREAD` 恒 0 | connect 55ms 成功，但 `available()=0` | 读路径仍卡在 WiFiClient 的 `NetworkClientRxBuffer` |
| v1.7.28 | `available()/read()` 改阻塞 `lwip_recv` | 头部能读到，但偶发长阻塞 | `MSG_DONTWAIT` 在 worker 里恒 EAGAIN，已排除 |
| v1.7.29 | 去 `available()` 门槛 + `setTimeout(300)` | DBG 铁证：worker 里 `lwip_write` 卡 16s | 触发软看门狗，非 DNS 问题 |
| v1.7.30 | 加 `SO_SNDTIMEO=1s` + `select()` 等可写 | select 报可写，但 `lwip_write` 返回 `EAGAIN(11)` | **误判**：lwIP 的 `SO_SNDTIMEO` 走 netconn `write_timeout`，超时即 `ERR_TIMEOUT→EAGAIN`，把瞬时 pbuf 分配失败当成永久失败 |

**决定性对照**：loop 任务的 `rawsock` 诊断（不设 `SO_SNDTIMEO`、不 select）`write=96/96` 一次成功并收到 `HTTP/1.1 200 OK`；同一 socket 选项组合在 worker 里失败。差异不在"任务上下文"，而在 worker 会话是**反复重连之后**发起的，此时 8-bit 内存池已碎片化。

### 24.2 内存碎片根因（本轮核心发现）

实机 `memp` 数据：开机 `largest8=5876B`，反复连接后 `largest8=76~884B`，空闲 60s 不恢复。每次 TCP 连接需要 1436B RxBuffer + 多个 pbuf；碎片化后 `lwip_socket` 报 `errno=105`，`lwip_write` 报 `EAGAIN`。

据此做了四项根治性释放（非绕过）：

1. **AAC ring 32KB 静态块 → 按需分配**：默认台表全是 MP3，`decAacRing` 的 32KB `.bss` 长期白占。改为 `decStartAac()` 时 `heap_caps_malloc(32768)`，`decStopAll()` 时立即归还；分配失败优雅降级为 ERROR，不影响 MP3 主路径。`radio_decoder.h`
2. **删除 TLS 34KB 常驻预留死代码**：全工程搜索确认 `radioTlsReserveMake()` **从未被调用**，而 TLS 路径总是先 `free`（空操作）再卸表。这块 34KB 连续内存白白常驻。TLS 继续沿用 `radioTableRelease()` 卸表腾块路径。`radio_manager.h`
3. **播放任务栈 16384 → 8192**：实机 `hwm=12232/16384`（最多只用 4152B），减半仍留 4KB 余量，省 8KB heap。`radio_manager.h`
4. **DAC ring 8192 → 4096**：实机播放中 `BUF=100%`，8KB 多占 4KB 连续 DRAM 无收益；4KB≈186ms 仍足够吸收抖动。`radio_manager.h`

合计释放约 **70KB** 连续 DRAM，直接针对 pbuf/RxBuffer 分配失败的根因。

### 24.3 socket 侧修复

- 移除 `SO_SNDTIMEO`（lwIP 映射缺陷，见 24.1），回到 `rawsock` 已验证的选项组合。
- `write()` 对 `EAGAIN`/`ENOMEM` 做有界重试（5 次 × 20ms），承认 pbuf 分配的瞬时性；不再一次失败就放弃，也不无界阻塞。

### 24.4 UI 美观与性能（P0 重绘缺陷）

- `radio_view.h` 原 `pInfo` 只保存单一来源，却同时与 `radioTitle`、`radioHlsInfo` 比较，条件**恒真** → STREAM 面板每 120ms 全量重绘（SPI + String 临时对象）。改为定长 char 快照 + `strcmp`，并用独立的 `pStreamState`（原代码复用已被 NOW 区赋值的 `pState`，状态比较实际失效）。
- BUF 条 / B/s / 音量条拆成三个独立小区域，各自按需刷新；原先 `radioBufPct`、`radioBps`、`radioVolume` 变化时不重绘（漏刷新）。
- 错误态 chip 与信息行改红色；列表台名增加右边界检查，防止半个字压住类型徽标。

### 24.5 其他资源优化

- `radioPcmService()` 加 100ms 轮询节流，减少空转时的 lwIP 状态查询。
- 清理无引用 include / 宏 / 只写不读变量 / 死函数 / `#if 0` 历史块，详见下方清理报告。

### 24.6 实机验收结果（v1.7.31/v1.7.32）

- v1.7.31 烧录后 **首次完整播通**：`t0` 选台拿 HTTP 200，MP3 首帧解码成功，`state=PLAYING`、44100Hz 立体声、码率 125kbps。移除 `SO_SNDTIMEO` + 有界重试解决了 worker `write` EAGAIN。
- 但出现 `underrun` 暴涨（10s 内 43 万次）→ 音频卡顿如慢放。根因：v1.7.31 误把「输入解码环 BUF=100%」当成输出 DAC 环，把 `DAC_RING` 从 8192 减到 4096（93ms）。已撤销。
- v1.7.32 把输出环加到 32KB（743ms），underrun 从 43 万降到 8.9 万（改善 80%），但仍随网络断流卡顿。

---

## 廿五、v1.7.34 — 沙哑卡顿根因：断流时停止解码

### 25.1 现象

用户：「频率切换第一句声音正常，往后就是沙哑卡顿，反复这样子」。

### 25.2 实机证据（diag_sandy.py，设备实跑 v1.7.31 内容）

```text
[DEC] rate=44100 ch=2          ← 采样率稳定，不是解码配置错
[DEC] MP3 first frame -> PLAYING
... kbps=124 underrun=10        ← 首句：预缓冲足够，正常
... kbps=122 underrun=10884     ← 断流开始
... kbps=0   underrun=55104     ← kbps=0 与 underrun 暴涨严格同步
... kbps=0   underrun=132785
```

结论：**underrun 严格跟随 `kbps=0`（网络断流）**，采样率恒为 44100。沙哑是 DAC 空转把采样拉长，不是解码错。

### 25.3 根因

播放主循环 `radio_manager.h` 中，`decFeed()` 被关在 `if (got > 0)` 块内：
**网络一旦断流（`read()` 返回 ≤0），即使输入环 `decMp3Ring` 里还有十几 KB 存粮也不解码**，DAC 输出环很快耗尽 → ISR 每 tick 空转（`audioUnderruns++`）→ 保持上一电压值 → 音频被拉长成沙哑慢放。「第一句正常」因为预缓冲（20KB≈2.5s）足够；「之后沙哑」因为断流后不再补解码。

### 25.4 修复

1. **解码独立于网络读取**：把 `decFeed()` 移出 `if (got > 0)`，每趟循环都调用（`if (primed && !isPcm)`）。断流期间靠输入环存粮持续解码喂 DAC。
2. **解码改按需填充**：v1.7.33 的「环满等 8 tick 后强制解」会在突发时解出 >8ms 的 PCM，超出部分被 `dacPushSample` 满则丢弃 → 波形断口沙哑。改为输出环水位 ≥60% 即停（留 40%≈13KB 余量容纳低码率单批峰值 PCM），剩余 MP3 留在输入环当主 jitter buffer。

待实机验收：烧录 v1.7.34 后重跑 `diag_sandy.py`，期望断流期 underrun 不再暴涨、沙哑消失。

### 25.5 v1.7.35 — 界面/触摸/整屏刷新卡顿：worker 与 UI 同核抢占

**现象**：用户「界面严重卡顿，声音卡顿，触摸屏灵敏度非常差，刷新整屏幕刷新卡顿严重」。

**根因**：`radioWorker` 绑定 **core1 优先级 6**，而 Arduino `loop()`（UI 刷新 + 触摸采样）也在 **core1 优先级 1**。worker 解码时持续抢占 loop，导致：
- 触摸采样间隔从 8ms 被拉长到几十上百 ms → 灵敏度极差；
- TFT 整屏刷新（320×240×16bpp ≈ 153KB @80MHz ≈ 15ms）被打断 → 刷新卡顿；
- DAC 44.1kHz ISR 也在 core1，每 22.7µs 打断一次 UI。

**修复**：
1. `RADIO_PLAY_CORE` 由 1 改为 **0**。ESP32 双核标准分工：core0 跑 WiFi/lwIP/音频 worker，core1 只跑应用与 UI。worker 优先级 6 低于 WiFi/lwIP（18~23），不抢网络；core1 独占 UI。
2. loop 内串口全量日志从每秒一次降为**每 5 秒一次**，减少 115200 波特率下每秒数十 ms 的阻塞与临时 String 抖动。

**实机验收（已通过）**：
```text
[RADIO] worker ready core=0 prio=6      ← 迁移生效
underrun=11 → 4290 → 4290（30s 不再增长）  ← 仅一次 97ms 网络抖动
st 响应延迟稳定 166~171ms               ← loop 不再被阻塞
beat 稳定增长至 307
```
对比 v1.7.31：underrun 10→10884→55104→160677 持续暴涨。**音频空转与 UI 抢占均已解决。**

### 25.6 v1.7.36 — 切台卡顿 / 无法拉流 / 系统重启：radioStop 同步阻塞 + 跨核并发

**现象**：用户「切换容易卡顿无法拉流播放，导致系统重启」。

**三个叠加根因**（全在 `radioStop()`）：

1. **卡顿**：`while (radioPlayRun && millis()-t0 < 4500) delay(2);` —— 在 loop(core1) 里死等 worker 收尾**最长 4.5 秒**，期间 UI 刷新/触摸采样全部冻结。
2. **重启（panic）**：超时后仍**无条件** `decStopAll()`，而 worker 可能仍在解码 → 两个核并发访问同一解码器/环形缓冲 → 状态撕裂 → Guru Meditation 复位。
3. **重启（brownout）**：`radioAudioEnd()` 关功放 + 新台首帧 `radioAudioBegin()` 再开功放 → 切台瞬间电流冲击，USB 供电偏弱时欠压复位。

**修复**：
1. `radioStop()` 改为**纯信号、立即返回**：只做 `radioGen++ / radioWant=-1 / radioStopReq=true / 通知 worker`，不再阻塞 loop、不再跨核触碰解码器或 DAC。
2. 会话收尾全部移到 **worker 自身上下文**：`radioSession()` 返回后由 worker 执行 `decStopAll()`；`radioWant<0`（停止/自然结束）则下一轮 idle 调 `radioAudioEnd()` 关 DAC，`radioWant>=0`（切台）则保持 DAC 运行并清残留 PCM（`dacHead=dacTail=0`），新台无缝接管、无电流冲击。
3. `radioStop()` 补 `if (hlsPhase != HLS_IDLE) hlsReset();`——HLS 状态机跑在 loop，切离 HLS 台必须重置，否则 `hlsStep()` 会与 worker 抢网络/解码器。

**结果**：切台时 loop 零阻塞（UI/触摸不冻结）、无跨核并发（不 panic）、功放不反复开关（不 brownout）。待实机烧录 v1.7.36 验证连切多台稳定性。

### 25.7 v1.7.37 — DAC 门控静音 + 输出环预缓冲 + 码率平滑（实机全部通过）

v1.7.36 实机连切验证暴露三个残余问题，本次一并解决。

#### ① 无数据时 DAC 保持旧电平 → 「慢放/沙哑」的直接听感来源

旧 ISR：
```cpp
if (t == dacHead) { audioUnderruns++; return; }   // 什么都不写 → GPIO 保持上次电压
```
DAC（GPIO26 8bit）在无新样本时会**持续输出上一次的采样值**，等于把波形拉成一条直流直线。听感就是"音调被拖长、慢放、沙哑"。

修复：无数据一律输出中点 `dacWrite(pin, 128)`（真静音），并且只有本会话确实在供数据（`dacActive`）时才累加 underrun，避免切台连接期（DNS+connect 1~2s）虚增几万次计数掩盖真掉帧。

#### ② 开播即空转 → 必须给输出环做预缓冲（jitter buffer prime）

旧逻辑"首个样本到达就让 ISR 消费"，此时 32KB 环里只有约 26ms 数据，网络稍有抖动立刻 underrun。实机 `t0` 台实测 76803 次空转（≈1.74s）。

修复：加 `DAC_PRIME 8192`（≈186ms @44.1kHz）。`dacActive` 不再由首个样本置真，而是等 `(dacHead - dacTail) >= DAC_PRIME` 才放行。ISR 在此之前只输出中点、不消费，环只进不出，很快就达标。

#### ③ 码率 0/200 乱跳 → EMA 平滑 + 3 秒保持

`radioBps` 每秒直接覆盖。TCP 是突发式的，某秒没收到数据不代表断流，但 UI 上 kbps 在 0 与 200 之间乱跳，看起来像"连不上流"。

修复：EMA(α=1/3) + 最多保持 3 秒。瞬时 0 时沿用上次值，连续 3 秒无数据才归零（那时才是真断流）。

**实机验收（v1.7.37，全部通过）**：
```text
[BOOT] fw=v1.7.37
[RADIO] worker ready core=0 prio=6
[NET] warmup DNS lhttp.qingting.fm -> 123.60.16.94 cost=1247ms

连切 5 次（t0/t1/t2/t0/t3）：
  重启次数 = 0
  5/5 STATE=PLAYING
  underrun 全部 0，Δ=0（零增长）
  st 响应 263~669ms

t0 完整播放链路：
  [NET] hdr ok status=[HTTP/1.1 200 OK]
  [RADIO] primed 15348 B in 632ms
  [DEC] rate=44100 ch=2 → MP3 first frame -> PLAYING
  kbps 54 → 144 → 136，underrun 全程 0
```

**电台可用率抽查（t0~t9）**：6 台稳定播放（kbps 27~100、underrun 0）；4 台曾在单次采样中显示 `kbps=0`，深入抓日志确认**均在正常收流**（`first data got=1024` 持续、状态 PLAYING），是码率瞬时突发的采样假象，已由 ③ 的平滑消除。仅 `t4 北京音乐广播` 出现一次 16120 次 underrun（≈366ms），属于真实网络断流超过输出环 743ms 覆盖能力，由重连机制兜底。

---

## 廿六、v1.7.38 ~ v1.7.40：播放链路微调 + 全站换肤 + 文档同步（2026-11-25 ~ 11-26）

> 本节为文档补记：v1.7.38 / v1.7.39 当时未写入本文件，内容取自源码注释、`.log/compile_v17xx*.txt` 与 `.build/` 产物时间戳；
> v1.7.40 细节以 [RELEASE_v1.7.40.md](RELEASE_v1.7.40.md) 为准。

### 26.1 v1.7.38 — 拉流节拍与解码填充阈值（依据 radio_manager.h / radio_decoder.h / main.cpp 注释）

| # | 改动 | 说明 |
|---|---|---|
| 1 | `radioClient.setTimeout(60)`（原 300ms） | read 阻塞期间输出环只出不进（44.1kHz 下 300ms 消耗 ≈13KB），网络空窗会打穿缓冲 → 偶发 130~310ms 空转；60ms 后水位稳定在 70% |
| 2 | 无数据判定 100×60ms ≈ 6s | 原 20×300ms 等价时长不变，循环更密 |
| 3 | `decFeed()` 输出环水位 ≥70% 即停（原 60%） | ≈520ms 存量，留 30% 余量容纳单批解码峰值 PCM |
| 4 | `[RADIO]` 串口行新增 `dacact`（DAC 是否已放行）/ `used`（输出环实时水位，32768 满） | 用于区分「环不够深」与「网络真断流」 |

构建：`.log/compile_v1738.txt` SUCCESS。

### 26.2 v1.7.39 — 仅存快照

- `.log/compile_v1739.txt` EXIT=127（未完成）；`compile_v1739b.txt` SUCCESS：Flash 1,463,248 B（72%），RAM 112,112 B（34%）。
- 源码快照保留在 `sketch/src/.bak_v1739/`（11 个文件，2026-11-25 23:51）。未找到本版本的独立变更说明，不做推断。
- 该目录位于 `sketch/src/` 下；v1.7.40 在它存在的情况下构建链接成功，说明未被卷入编译。仍建议移出 `src/` 归档，避免日后构建器行为变化。

### 26.3 v1.7.40 — 全站「SKY GRADIENT」换肤 + 电台分组 + 字模补齐

详见 [RELEASE_v1.7.40.md](RELEASE_v1.7.40.md)。要点：

| 项 | 内容 |
|---|---|
| 配色 | 单一天空蓝阶（`C_SKY_WH/LT/MD/DK/XD` + `C_AQUA`），页面只靠明度区分；`C_WARN` / `C_RED` 仅异常态。`ui_widgets.h` 色板 + `ui_bgAt()` / `ui_bgClear()` 按背景渐变实际色清屏，消除补丁色块 |
| 中文字模 | `cjk_font.h` 原 115 字 SimHei + 99 字 Unifont 位图不变；补 46 字（SimSun 16px）→ `CJK_COUNT` 260；99 字 hex 运行时解析改预编译位图，省 3168 B RAM |
| 电台 | 130 台自动归组（中央级 2 / 云南 8 / 省台 66 / 地方 53 / 网络 1），`radioGroupOfName()` + `radioSortByGroup()` 稳定排序，列表左缘 2px 分组色带 + 组名标签 |
| 构建 | `.build/main.bin` 1,463,840 B（72%），静态 RAM 108,936 B（33%）；COM3 @921600 四分区烧录，哈希校验通过 |
| 实机 | 启动正常、WiFi 已连、130 台加载、连播 4 台均 PLAYING、`underrun=0`、`panic=0 abort=0`（RELEASE 记录） |

### 26.4 文档同步时发现的不一致（未改动源码）

| # | 位置 | 现状 | 建议 |
|---|---|---|---|
| 1 | `sketch/src/web_ota.h:25` `CLOCK_FWVER` | `"v1.7.39"`，而 `main.cpp:49` `FW_VERSION` 已是 `"v1.7.40"` → 状态页 / `/api/status` 显示旧版本号 | 改为 v1.7.40 并重编译 |
| 2 | `sketch/target-compile.json` | 仍带 `-DFW_VERSION="v1.7.18"`（生成文件）；`main.cpp` 内的 `#define` 在其后生效，实机开机行已显示 v1.7.40 | 生成物勿手改，下次构建刷新 |
| 3 | `flash_v*.bat` | 最新为 `flash_v1731.bat`，无 v1.7.40 脚本 | 复制改说明即可（COM3 / dio / 921600 / 四分区） |


