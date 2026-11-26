# 收音机 · 双版本包

同一个收音机模块的两种形态，**按你的目标芯片选一个目录用就行**，不要两个都拷进同一工程（会有同名 `web_radio.h` 冲突）。

---

## 先看这张表选版本

| 你的情况 | 用哪个 |
| --- | --- |
| 目标是 **ESP32-S3**（尤其 N16R8 + ES8311 / AI-VOX3） | `radio-standalone/` |
| 目标是 **其他 ESP32**（经典 ESP32 / S2 / C3 / C6），或**没有 PSRAM** | `radio-universal/` |
| 不确定，或要在多个板子上用 | `radio-universal/` —— S3 也能跑，只是缓冲按内存自动选 |

两个版本的核心播放逻辑**完全一致**（同一套 16 轮调优的代码），差别只在「平台假设」：

| | radio-standalone | radio-universal |
| --- | --- | --- |
| 芯片假设 | 只有 S3（PD-SRAM 512 KB、双核） | 全系自适应 |
| 输出设备 | 绑 `ai_vox::AudioOutputDevice`（ES8311） | `RadioSink` 抽象 + 自带通用 I2S |
| 缓冲大小 | 固定 512 KB / 24 KB | 运行时按内存算（512 KB / 48 KB） |
| 采样率 | 硬编码 16 kHz（5 处） | `RADIO_OUT_RATE` 一处改全改 |
| 单核芯片 | ❌ 绑核 1，会创建任务失败 | ✅ 按 `portNUM_PROCESSORS` 判断 |
| 实机验证 | ✅ S3 完整跑通 | ⚠️ 仅编译验证，未上真机 |
| 文件数 | 13 | 10 |

---

## radio-standalone/ —— S3 专用（已实机验证）

```
radio-standalone/
├── README.md                    接入指南
├── src/web_radio.h              单文件模块（61,522 B）
├── src/audio_device_es8311.cpp  ES8311 共存补丁（I2S DMA 480 帧）
├── docs/01..08                  移植指南 / 成功原因 / 9 条反模式 / 硬件基线 /
│                                电台源 / 16 轮复盘 / 完整分析 / API 速查
└── data/stations.csv            130 个实测可用电台
```

适用：直接把代码搬进另一个 S3 工程。依赖 `ai_vox::AudioOutputDevice`。

---

## radio-universal/ —— 通用 ESP32（含卡顿修复手册）

```
radio-universal/
├── README.md                    接入指南（5 处关键改动说明）
├── src/web_radio.h              主模块
├── src/radio_config.h           平台层：核数/PSRAM/采样率/缓冲/引脚
├── src/radio_sink.h             输出抽象 + 通用 I2S 实现
├── docs/01-stutter-playbook.md  ★ 卡顿 12 条：症状→根因→代码→验证
├── docs/02-portability-matrix.md 芯片矩阵 / 内存账本 / 参数预算
├── docs/03-quick-fix-checklist.md ★ 不换代码的 5 步最小改动
├── docs/04-api-reference.md     API 速查
├── docs/05-success-factors.md   设计原理
└── data/stations.csv            130 个实测可用电台
```

适用：其他 ESP32 板子，或手上有卡顿的工程要修。

**如果只做一件事**：在 WiFi 连上后加一行 `WiFi.setSleep(false);`。通用 ESP32 上的规律性卡顿，八成是 WiFi modem sleep 造成的（S3 有大 PSRAM 缓冲能吸收，别的板子吸收不了）。

---

## 两个包共用的事实

- 只吃**连续 MP3/AAC 字节流**；HLS（`.m3u8` + `.ts`）不支持。
- 建议走**明文 HTTP**；HTTPS 在内存紧张的板子上容易 `ERR_SSL_ALLOC_FAILED`。
- 单任务串行（网络读 → 解码 → 重采样 → 写 I2S）。双任务/双缓冲方案在本硬件上试过三轮全部死锁，已证伪。
- 电台源以蜻蜓 FM `64k.mp3` 直连为主，130 个实测可用。
