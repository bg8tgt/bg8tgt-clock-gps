# 05 · 内存预算与堆碎片

ESP32 经典版只有 520KB SRAM，扣掉 WiFi/lwIP/Arduino/TFT 之后，可用堆通常只剩
**80~150KB**。"low mem / 解码器分配失败 / 播几分钟后崩"全部产生在这一层。

---

## 1. 先看真实数字（ESP32-WROOM-32E，本工程实测）

```
总 SRAM            520 KB
启动后 free heap   ≈ 327 KB
本项目常态占用     ≈ 83 KB   → 25%
largest free block 运行中会掉到 30~31 KB（碎片化）
```

关键认知：**`free heap` 够用 ≠ 能分配大块**。解码器 `begin()` 需要**连续** 30KB+，
一旦最大连续块卡在 31732 这种"边界值"，就会 `begin FAILED → low mem → beat=0 → 无声`。

---

## 2. 本工程的内存分配账（照抄这个结构就行）

| 项目 | 大小 | 位置 | 说明 |
|---|---|---|---|
| 网络输入环 `decMp3Ring` | **32 KB**（无 PSRAM）/ 512 KB（有 PSRAM） | 内部 RAM / PSRAM | 压缩码流 |
| 开播预缓冲 `radioPrimeBytes` | 20 KB，且 ≤ 环的 45% | — | 攒够才解第一帧 |
| DAC 输出环 `dacRing` | **32768 B** 静态 | 内部 RAM（必须） | ISR 直接访问 |
| MP3 解码器（Helix） | ≈ 30 KB | 内部 RAM | 开机常驻，不释放 |
| AAC 环（仅 HLS） | 32 KB | 内部 RAM | **按需分配**，不用 HLS 就不占 |
| 音频 worker 栈 | 8 KB | 内部 RAM | 实测峰值 4.1KB |
| 中文字模 | 0（全 PROGMEM） | Flash | `cjk_font.h` |
| 电台表 | 0（只存 Flash） | Flash | NVS 只在用户编辑后写 blob |

---

## 3. 三条硬经验

### 3.1 无 PSRAM 时网络环取 32KB，不要 48KB

实机：48KB 环把运行时堆压到 `53KB / 最大块 30KB`，解码器分配开始"偶尔失败"。
缩到 32KB（≈4s @64kbps，配合 743ms 输出环完全够）后稳定。

```cpp
radioRingSize  = hasPsram ? 512*1024 : 32*1024;
radioPrimeBytes = 20*1024;
size_t cap45 = radioRingSize * 45 / 100;        // 预缓冲不得超过环 45%，否则攒不满
if (radioPrimeBytes > cap45) radioPrimeBytes = cap45;
if (radioPrimeBytes < 4*1024) radioPrimeBytes = 4*1024;
```

**预缓冲 ≤ 环 45%** 这条容易被忽略：预缓冲设成 80%，环几乎填满，
解码消费一点点就又回到"未达标"，逻辑上永远开不了播。

### 3.2 解码器必须在**开机堆最干净时** `begin()`，之后只 `reset()`

这是本项目最有价值的一条内存经验。

```cpp
// radioWorkerStart()：分配环之后、建任务之前 —— 此刻 heap 最高、连续块最大
decMp3Warmup();          // begin() 一次，永久常驻

// 之后每次切台/停止
decStopAll();            // 内部只 reset()，不 end()/begin()
```

反例（旧实现）：每次选台都 `end()` + `begin()`。跑到第 3~4 次时最大连续块卡在 31732，
`begin()` 失败 → `[DEC] begin FAILED low mem` → `beat=0` → 无声，而且**只有重启才能恢复**。

代价：MP3 解码器常驻 ≈30KB。换来"永不因碎片失败"，非常划算。

### 3.3 大块、可选的东西一律"按需分配 + 及时释放"

```cpp
// AAC 环只服务 HLS 路径
uint8_t* aacRingBuf = nullptr;
void decAacRingEnsure() { if (!aacRingBuf) aacRingBuf = (uint8_t*)malloc(32768); }
void decAacRingRelease() { if (aacRingBuf) { free(aacRingBuf); aacRingBuf = nullptr; } }
```

本项目靠这两招（删掉 34KB TLS 预留 + AAC 32KB 改按需）省下 **66KB**。

