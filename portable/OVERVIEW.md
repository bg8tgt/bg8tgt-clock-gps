# 本次交付总览：ESP32 收音机技能包

## 做了什么

把 `bg8tgt-clock-gps` 工程（ESP32-WROOM-32E 网络收音机，v1.7.40）里
**踩过的全部坑 + 验证过的实现**，整理成一个可移植的技能包，让其他电脑、
其他 ESP32（含 S3/C3）能直接复用，也方便 AI 助手照着做。

## 交付物

| 文件 | 说明 |
|---|---|
| `esp32-radio-kit/dist/esp32-radio-kit-v1.0.0.zip` | **完整包，18 个文件 / 123 KB**，可直接发给别人 |
| `esp32-radio-kit/SKILL.md` | 技能入口：红线、工作流、"四类卡顿根因"判别流程 |
| `esp32-radio-kit/EXPERIENCE_SUMMARY.md` | 经验复盘：8 轮迭代，每轮的错误假设与教训 |
| `esp32-radio-kit/references/` | 7 份分领域文档（硬件/音频/网络/RTOS/内存/速查/构建） |
| `esp32-radio-kit/assets/radio/` | 可直接拷的源码 + 130 台电台表 + 接入指南 |
| `esp32-radio-kit/examples/minimal_main.cpp` | 最小骨架：无屏、串口控制，先验证硬件 |

## 关键结论（包里最有价值的部分）

1. **DAC/I2S 无数据时必须主动写中点静音**。`dacWrite` 是保持型输出，不写就把波形拉成直流
   —— 这是"慢放/沙哑"最常见的成因，也是自制收音机项目的通病。
2. **音频 worker 不要和 UI 同核**。`loop()` 钉在 core1，worker 若也在 core1 且 prio 6，
   触摸采样和整屏刷新被饿死，表现为"声音好、界面烂"。
3. **切台必须纯信号 + worker 自己收尾**。在 loop 里 delay 等 4.5s 会冻结 UI；
   超时后跨核 `decStopAll()` 会撕裂状态导致 panic。
4. **`decFeed` 不能写在 `if (got>0)` 里**。断流时解码器还有积压，不解就烂在手里。
5. **解码器在开机堆最干净时 begin 一次常驻**，之后只 reset，永不因碎片失败。
6. **不要设 `SO_SNDTIMEO`**。lwIP 会把 pbuf 暂时不足误判为永久失败，返回 EAGAIN。
7. **S3 的 DAC 只有 GPIO17/18**，从 32E 迁过来写 26 就是没声音且不报错。

## 验证状态

- 包内文档与代码均来自已实机验证的 v1.7.40 固件（连切 5 台重启 0 次、10 分钟 underrun = 0）
- `stations.csv` 130 台为 2026-11 实测可用，但流地址会失效，加台前需实测
- 包内**未**包含 TLS 证书管理与 OTA 模块（属工程功能，非收音机核心）

## 后续可选

- 补一份 S3 + MAX98357A 的完整 I2S 版本（当前只给了改造指引）
- 把 `stations.csv` 做成在线校验脚本（批量探测 200 + 首帧）
