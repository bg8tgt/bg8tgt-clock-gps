# 硬件基线：ESP32-S3-WROOM-1-N16R8

生成或审查任何涉及 GPIO、外设映射、Flash/PSRAM、下载方式的代码前先核对本文件。

## 1. 型号解码

| 标识 | 含义 |
|---|---|
| `N16` | 16 MB **Quad SPI** Flash（≤80 MHz，不可配 120 MHz） |
| `R8` | 8 MB **Octal SPI** PSRAM（封装内，CS1） |
| 无 `V`/`VA` 后缀 | **VDD_SPI = 3.3 V**（GPIO45 弱下拉 = 0）；仅 N16R16VA 为 1.8 V |

- 供电 3.0~3.6 V，推荐 3.3 V / ≥500 mA；射频发射时欠压会复位。
- R8 系列环境温度 −40~65 °C。

## 2. GPIO 红线

| 引脚 | 状态 |
|---|---|
| **GPIO26~32** | 封装内 Quad Flash，**绝对禁用** |
| **GPIO33~37** | 封装内 Octal PSRAM 高 4 位数据线与 DQS；模组引出的 **IO35/36/37 已连 PSRAM，不可用于其他功能**（用了必挂） |
| GPIO0 / 3 / 45 / 46 | strapping；45 弱下拉=0 → VDD_SPI 3.3 V，勿改电平 |
| GPIO19 / 20 | USB（USB-Serial-JTAG 下载用） |
| GPIO43 / 44 | UART0 |
| GPIO39~42 | JTAG |

模拟输入优先 ADC1（GPIO1~10）。

## 3. 仍生效的芯片勘误

| 勘误 | 约束 |
|---|---|
| ADC-183 | SAR ADC2 的 DMA/连续模式可能死锁；ADC2 只用单次模式，模拟输入优先 ADC1 |
| TOUCH-100 | 前两次 `TOUCH_SCAN_DONE_INT` 的 raw data 未定义，应用层丢弃前两帧 |
| USBOTG-4289 | 早期批次 USB-OTG 下载不可用；下载优先 USB-Serial-JTAG（GPIO19/20）或 UART0（GPIO43/44）。**该勘误不影响 USB-Serial-JTAG** |

ESP-IDF v5.4 已自动规避其余 5 条。

## 4. 内存现实（本收音机的物理约束）

| 指标 | 值 |
|---|---|
| 内部 SRAM | 约 239 KB，**最大连续块约 31 KB** |
| mbedTLS SSL context | 约 50 KB **连续内部 RAM**，不能放 PSRAM |
| PSRAM | 8 MB Octal，可用约 7.6 MB |
| 结论 | 任何 HTTPS/WSS 握手必失败 → OTA/WS/电台源一律 HTTP 明文 |

DMA 描述符与大帧缓冲规则：
- DMA 描述符放内部 SRAM（`0x3FC88000~0x3FCFFFFF`），DMA 缓冲不可放 PSRAM。
- 只有大帧缓冲、中转缓冲、查表数据才用 `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`。
- 本模块 `pcmOut` 虽不直接是 DMA 描述符，但位于 `Write()` → I2S 的实时路径，仍放内部 RAM。

## 5. ES8311 / I2S 配置（本工程实测值）

```cpp
i2s_chan_config_t chan_cfg = {
    .id = I2S_NUM_0,
    .role = I2S_ROLE_MASTER,
    .dma_desc_num = 4,
    .dma_frame_num = 240,
    .auto_clear_after_cb = true,
    ...
};
i2s_std_config_t std_cfg = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),   // 16000
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
};
```

- 输出采样率 **16 kHz**，stereo slot；`esp_codec_dev_write()` 负责单声道数据的写入。
- **I2S0 与小智 TTS 共用**，因此收音机必须在语音状态置 busy 时让出输出，且不能引入并发写 I2S 的第二个任务。
- DMA 总缓冲约 60 ms（4 × 240 frames @16 kHz），是单任务直写模型能掩盖解码空档的原因。

## 6. 交付前自检

- [ ] 每个 GPIO 都不在 26~37，已避开 strapping / USB / UART0 / JTAG
- [ ] PSRAM 为 Octal、Flash 16 MB Quad、VDD_SPI 3.3 V
- [ ] 已评估 ADC-183 / TOUCH-100 / USBOTG-4289
- [ ] DMA 描述符在内部 SRAM，DMA 缓冲不在 PSRAM
- [ ] `app_main()`/`loop()` 未被阻塞，长循环在独立任务中，栈 ≥4096（本模块 10240）
- [ ] 所有可能失败的调用有错误处理（本模块用返回值判断 + `printf` 打印）
- [ ] 已写明引脚与时钟配置