---

## 4. TLS 是内存杀手

一次 `WiFiClientSecure` 握手要 **30~45KB** 连续内存（mbedTLS 上下文 + 输入输出缓冲）。

- 无 PSRAM 板子：**尽量只用 http 电台**。国内主流电台的 `lhttp` 地址都是 http，够用。
- 必须用 https 时：握手前**释放网络环以外的一切**，握手完成后重新分配；
  或者把 mbedTLS 的 `IN_CONTENT_LEN/OUT_CONTENT_LEN` 调小（4KB）。
- **不要为了 https 提前预留 34KB**（本工程试过 `radioTlsReserveMake/Free`，
  结果是常态少 34KB，反而让无 TLS 的台更容易失败）。改为"要用就现释放、用完就还"。

---

## 5. 堆碎片：怎么发现、怎么缓解

### 5.1 发现

```cpp
dlogf("[MEM] heap=%u largest=%u min=%u", 
      ESP.getFreeHeap(), ESP.getMaxAllocHeap(), ESP.getMinFreeHeap());
```

`largest` 持续下降而 `heap` 基本不变 = 碎片化。
`largest < 32000` 时，解码器 `begin()` 就会开始随机失败。

### 5.2 缓解（按性价比排序）

1. **不要反复 malloc/free 同样大小的块** → 改成一次性静态分配。
2. **大块在开机时一次性拿走**（解码器、环缓冲），运行期不再申请。
3. **避免 `String` 大量拼接**：`String` 每次 `+` 都可能 realloc。日志类改用 `snprintf` 到栈数组。
4. **别用 `std::vector` 做长期容器**，用固定数组 + 计数。
5. `heap_caps_print_heap_info(MALLOC_CAP_INTERNAL)` 定期打印，能看到各 size class 的空闲块分布。

---

## 6. PSRAM（S3 N16R8：8MB Octal）

### 6.1 什么能放 PSRAM

| 能 | 不能 |
|---|---|
| 网络输入环（顺序访问） | **DMA 描述符** |
| 大图片 / 帧缓冲（LCD） | **DMA 缓冲**（I2S/LCD/SPI 发送缓冲） |
| 字符串 / 配置缓存 | **ISR 频繁访问的数据** |
| 音频"大"缓冲（>64KB） | 需要 cache 一致性的场景 |

原因：PSRAM 走 Octal SPI + cache，访问延迟比内部 RAM 高一个量级，且 DMA 控制器
通常不能直接寻址外部 RAM。**`dacRing` 这种 ISR 每 22µs 读一次的，绝对不要放 PSRAM**。

### 6.2 分配模板

```cpp
const size_t psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
const bool hasPsram = psram >= (2u * 1024 * 1024);

uint8_t* r = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
if (!r) r = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);  // 逐级回退
if (!r && size > 32*1024) { size = 32*1024; r = heap_caps_malloc(size, MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT); }
```

**永远写成三级回退**，不要 `if (!p) return;` 直接放弃——用户看到的是"这个台播不了"。

### 6.3 S3 PSRAM 配置错的表现

| 现象 | 原因 |
|---|---|
| `SPIRAM not found` | `CONFIG_SPIRAM_MODE_OCT` 没开（N16R8 是 Octal） |
| 容量只有 4MB | 同上，按 Quad 初始化了一半 |
| 播放大文件时随机崩溃 | PSRAM 用于 DMA，或 cache 一致性没处理 |
| WiFi 吞吐下降 50% | PSRAM 80MHz 与 WiFi 抢 Octal/SPI 总线，属正常代价 |

---

## 7. 内存自检清单

- [ ] 解码器 `begin()` 只在开机做一次，切台只 `reset()`
- [ ] 网络环无 PSRAM 时 32KB，不再是 48KB
- [ ] 预缓冲 ≤ 环的 45%
- [ ] 可选大块（AAC 环、TLS）按需分配、用完释放
- [ ] 有 `heap / largest / min` 三项日志
- [ ] PSRAM 分配有三级回退
- [ ] `dacRing`、DMA 缓冲在内部 RAM
- [ ] 没有在热路径里大量拼接 `String`
- [ ] 连续播 1 小时 `largest` 不下降（下降 = 有泄漏）
