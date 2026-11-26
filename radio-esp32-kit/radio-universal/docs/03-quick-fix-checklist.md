# 已有工程的最小改动清单（不换代码也能修 80% 卡顿）

> 适用：你手上已经有一个能出声但卡顿的收音机工程，**不想整体换成本包代码**。
> 按顺序做这 5 步，每步独立生效，做完一步就测一次。全部是参数/局部代码改动，不动架构。

---

## 第 1 步 · 关掉 WiFi 省电（改 1 行，收益最大）

找到 WiFi 连接成功的位置（`WiFi.status() == WL_CONNECTED` 之后）：

```cpp
WiFi.setSleep(false);
```

如果你用纯 ESP-IDF：

```cpp
esp_wifi_set_ps(WIFI_PS_NONE);
```

**预期**：规律性「每 1~3 秒顿一下」消失。如果没变化，说明不是这条，继续下一步（但**别撤掉**，它对稳定性只有好处）。

---

## 第 2 步 · 加深 I2S DMA（改 3 个数字）

找到你创建 I2S 通道的地方（`i2s_driver_install` / `i2s_channel_init` / `i2s_new_channel`）：

```cpp
// Arduino ESP32 core 3.x / IDF 5.x 统一驱动
i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
chan_cfg.dma_desc_num  = 4;      // ← 原来是 2 或更少，改成 4
chan_cfg.dma_frame_num = 480;    // ← 原来是 240/256，改成 480（16k 下 = 30ms）
chan_cfg.auto_clear    = true;   // ← 确保欠载填 0，而不是重复旧帧（爆音）
```

**预期**：细碎的「嗒嗒」声减少。总缓冲从 60 ms 变 120 ms。

> 如果你的输出采样率不是 16 kHz，`dma_frame_num` 按「30 ms 的样本数」算：
> `dma_frame_num = 采样率 * 30 / 1000`（44.1k → 1323，48k → 1440）

---

## 第 3 步 · 把「每次解码就写」改成「攒够 30 ms 再写」（最关键的一条）

**改之前**（每轮解码产出多少就写多少，通常 10 ms 左右）：

```cpp
int n = decode(out, sizeof(out));
i2s_channel_write(tx, out, n * sizeof(int16_t), &written, portMAX_DELAY);
```

**改之后**：

```cpp
// 文件顶部（或函数外静态）
static constexpr int OUT_CHUNK = 480;   // 16k 下 30ms；按你的采样率换算
static int16_t acc[OUT_CHUNK];
static int accLen = 0;

// 每轮解码后，逐样本累积
for (int i = 0; i < n; ++i) {
  acc[accLen++] = out[i];
  if (accLen >= OUT_CHUNK) {
    size_t written = 0;
    i2s_channel_write(tx, acc, OUT_CHUNK * sizeof(int16_t), &written, pdMS_TO_TICKS(1000));
    accLen = 0;
  }
}
```

**为什么这条最有效**：I2S DMA 是按描述符整块播的。你给 10 ms 的数据，硬件 30 ms 才播完一个描述符，中间 20 ms 是空的 —— DMA 只能填 0 或重复旧帧，听感就是持续咔哒。

**预期**：`underrun`（如果有统计）不涨，但听感明显变干净。

---

## 第 4 步 · 预缓冲从「不到 1 秒」提到 2~3 秒

**改之前**：攒 8 KB 就开声（64 kbps 下只有 1 秒）。

**改之后**：

```cpp
const size_t PRIME_BYTES = 20 * 1024;   // 64kbps ≈ 2.5 秒
const uint32_t PRIME_TIMEOUT_MS = 3000; // 超时兜底，防极慢源永久静音

// 解码循环开头
if (!primed) {
  if (ringLen >= PRIME_BYTES || millis() - primeStart > PRIME_TIMEOUT_MS) primed = true;
  else { vTaskDelay(1); continue; }
}
```

**注意上限**：预缓冲不要超过环形缓冲的 45%，否则永远攒不满 → 死等 → 表现为「一直连接中」。

**预期**：开播延迟多 1~2 秒，但起步阶段不再断续。

---

## 第 5 步 · 播放任务优先级与绑核

**改之前**（常见）：

```cpp
xTaskCreatePinnedToCore(playTask, "play", 8192, nullptr, 1, nullptr, 0);
```

**改之后**：

```cpp
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS > 1)
  constexpr int kCore = 1;    // 双核：避开 WiFi/lwIP 所在的核 0
#else
  constexpr int kCore = 0;    // 单核（C3/S2）：只能 0，写 1 会创建失败
#endif

xTaskCreatePinnedToCore(playTask, "play", 12288, nullptr, 6, nullptr, kCore);
```

**预期**：刷屏、连 WiFi、操作 UI 时不再卡；单核板子从「完全没声音」变成能播。

> 优先级别超过 10：会饿死 Arduino `loop()` 和 LVGL，屏幕卡死。

---

## 做完这 5 步还想更稳的两件事

### A. 加欠载计数，把「听感」变成「数字」

```cpp
static volatile unsigned long sUnderrun = 0;
// 循环里：有播放请求、无语音占用、但 ring 见底
if (primed && ringLen < 1024) sUnderrun++;
// 每秒打印一次
printf("kbps=%d underrun=%lu heap=%u\n", kbps, sUnderrun, ESP.getFreeHeap());
```

`underrun` 一直涨 → 数据供不上（第 1/4 步方向）；不涨但仍卡 → 输出侧（第 2/3 步方向）。

### B. 确认没有在关键路径里打日志

解码循环里的 `printf` / `Serial.print` 会造成每行 5~10 ms 阻塞。改成 1 秒节流，或干脆关掉。

---

## 直接换成本包代码（省事路线）

如果上面 5 步做完仍不满意，或者你的工程还没成形，直接用本包：

1. `src/web_radio.h` + `src/radio_config.h` + `src/radio_sink.h` 拷进 `src/`
2. `radio_config.h` 里改 I2S 引脚和输出采样率
3. `web_radio::Init(&sink)` + `loop()` 里 `web_radio::Loop()`

上面 5 步的修复**已经全部内置**，不用再做。详见 `README.md`。

---

## 一页对照表

| 步骤 | 改动量 | 解决 | 大概耗时 |
| --- | --- | --- | --- |
| 1 WiFi 省电 | 1 行 | 规律性顿挫 | 1 分钟 |
| 2 DMA 加深 | 3 个数字 | 细碎嗒嗒声 | 2 分钟 |
| 3 攒块写入 | ~10 行 | 持续咔哒 | 10 分钟 |
| 4 预缓冲加深 | ~6 行 | 起步断续 | 5 分钟 |
| 5 优先级/绑核 | 2 行 | UI 操作时卡 / 单核无声 | 2 分钟 |
