# 07 · 构建、烧录、救砖

工程在这台机器上跑通了，换台电脑最容易卡在环境和驱动上。这份文档记录实测可用的完整流程。

---

## 1. 两条构建路径，选一条

| 路径 | 适用 | 特点 |
|---|---|---|
| **A. Arduino CLI / Aily Builder** | 单文件工程、快速迭代 | 上手快；库管理简单；无 sdkconfig 精细控制 |
| **B. ESP-IDF v5.4** | 需要 PSRAM/分区/加密/低功耗精细配置 | 功能全；构建慢；CMake 结构 |

本工程走 A 路径（Aily Builder 封装 Arduino CLI），代码本身**不依赖 Arduino 专有 API**
（用了 `lwip_socket`、`freertos`、`esp_heap_caps`），迁到 IDF 只是把 `.h` 改成 `.c/.cpp` + CMakeLists。

---

## 2. 路径 A：Arduino CLI / Aily Builder

### 2.1 编译

```bash
aily-builder.cmd compile "<绝对路径>/sketch/src/main.cpp" \
  --board esp32:esp32:esp32 \
  --build-path "<工程>/.build" \
  --preprocess-result "<工程>/sketch/preprocess.json"
```

产物：`.build/main.bin`、`main.bootloader.bin`、`main.partitions.bin`、`boot_app0.bin`

### 2.2 烧录（4 段，缺一不可）

```bash
esptool.exe --port COM3 --baud 921600 \
  --before default_reset --after hard_reset \
  write_flash -z --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x1000  .build/main.bootloader.bin \
  0x8000  .build/main.partitions.bin \
  0xe000  .build/boot_app0.bin \
  0x10000 .build/main.bin
```

偏移量对应默认分区表（4MB，`default` 方案）：
```
0x1000   bootloader
0x8000   partition table
0xe000   boot_app0（OTA 选择信息）
0x10000  app
```

> **换分区方案后必须重新完整烧录**（含 0x8000 分区表）。OTA 只能改 app 区，改不了分区表。

### 2.3 构建系统的五个坑

1. **`build_opt.h` 不能写注释**。它会被逐行拼到编译命令里，`//` 之后的内容会被当作参数。
   只允许 `-DXXX=1` 这种行。
2. **核心库必须在主 `.cpp` 里 `#include`**。依赖扫描不追踪二级 `.h` 里的库包含，
   否则报 `Preferences.h: No such file or directory`。
3. **单编译单元**（single translation unit）：只有 `main.cpp` 参与编译，其余 `.h` 只被包含一次。
   好处是 `static` 函数可以跨文件互相调用、无链接顺序问题；
   代价是任一文件改动都全量重编，且**所有 `static` 变量真正只有一份**（这正是本工程想要的）。
4. **板级配置用同名遮蔽**：`sketch/src/User_Setups/Setup_xxx.h` 会遮蔽库内同名文件。
   改完**必须清 `.build`**，否则缓存的 `.o` 让改动看起来没生效。
5. **包含顺序**：`Arduino.h` → 网络库 → TFT_eSPI → 本地 `.h`。顺序错了偶发宏冲突。

### 2.4 编译卡住不动

```
卡在 49% / prebuild 41 分钟
```

ninja 锁。处理：

```bash
powershell -c "Stop-Process -Name ninja -Force -ErrorAction SilentlyContinue"
rm -f .build/.ninja_log.lock .build/.ninja_deps.lock
```

再重编。如果反复出现，检查是否有另一个终端/IDE 正在对同一 `.build` 目录编译。

---

## 3. 路径 B：ESP-IDF v5.4

### 3.1 工程骨架

```
radio/
├── CMakeLists.txt
├── sdkconfig.defaults
├── partitions.csv
└── main/
    ├── CMakeLists.txt
    ├── main.c
    ├── radio_manager.c
    └── radio_decoder.c
```

顶层 `CMakeLists.txt`：
```cmake
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_radio)
```

`main/CMakeLists.txt`：
```cmake
idf_component_register(SRCS "main.c" "radio_manager.c" "radio_decoder.c"
                       INCLUDE_DIRS "." REQUIRES esp_wifi nvs_flash driver esp_timer)
```

### 3.2 `sdkconfig.defaults`（S3 N16R8 基线）

```
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y
CONFIG_FREERTOS_HZ=1000
CONFIG_FREERTOS_UNICORE=n
CONFIG_MAIN_TASK_STACK_SIZE=8192
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"
```

### 3.3 自定义分区表（16MB，双 OTA）

```csv
# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x9000,   0x6000,
otadata,  data, ota,     0xf000,   0x2000,
phy_init, data, phy,     0x11000,  0x1000,
ota_0,    app,  ota_0,   0x20000,  0x300000,
ota_1,    app,  ota_1,   0x320000, 0x300000,
storage,  data, spiffs,  0x620000, 0x9E0000,
```

### 3.4 IDF 里的 DAC 与定时器

不要用 legacy 接口（`i2c_param_config`、`timer_group_*`、`esp_adc_cal_characterize` 等）。

