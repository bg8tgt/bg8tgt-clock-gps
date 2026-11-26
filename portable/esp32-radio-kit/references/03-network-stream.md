# 03 · 流媒体网络层：lwIP 裸 socket、DNS、HTTP、ICY、HLS

网络层是"连不上 / 连上了没声音 / 播几秒断了"的主战场。本工程最终**放弃了 `WiFiClient`**，
改用 lwIP 原生 socket —— 原因不是偏好，是被实机逼出来的。

---

## 1. 为什么不用 `WiFiClient`

| 问题 | 表现 | 原因 |
|---|---|---|
| `available()` 在 worker 任务里恒返回 0 | `conn=1 avail=0` 但 loop 里同样的代码能读到 268B | `WiFiClient::available()` 内部用非阻塞探测，在非 loop 任务上下文里拿不到 pbuf |
| 默认超时不可控 | 单次 read 最长卡 5s，期间 underrun 暴涨 | 底层 `SO_RCVTIMEO` 默认值 |
| 无法精细控制 `fd` | 需要跨任务强制关 socket 解除阻塞时无从下手 | 封装隐藏了 fd |
| 多一层封装 = 多一层堆 | 无 PSRAM 板子上，堆块碎片直接导致解码器分配失败 | 对象内部缓冲 |

**结论**：只要涉及音频流（持续 >10KB/s、需要精确超时、需要跨任务中断），
就用 `lwip_socket()`。它只需要 4 个 API：`socket / connect / recv / send`。

---

## 2. `LwipTcpClient` 的六个关键实现决定

### 2.1 用**阻塞** `connect`，不用非阻塞轮询

```cpp
fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
int rc = lwip_connect(fd, (struct sockaddr*)&sa, sizeof(sa));   // 阻塞
```

实机 `rawsock` 诊断：阻塞 connect 稳定 51ms 成功；非阻塞 + select 轮询在某些 AP 下
会反复 `EINPROGRESS` 直到超时。**默认值往往就是最优值**，别乱改。

### 2.2 `SO_RCVTIMEO` 必须设，`SO_SNDTIMEO` 绝对不能设

```cpp
struct timeval rtv = { recvTimeoutMs / 1000, (recvTimeoutMs % 1000) * 1000 };
lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));   // ✓ 必须
// lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, ...);              // ✗ 绝对不要
```

实机对照铁证：loop 里的 `rawsock`（**没设** `SO_SNDTIMEO`）`write` 96 字节一次成功并收到
`HTTP 200`；worker 里设了 1s 后，`select` 报可写但 `lwip_write` 返回 `EAGAIN(11)`。

原因：lwIP 的 `SO_SNDTIMEO` 走 `netconn->write_timeout`，一旦超时就把
**"pbuf 暂时分配不出来"误判成"永久失败"**，返回 `ERR_TIMEOUT` → 映射成 `EAGAIN`。
8bit 内存池紧张时这种情况很常见，于是"明明能发却一直失败"。

### 2.3 `available()` 用**阻塞 `MSG_PEEK`** + `RCVTIMEO`

```cpp
int available() {
  if (peekByte >= 0) return 1;
  uint8_t probe[256];
  int r = lwip_recv(fd, probe, sizeof(probe), MSG_PEEK);   // 阻塞，靠 SO_RCVTIMEO 限时
  return r > 0 ? r : 0;
}
```

`MSG_DONTWAIT` 探测在 worker 任务里恒 `EAGAIN`（实机 `conn=1 avail=0`），
改成阻塞 peek + 超时，语义和 `WiFiClient` 一致，且在外层加总超时兜底即可。

### 2.4 `connected()` 只看 `fd >= 0`，不看 `SO_ERROR`

```cpp
uint8_t connected() override { return fd >= 0 ? 1 : 0; }
```

实机：connect 成功后 `errno` 会**残留 128（非致命）**。若据此判断"没连上"，
header 循环第一行就退出 → `statusLine` 为空 → `bad status []` → **连上却无流**。
真正的断开由 `read() <= 0` 或 header 循环的 4s 总超时检测。

### 2.5 `write` 要有界重试，不要无界阻塞

```cpp
fd_set wset; FD_ZERO(&wset); FD_SET(fd, &wset);
struct timeval tv = { 2, 0 };
if (lwip_select(fd + 1, nullptr, &wset, nullptr, &tv) <= 0) break;   // 2s 上限
int w = lwip_write(fd, data + done, len - done);
if (w <= 0 && (errno == EAGAIN || errno == ENOMEM) && ++retry <= 5) {
  vTaskDelay(pdMS_TO_TICKS(20)); continue;                          // 5×20ms 有界重试
}
```

