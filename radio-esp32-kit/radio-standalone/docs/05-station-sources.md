# 电台源判定标准与节目单构成

完整清单见 `assets/stations.csv`（130 台，含 0-based 索引、蜻蜓 ID、名称、完整 URL）与导出包里的 `radio_playlist.md`。

## 1. 唯一可用的源类型

**HTTP 明文直连 MP3 字节流**，判定标准：

```bash
curl -sS -m 6 --max-filesize 20000 -o /dev/null \
  -w "%{http_code}|%{content_type}\n" \
  "http://lhttp.qingting.fm/live/<ID>/64k.mp3"
# 必须 200|audio/mpeg（或 audio/*），且持续吐数据
```

- 当前 130 台全部通过。
- 地址规则：`http://lhttp.qingting.fm/live/<ID>/64k.mp3`。
- 采集流程：从公开蜻蜓直播映射表（`hcm82/iptvradio/radio.m3u`）解析 251 个频道 ID + 名称 → 逐个实测 `lhttp` 直连 → 低并发复测确认 123 个可用 → 补回 6 个此前实测可用但清单复测遗漏的频道（15318317 中国之声、270 上海新闻、4804 怀集音乐、1951 安徽小说评书、20500172 国际新闻、20500149 两广音乐）→ 再加 1 个 Radio Paradise（`http://stream.radioparadise.com/mp3-128`）。

## 2. 明确不可用的源及原因

| 源类型 | 实测结果 | 原因 |
|---|---|---|
| `http://ngcdn002.cnr.cn/live/jjzs/index.m3u8` 等央广 HLS | 返回 10 秒 `.ts` 分片列表 | 无 HLS 客户端与 TS 解复用，`esp_audio_simple_dec` 只吃连续字节流 |
| `https://live-play.cctvnews.cctv.com/cctv/zgzs192.m3u8` | 403 | 源不可达 |
| `https://sk.cri.cn/915.m3u8` 等 CRI | 空响应 | 源不可达 |
| `http://ls.qingting.fm/live/386.m3u8` | 404 | 与 `lhttp` 两套 ID 不通用；央广 386~398 / 4985 / 5039 在直连路径全 404 |
| 任意 `https://` 电台 | TLS 握手失败 | 内部 SRAM 最大连续块约 31 KB < mbedTLS 所需约 50 KB |
| SomaFM ×2 | 403 | 已删除 |
| zeno.fm ×2 | HTTPS 连不上 | 已删除 |

> 换源解决不了「切台响一下就静音」「慢放」这类问题——那些是重采样 bug，与源无关。

## 3. 内置表结构（`web_radio.h`）

```cpp
static const char* kBuiltinUrls[]  = { /* 130 个 URL，按蜻蜓 ID 数值升序，Radio Paradise 末尾 */ };
static const char* kBuiltinNames[] = { /* 130 个名称，与 URL 一一对应 */ };
constexpr int kBuiltinStationCount = sizeof(kBuiltinUrls) / sizeof(kBuiltinUrls[0]);
constexpr int kMaxStations = 160;   // 130 台 + 扩充余量
```

- `LoadStations()` 把内置表装入 `sStations[]`，`ok` 默认 true。
- `StartScan()` 只探测前 20 个，其余保持默认可用（都经过离线实测）。
- `AppendRadioBrowser(0)`：禁用动态补源，避免引入 HTTPS 台。
- NVS（`movecar_radio`）保存 `vol` 与 `idx`；`idx >= stationCount` 时复位为 -1。

## 4. 索引约定

- `stations.csv` 的 `index` 为 **0-based**，直接用于 `GET /radio/ctl?t=<index>`、`MCP self.radio.play(index=...)`。
- `ch` 为屏幕显示的 1-based 频道号 = `index + 1`。
- `Next()` / `Prev()` 用 `% sStationCount` 循环。

## 5. 扩充新台的步骤

1. 用上面的 `curl` 判定标准实测，确认 200 + `audio/*` 且持续吐数据。
2. 追加到 `kBuiltinUrls[]` / `kBuiltinNames[]` 同一下标位置，同步更新 `assets/stations.csv`。
3. 确认 `kMaxStations` 仍 ≥ 新台数 + 余量。
4. 静态表放内部 `.bss`，每增 1 台约 32 字节 + 两个 `String` 的堆分配；台数上千需重新评估内存。
5. 重新编译烧录，并在网页确认列表刷新（首次加载走全量 `/radio/api`）。