```c
/* 8bit DAC：IDF 里同样要注意"无数据写中点" */
dac_oneshot_handle_t h;
dac_oneshot_config_t cfg = { .chan_id = DAC_CHAN_0 };
dac_oneshot_new_channel(&cfg, &h);
dac_oneshot_output_voltage(h, 128);          /* 中点静音 */

/* GPTimer 做音频节拍（5MHz 基准，误差最小） */
gptimer_config_t tcfg = { .clk_src = GPTIMER_CLK_SRC_DEFAULT,
                          .direction = GPTIMER_COUNT_UP,
                          .resolution_hz = 5000000 };
gptimer_new_timer(&tcfg, &tmr);
gptimer_alarm_config_t acfg = { .alarm_count = 5000000 / rate,
                                .flags.auto_reload_on_alarm = true };
gptimer_set_alarm_action(tmr, &acfg);
gptimer_start(tmr);
```

### 3.5 编译烧录

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p COM3 -b 921600 flash monitor
```

---

## 4. 串口救砖与调试

### 4.1 CH340 消失（设备管理器 Code 10）

```powershell
# 查实例 ID
Get-PnpDevice -Class Ports | Where-Object {$_.FriendlyName -like "*CH340*"} | Select InstanceId
# 重置
Disable-PnpDevice -InstanceId "USB\VID_1A86&PID_7523\5&1A2B3C4D&0&1" -Confirm:$false
Enable-PnpDevice  -InstanceId "USB\VID_1A86&PID_7523\5&1A2B3C4D&0&1" -Confirm:$false
```

### 4.2 串口被占用（`PermissionError(13, 'Access is denied')`）

上一个 Python 脚本/串口监视器没释放。杀掉进程，或 `sleep 2` 后重试。

### 4.3 自动复位并抓日志（Python，最可靠）

```python
import serial, time
ser = serial.Serial('COM3', 115200, timeout=0.2)
time.sleep(0.3)
ser.setDTR(False)          # DTR 保持低！DTR 高会拉低 IO0 进下载模式
ser.setRTS(True); time.sleep(0.12); ser.setRTS(False)   # RTS 脉冲 = 复位
t0 = time.time(); buf = b''
while time.time() - t0 < 20:
    d = ser.read(4096)
    if d: buf += d
ser.close()
txt = buf.decode('utf-8', 'replace')
print('panic:', txt.count('Guru Meditation'), '| 重启:', txt.count('rst:0x'))
```

### 4.4 串口命令测试通道（强烈建议加）

不用按屏幕，直接用串口驱动状态机，便于自动化测试：

| 命令 | 作用 |
|---|---|
| `st` | 打印当前状态（`state= kbps= used= underrun=`） |
| `t0` / `t12` | 切到第 N 个电台 |
| `t+` / `t-` | 上/下一个电台 |
| `v+` / `v-` | 音量 |
| `stop` | 停止 |

有了它，"连切 5 台是否重启"这种测试就能脚本化跑，比手点屏幕可靠得多。

---

## 5. 常见编译错误对照表

| 报错 | 原因 | 解决 |
|---|---|---|
| `xxx.h: No such file or directory` | 库未安装，或核心库未在主 cpp 直接 include | 装库 / 在 `main.cpp` 顶部加 include |
| `undefined reference to 'xxx'` | 单编译单元里 `static` 函数在使用点之后才定义 | 前向声明（本工程 `static void radioAudioEnd();` 就是干这个的） |
| `error: 'dns_clear_cache' was not declared` | 缺 `#include "lwip/dns.h"` | 加 include |
| `multiple definition of 'xxx'` | 某个 `.h` 被多个 `.cpp` 包含（违反单编译单元约定） | 只保留一个 `.cpp` |
| `region 'iram0_0_seg' overflowed` | IRAM 放太多 | 去掉不必要的 `IRAM_ATTR`，大缓冲移到 flash/PSRAM |
| `Sketch too big` | 超分区 | 换大分区方案 + 完整重烧 |
| `A fatal error occurred: Failed to connect` | 板子没进下载模式 | 按住 BOOT 再点复位，或检查 DTR/RTS 时序 |

---

## 6. 交付前的验证流程（照做）

```
1. 编译 → 看 Flash/RAM 占用，RAM > 60% 要警惕
2. 完整烧录 4 段（含分区表）
3. 抓启动日志：确认 fw 版本、heap、ring、worker core/prio 都对
4. 串口 t0 → 确认 PLAYING + underrun=0 + kbps>0
5. 连切 5 台（t0/t1/t2/t0/t3）→ 重启次数必须 = 0
6. 连续播放 10 分钟 → underrun 增长 = 0，largest 不下降
7. 触摸/UI 响应：串口 st 响应 < 300ms
8. 断电重启 3 次 → 都能自动连 WiFi 并恢复播放
```

第 5、6 两项是本项目最花时间的部分，**不要跳过**。
"能出声" 和 "能长期稳定用" 之间差着十几轮调试。