HTTP 请求只有几百字节，但 `EAGAIN` 在 8bit 池紧张时会出现。**有界重试**即可，
无界重试会让 worker 卡死并被软看门狗杀掉。

### 2.6 释放必须彻底（`SO_LINGER` 是空操作）

lwIP 在 Arduino 环境下 `SO_LINGER` 不会真正 abortive close。可靠做法是：
`shutdown(fd, SHUT_RDWR)` → `close(fd)` → `fd = -1`，
并保证**任何一个失败分支都走到这里**。socket 泄漏的表现是"第 3 次切台开始连不上"，
因为 lwIP 的 `MEMP_NUM_TCP_PCB` 被耗尽。

---

## 3. HTTP 请求与响应

### 3.1 请求头（够用即可，别加多余字段）

```
GET /live/xxx/64k.mp3 HTTP/1.0
Host: lhttp.qingting.fm
User-Agent: ESP32Radio/1.0
Icy-MetaData: 1
Accept: */*
Connection: close
```

- `HTTP/1.0` + `Connection: close`：**避免 chunked 编码**，ESP32 上解析 chunked 纯属自找麻烦。
- `Icy-MetaData: 1`：请求服务器在流里插入曲名元数据，实现"正在播放"。
- 一定要发 `Host`，否则多数 CDN 直接 400。

### 3.2 必须校验状态行

```cpp
if (statusLine.indexOf("200") < 0) {   // 非 200 不要当音频喂解码器
  dlogf("[NET] bad status [%s]", statusLine.c_str());
  return false;
}
```

不校验的后果：很多电台在停播时返回 `302` 或 `404` 的 **HTML 页面**，
这些字节被当成 MP3 灌进解码器 → 满屏解码错误 + 刺耳噪声。

### 3.3 重定向（302）要跟

蜻蜓/央广的 `lhttp` 地址多数直接 200，但 `https` 地址经常 302 到别的 CDN。
简易处理：读 `Location:` 头，最多跟 2 跳。**HLS 的 m3u8 内也可能是相对路径，要拼 base。**

### 3.4 header 循环必须有总超时

```cpp
unsigned long tHdr = millis();
while (millis() - tHdr < 4000 && !headerDone) { ... }
```

没有总超时 = 服务器一直不回 header → worker 永久阻塞 → 软看门狗 15s 后强杀，
用户看到"卡在 CONNECTING 然后跳 ERROR"。

---

## 4. ICY 元数据（"正在播放" 曲名）

### 4.1 解析

```
icy-metaint: 8192        → 每 8192 字节音频后跟 1 字节长度 N，再跟 N*16 字节元数据
StreamTitle='歌名 - 歌手';StreamUrl='';
```

```cpp
int metaInt = 0;                                   // 从响应头解析
// 每收到 metaInt 个音频字节，读 1 字节 len，再读 len*16 字节
```

### 4.2 两个必须避开的坑

1. **`substring(11)` 少算一位**：`"icy-metaint: 8192"` 里冒号后有个空格，
   正确下标是 `substring(12)`。差一位 → 整个流错位 → 元数据块被当音频解 → 规律性杂音。
   **这个 bug 不报错，只让声音变脏**，靠日志根本发现不了，只能靠听。
2. **元数据长度字节为 0 是常态**，不要当成"解析失败"去重新找 `icy-metaint`。

### 4.3 曲名写入要给 UI 加版本号

跨任务写字符串必须用"双缓冲 + 版本号"，不能让 UI 直接读 worker 正在写的缓冲：

```cpp
static char radioTitleRaw[128];              // worker 写
static volatile uint8_t radioTitleVer = 0;
static char radioTitleShow[128];             // UI 读
// worker 写完 radioTitleRaw 后 radioTitleVer++；
// UI 发现 ver 变化才 strcpy 到 show 并重绘。
```

否则会看到"半个汉字 + 乱码"——正好是 UTF-8 多字节被截断的特征。

---

## 5. DNS：这是国内网络环境最大的坑

### 5.1 症状

- `WiFi.status() == WL_CONNECTED`，ping 网关通，但**所有域名解析失败**。
- 换手机热点就正常，换回家里的宽带就不行。
- 有时解析成功但拿到的是 `0.0.0.0` 或广告页 IP。

### 5.2 根因

运营商/路由器 DNS 污染或劫持，把 `lhttp.qingting.fm` 解析到错误地址；
更阴险的是**负缓存**：一次失败后 lwIP 把"NXDOMAIN"缓存住，之后半小时都失败。

### 5.3 解法（组合拳，缺一不可）

```cpp
// ① 失败先清投毒负缓存
dns_clear_cache();

// ② 用 WiFi.hostByName 重试，最多 3 次，每次换间隔
for (int i = 0; i < 3; i++) {
  if (WiFi.hostByName(host, ip) == 1 && ip != INADDR_NONE) break;
  dns_clear_cache(); delay(300);
}

// ③ 开机预热：连上 WiFi 后先解析一次主力域名，把结果留在缓存里
void radioWarmupDns() { IPAddress ip; WiFi.hostByName("lhttp.qingting.fm", ip); }
// 实机日志：[NET] warmup DNS lhttp.qingting.fm -> 123.60.16.94 cost=1247ms
```

- 不需要自己实现 TCP DNS 查询（试过，代码量大、命中率低，最终停用）。
- **打印 DNS 服务器槽**便于判断是不是路由器的问题：
  ```cpp
  dlogf("[NET] dns0=%s dns1=%s", ipaddr_ntoa(dns_getserver(0)), ipaddr_ntoa(dns_getserver(1)));
  ```
- 排查时优先建议用户把路由器 DNS 改成 `223.5.5.5` / `119.29.29.29`。

---

## 6. 断流重连策略

```cpp
int readFails = 0;
// 读超时 60ms（不是 300ms！见下）
client.setTimeout(60);
int got = client.read(buf, 1024);
if (got <= 0) {
  if (++readFails >= 100) { /* 重连 */ }
  vTaskDelay(1);
  RADIO_WDT_FEED();
  continue;
}
readFails = 0;
```

- **读超时 300ms → 60ms**：300ms 时空窗被放大，`underrun` 明显增加；
  60ms 让循环更细腻，配合 `readFails >= 100`（≈6s）判定真断流。
- 重连要有**退避**：1s / 2s / 4s，最多 5 次，之后进 `RADIO_ERROR`。
- 进 `ERROR` 后不要永久卡死：`radioLoop()` 看护 12s 后自动重连（最多 5 次连败）。
  实机多次出现"连上 6s 断流 → 重试耗尽 → 永久 ERROR 卡死"，加自愈后消失。

---

## 7. HLS（m3u8）→ AAC

HLS 比 ICY 复杂一个量级，**建议只在必需时启用**（很多央广源只有 m3u8）。

流程：`m3u8` 清单 → 取最后一个分片 URL → 下载 `.ts` → 解 PAT/PMT/PES →
取 ADTS AAC → Helix AAC 解码（支持 HE-AAC/SBR）→ PCM。

要点：
1. PMT 里 `stream_type`：`0x0F` = AAC(ADTS)，`0x03/0x04` = MP3。
2. 分片是持续的，要**循环刷新清单**（通常 6~10s 一片），并做 **3 片预取**，否则每片切换处必卡。
3. TS 包固定 188 字节，头 4 字节，PID 在 byte 1~2。不要按字节流硬扫同步字，先解析 PAT 找 PMT PID。
4. HLS 的状态机如果放在 `loop()` 而解码在 worker，**切离开 HLS 台时必须重置状态机**
   （`if (hlsPhase != HLS_IDLE) hlsReset();`），否则两边抢同一个 socket/解码器。
5. AAC 需要额外 32KB 环形缓冲，**按需分配**（不用 HLS 就不占），并在切台时释放。

---

## 8. 网络层自检清单

- [ ] 用 `lwip_socket` 而不是 `WiFiClient`
- [ ] 设了 `SO_RCVTIMEO`，**没设** `SO_SNDTIMEO`
- [ ] `available()` 用阻塞 `MSG_PEEK`
- [ ] `connected()` 只看 `fd >= 0`
- [ ] HTTP 状态行校验 200
- [ ] header 循环有 4s 总超时
- [ ] ICY `metaint` 用 `substring(12)`
- [ ] DNS 失败时 `dns_clear_cache()` + 重试 3 次 + 开机预热
- [ ] 读超时 60ms，`readFails >= 100` 才重连，重连带退避
- [ ] `ERROR` 状态有自动恢复（12s / 最多 5 次）
- [ ] 每个失败分支都 `shutdown + close + fd=-1`
- [ ] `WiFi.setSleep(false)`（重连后要重新设！省电模式会让延迟飙到 300ms+）
