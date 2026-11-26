#pragma once
// ============================================================================
// radio_decoder.h — 收音机解码管线（v1.6.0）
// ----------------------------------------------------------------------------
// 能力：
//   1) ICY/HTTP MP3 流 → Helix MP3 解码 → PCM
//   2) HLS(m3u8) → 分片下载 → TS 解复用(PAT/PMT/PES) → ADTS AAC → Helix AAC
//      解码 → PCM（支持 HE-AAC/SBR；PMT stream_type 0x0F=AAC 0x03/04=MP3）
//   3) PCM/L16 直通与 PC 中继路径不变（radio_manager.h）
// PCM 统一混单声道、按音量缩放后写入 DAC 环形缓冲（内置 DAC GPIO26）。
// 本文件由 radio_manager.h 在 radioHttpOpen() 之后包含（依赖其静态函数）。
// 解码器来源：sketch/libraries/libhelix（pschatzmann/arduino-libhelix, Helix codec）
// ============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include "MP3DecoderHelix.h"
#include "AACDecoderHelix.h"

// ---------------- 环形进料缓冲（压缩码流 → 解码器） ----------------
// v2（radio-esp32-kit 同步）：块 memcpy 替代逐字节搬运（playbook #10），
// 容量不要求 2 的幂（无 PSRAM 的 48KB / 回退 32KB 都能用），索引用 32 位单调
// 递增 + 取模寻址（溢出前归零，6 天连续播才会碰到）。
// MP3 环缓冲在 radioWorkerStart() 里按内存规划动态分配（有 PSRAM 512KB /
// 无 PSRAM 48KB / 回退 32KB）；AAC 环沿用静态 32KB（HLS 路径专用）。
struct DecRing {
  uint8_t* b;
  size_t cap;
  size_t h, t;                            // [t,h) 为占用区间（单调递增）
  DecRing(uint8_t* buf = nullptr, size_t size = 0) : b(buf), cap(size), h(0), t(0) {}
  void bind(uint8_t* buf, size_t size) { b = buf; cap = size; h = t = 0; }
  bool ready() const { return b && cap; }
  void reset() { h = t = 0; }
  size_t avail() const { return h - t; }
  void push(const uint8_t* d, size_t n) { // 满则丢新数据（等解码消化）
    if (!b || !cap) return;
    size_t free_ = cap - (h - t);
    if (n > free_) n = free_;
    if (!n) return;
    size_t off = h % cap;
    size_t first = cap - off;
    if (first > n) first = n;
    memcpy(b + off, d, first);
    if (n > first) memcpy(b, d + first, n - first);
    h += n;
  }
  size_t peek(uint8_t* out, size_t n) {
    if (!b || !cap) return 0;
    size_t a = h - t;
    if (n > a) n = a;
    if (!n) return 0;
    size_t off = t % cap;
    size_t first = cap - off;
    if (first > n) first = n;
    memcpy(out, b + off, first);
    if (n > first) memcpy(out + first, b, n - first);
    return n;
  }
  void drop(size_t n) {
    t += n;
    if (t >= h) { t = h = 0; }             // 空了直接归零，避免无限增长
    else if (t > 0x40000000u) { h -= t; t = 0; }  // 防溢出：定期左移坐标系
  }
};
// v1.7.31：32KB AAC ring 改为按需分配。默认台表全是 MP3，这块静态 32KB 长期白占，
//   正是 8-bit 池碎片化的元凶之一。仅 HLS/AAC 台（用户自加）播放时申请，退出即归还。
static uint8_t* aacRingBuf = nullptr;
static DecRing decMp3Ring;                  // radioWorkerStart() 动态绑定（48KB/512KB）
static DecRing decAacRing;                  // decStartAac() 时 bind()
static bool decAacRingEnsure() {
  if (decAacRing.ready()) return true;
  uint8_t* p = (uint8_t*)heap_caps_malloc(32768, MALLOC_CAP_8BIT);
  if (!p) { dlogf("[DEC] AAC ring alloc FAIL (need 32KB contiguous)"); return false; }
  aacRingBuf = p;
  decAacRing.bind(p, 32768);
  return true;
}
static void decAacRingRelease() {
  if (aacRingBuf) { heap_caps_free(aacRingBuf); aacRingBuf = nullptr; }
  decAacRing.bind(nullptr, 0);
}

// ---------------- 解码器与回调 ----------------
static libhelix::MP3DecoderHelix decMp3;
static libhelix::AACDecoderHelix decAac;
static bool decMp3On = false, decAacOn = false;
static volatile uint32_t decFirstFrameMs = 0;   // worker 写 / loop(HLS看护) 读
static int decRate = 0, decChans = 0;
static uint32_t decInBytes = 0, decFedBytes = 0;  // 送入 ring / 解码器实际消费

static void decApplyRate(int rate, int chans) {
  if (rate <= 0 || (rate == decRate && chans == decChans)) return;
  decRate = rate; decChans = chans;
  dacSetRate(rate);                          // DAC 定时器按流速率重配
  radioHlsInfoSet(String(chans == 1 ? "MONO " : "STEREO ") + rate + "Hz");
  dlogf("[DEC] rate=%d ch=%d", rate, chans);
}

static void decPush(const int16_t* s, size_t samps, int chans) {
  if (!radioAudioOK || !s || samps == 0) return;
  if (chans >= 2) {
    size_t frames = samps / 2;
    for (size_t i = 0; i < frames; i++) {
      int32_t mix = ((int32_t)s[i * 2] + (int32_t)s[i * 2 + 1]) / 2;
      dacPushSample(mix * radioVolume / 100);
    }
  } else {
    for (size_t i = 0; i < samps; i++) dacPushSample((int32_t)s[i] * radioVolume / 100);
  }
}

static void decOnMp3(MP3FrameInfo& info, short* pcm, size_t samps, void*) {
  decApplyRate(info.samprate, info.nChans);
  if (!decFirstFrameMs) {
    decFirstFrameMs = millis();
    radioRetry = 0;                        // 数据恢复：重连计数清零
    radioAudioBegin();                    // 首帧才开 DAC/功放：避免选台瞬间电流冲击（USB 掉线）与空转 underrun
    radioState = RADIO_PLAYING;              // 真正出声了
    dlogf("[DEC] MP3 first frame -> PLAYING");
  }
  decPush(pcm, samps, info.nChans);
}

static void decOnAac(_AACFrameInfo& info, short* pcm, size_t samps, void*) {
  decApplyRate(info.sampRateOut, info.nChans);
  if (!decFirstFrameMs) {
    decFirstFrameMs = millis();
    radioRetry = 0;
    radioAudioBegin();                    // 首帧才开 DAC/功放
    radioState = RADIO_PLAYING;
    dlogf("[DEC] AAC first frame -> PLAYING");
  }
  decPush(pcm, samps, info.nChans);
}

static void decFeed(libhelix::CommonHelix& dec, DecRing& r) {
  if (!r.ready()) return;
  static uint8_t tmp[1024];
  // v1.7.34：按需填充——DAC 输出环水位 >=80% 立即停，剩余 MP3 留在输入环(≈2s)
  //   作为主 jitter buffer。每趟 worker 循环都会调用本函数（含网络断流时），
  //   故输出环一旦被 ISR 消费到 80% 以下就会立刻补解，断流期间靠存粮续播。
  //   v1.7.33 旧版「等 8 tick 后强制解」会在突发时解出 >8ms 的 PCM，超出部分
  //   被 dacPushSample 满则丢弃 → 波形断口 → 沙哑爆音，已废弃。
  while (r.avail()) {
    // v1.7.38：70% 停（≈520ms 存量），比原 60% 更厚，扛住网络抖动。
    //   留 30%(≈9.8KB) 余量，足够容纳一次 1024B 解码峰值 PCM(≈5.6KB，降混 mono 8bit)。
    if (dacRingUsed() * 10 >= DAC_RING * 7) break;
    size_t n = r.peek(tmp, sizeof(tmp));
    size_t w = dec.write(tmp, n);            // 返回实际摄入量
    if (w == 0) break;                       // 缓冲满/待更多数据
    decFedBytes += w;
    r.drop(w);
  }
}

// v1.7.19 根因修复：MP3 解码器改为「开机预热 + 常驻」。
// 旧逻辑每次 tune 才 decMp3.begin()、radioStop 又 decStopAll()→end()，在已经
// 碎片化的运行时堆上反复申请 ~32KB 连续块；实机 largest=31732 卡在需求边界，
// begin() 时好时坏 → low mem → worker 直接 return → beat=0 → 没声音/连不上台。
// 修复：开机堆最干净（~196KB）时预热一次，buffer 常驻；切台/停止只 reset 状态，
// 不再 end()/begin()。已被实机 [BOOT] heap=196088 / largest=31732 证据链确认。
static bool decMp3Warmup() {
  if (decMp3On) return true;
  if (!decMp3.begin()) {
    dlogf("[DEC] MP3 warmup FAILED heap=%lu largest=%u",
          (unsigned long)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return false;
  }
  decMp3On = true;
  decMp3.setDataCallback(decOnMp3);   // 回调只注册一次，常驻
  dlogf("[DEC] MP3 warmup OK (resident) heap=%lu", (unsigned long)ESP.getFreeHeap());
  return true;
}

static void decStartMp3() {
  if (decMp3On) { decFirstFrameMs = 0; return; }   // 已常驻：只需重置首帧计时
  if (!decMp3Warmup()) { radioState = RADIO_ERROR; return; }
  decFirstFrameMs = 0;
}
static void decStartAac() {
  if (decAacOn) return;
  if (!decAacRingEnsure()) { radioState = RADIO_ERROR; return; }
  if (!decAac.begin()) { dlogf("[DEC] AAC begin FAILED (heap?)"); radioState = RADIO_ERROR; return; }
  decAacOn = true; decFirstFrameMs = 0;
  decAac.setDataCallback(decOnAac);
  dlogf("[DEC] AAC decoder begin");
}
static void hlsReset();   // 定义在文件末（HLS 状态机区）

// PCM 直通路径专用：确实需要让出 MP3 解码器那 ~32KB 时调用（PC 中继，极少用）。
// 释放后下次 MP3 播放会走 decStartMp3()→decMp3Warmup() 在当时的堆上重新申请。
static void decMp3Release() {
  if (decMp3On) { decMp3On = false; decMp3.end(); }
}

static void decStopAll() {
  // v1.7.19：MP3 解码器常驻，不再 end()——避免运行时碎片堆上反复分配失败。
  // 只重置解码器内部同步状态（通过 end/begin 之外的方式：reset 环 + 首帧计时）。
  // MP3 解码器内部状态由下一次 write 的首帧自动重新同步（Helix 支持流中寻同步字）。
  if (decAacOn) { decAacOn = false; decAac.end(); }   // AAC 较大，仍按需分配/释放
  decAacRingRelease();                               // v1.7.31：及时归还 32KB，避免挤占 MP3 路径
  decFirstFrameMs = 0; decRate = 0; decChans = 0;
  decMp3Ring.reset();
  hlsReset();
}

// ---------------- MPEG-TS 解复用（音频-only 直播流） ----------------
static uint8_t tsPkt[188];
static int tsLen = 0;
static int tsPmtPid = -1, tsAudPid = -1;
static uint8_t hlsCodec = 0;                 // 0=未知 1=AAC(ADTS) 2=MP3
static int lastAudPid = -2;                  // PMT 日志节流（pid 变化才打印）
static uint8_t pesBuf[672];
static int pesLen = 0;
static bool pesActive = false;

static void tsPesReset() { pesActive = false; pesLen = 0; }

static void tsOut(const uint8_t* d, int n) {
  if (n <= 0) return;
  decInBytes += n;
  if (hlsCodec == 1) { decAacRing.push(d, n); decFeed(decAac, decAacRing); }
  else if (hlsCodec == 2) { decMp3Ring.push(d, n); decFeed(decMp3, decMp3Ring); }
}

static void tsPesPayload(const uint8_t* p, int n) {
  while (n > 0) {
    if (!pesActive) {
      // PES 头逐包积累（9B 基础头 + pesBuf[8] 的可选字段），凑齐前不丢后续字节
      int need = (pesLen >= 9) ? 9 + pesBuf[8] : 9;
      int cp = need - pesLen; if (cp > n) cp = n;
      memcpy(pesBuf + pesLen, p, cp);
      pesLen += cp; p += cp; n -= cp;
      if (pesLen >= 9) {
        uint8_t sid = pesBuf[3];
        if (sid < 0xBC || sid > 0xDF) { tsPesReset(); return; }  // 非音视频流
        need = 9 + pesBuf[8];
      }
      if (pesLen < need) return;          // 头未凑齐：等下一个同 PID 包继续积累
      pesActive = true;
      if (pesLen > need) tsOut(pesBuf + need, pesLen - need);
    } else {
      tsOut(p, n);
      n = 0;
    }
  }
}

static void tsSection(const uint8_t* p, int n, int pid) {
  if (n < 12) return;   // PAT/PMT 头至少需要 12 字节
  int ptr = p[0]; p += 1 + ptr; n -= 1 + ptr;
  if (n < 8) return;
  uint8_t tid = p[0];
  int slen = ((p[1] & 0x0F) << 8) | p[2];
  if (slen > n - 3) slen = n - 3;
  if (tid == 0x00 && pid == 0 && slen >= 9) {          // PAT
    int cnt = (slen - 5 - 4) / 4;
    const uint8_t* q = p + 8;
    for (int i = 0; i < cnt; i++) {
      int prog = (q[0] << 8) | q[1];
      int pmtPid = ((q[2] & 0x1F) << 8) | q[3];
      if (prog != 0 && pmtPid != 0) { tsPmtPid = pmtPid; break; }
      q += 4;
    }
  } else if (tid == 0x02 && pid == tsPmtPid && slen >= 12) {  // PMT
    int pilen = ((p[10] & 0x0F) << 8) | p[11];
    int off = 12 + pilen, end = 3 + slen - 4;
    while (off + 5 <= end) {
      uint8_t st = p[off];
      int epid = ((p[off + 1] & 0x1F) << 8) | p[off + 2];
      int eslen = ((p[off + 3] & 0x0F) << 8) | p[off + 4];
      off += 5 + eslen;
      if (st == 0x0F && tsAudPid < 0) { tsAudPid = epid; hlsCodec = 1; }       // AAC ADTS
      else if ((st == 0x03 || st == 0x04) && tsAudPid < 0) { tsAudPid = epid; hlsCodec = 2; } // MP3
    }
    if (tsAudPid >= 0) {
      if (tsAudPid != lastAudPid) {
        lastAudPid = tsAudPid;
        dlogf("[DEC] PMT audio pid=%d codec=%s", tsAudPid,
              hlsCodec == 1 ? "AAC" : (hlsCodec == 2 ? "MP3" : "?"));
      }
      if (hlsCodec == 1) decStartAac();
      else if (hlsCodec == 2) decStartMp3();
    }
  }
}

static void tsDemux(const uint8_t* d, int n) {
  for (int i = 0; i < n; i++) {
    if (tsLen == 0) {
      if (d[i] != 0x47) continue;            // 重新找包同步
      tsPkt[0] = 0x47; tsLen = 1;
      continue;
    }
    tsPkt[tsLen++] = d[i];
    if (tsLen < 188) continue;
    tsLen = 0;
    if (tsPkt[1] & 0x80) continue;           // 传输错误指示
    int pid = ((tsPkt[1] & 0x1F) << 8) | tsPkt[2];
    int pusi = tsPkt[1] & 0x40;
    int afc = (tsPkt[3] >> 4) & 3;
    if (!(afc & 1)) continue;                // 无 payload
    int off = 4;
    if (afc & 2) off += 1 + tsPkt[4];        // 跳过自适应字段
    if (off >= 188) continue;
    const uint8_t* pl = tsPkt + off;
    int pn = 188 - off;
    if (pid == 0x0000) tsSection(pl, pn, 0);
    else if (pid == tsPmtPid) tsSection(pl, pn, pid);
    else if (pid == tsAudPid) {
      if (pusi) { tsPesReset(); tsPesPayload(pl, pn); }
      else if (pesActive || pesLen > 0) tsPesPayload(pl, pn);  // 头跨包时继续积累
    }
  }
}

// ---------------- HLS 拉流状态机 ----------------
enum HlsPhase { HLS_IDLE = 0, HLS_MASTER, HLS_MEDIA, HLS_SEG_OPEN, HLS_SEG_BODY, HLS_RETRY };
static HlsPhase hlsPhase = HLS_IDLE;
static String hlsUrl = "";                   // 主/媒体清单 URL
static String hlsMasterUrl = "";             // 原始主清单（变体 token 过期时重取）
static uint8_t hlsWaiting = 0;               // 媒体清单连续无新段次数
static uint64_t hlsSeq = 0;                  // 已消费的最后一个 media sequence
static bool hlsSeqValid = false;
static WiFiClient hlsCli;
static WiFiClient hlsNextCli;              // 预连的下一段（无缝切换）
static bool hlsNextOpen = false;
static String hlsSeg[6];
static uint64_t hlsSegSeq[6];
static int hlsSegN = 0, hlsSegPos = 0;
static bool hlsPrefetched = false;         // 当前段是否已预拉过清单
static uint32_t hlsWaitMs = 0;
static uint32_t hlsSegBytes = 0;              // 当前分片已下载字节

static void hlsReset() {
  hlsPhase = HLS_IDLE;
  hlsUrl = "";
  hlsMasterUrl = "";
  hlsWaiting = 0;
  hlsSeq = 0; hlsSeqValid = false;
  if (hlsCli) hlsCli.stop();
  hlsCli = WiFiClient();
  if (hlsNextCli) hlsNextCli.stop();
  hlsNextCli = WiFiClient();
  hlsNextOpen = false;
  hlsSegN = hlsSegPos = 0;
  tsPmtPid = -1; tsAudPid = -1; hlsCodec = 0; lastAudPid = -2;
  tsLen = 0; tsPesReset();
}

static void hlsFail(const char* where) {
  dlogf("[HLS] fail @%s (%s)", where, radioHlsInfo.c_str());
  radioHlsInfoSet("err:" + String(where));
  hlsPhase = HLS_RETRY;
  hlsWaitMs = millis() + 4000;
}

// 相对引用 → 绝对 URL（http only）
static String hlsResolve(const String& base, String ref) {
  ref.trim();
  if (ref.startsWith("http://") || ref.startsWith("https://")) return ref;
  int sc = base.indexOf("://");
  if (sc < 0) return ref;
  int slash = base.indexOf('/', sc + 3);
  if (ref.startsWith("/")) return base.substring(0, slash < 0 ? (int)base.length() : slash) + ref;
  int last = base.lastIndexOf('/');
  return base.substring(0, last < 0 ? (int)base.length() : last + 1) + ref;
}

static String hlsReadAll(WiFiClient& c, int maxLen, int timeoutMs) {
  String body; body.reserve(maxLen < 512 ? 512 : maxLen);
  unsigned long t0 = millis();
  while ((c.connected() || c.available()) && millis() - t0 < (unsigned)timeoutMs && body.length() < maxLen) {
    if (!c.available()) { delay(2); continue; }
    int ch = c.read();
    if (ch < 0) { delay(2); continue; }        // 读失败也让出，不追加垃圾字节
    body += (char)ch;
  }
  return body;
}

// 媒体清单：EXT-X-MEDIA-SEQUENCE 起点 + EXTINF/URL 对 → 入队尚未消费的段
static bool hlsParseMedia(const String& body) {
  int ms = body.indexOf("#EXT-X-MEDIA-SEQUENCE:");
  uint64_t seq = 0;
  if (ms >= 0) seq = strtoull(body.substring(ms + 22).c_str(), nullptr, 10);
  int p = 0;
  bool queued = false;
  while ((p = body.indexOf("#EXTINF", p)) >= 0) {
    int nl = body.indexOf('\n', p);
    if (nl < 0) break;
    int nl2 = body.indexOf('\n', nl + 1);
    String u = body.substring(nl + 1, nl2 > 0 ? nl2 : body.length());
    u.trim();
    p = nl2 > 0 ? nl2 : body.length();
    if (u.length() == 0 || u[0] == '#') continue;
    if (hlsSeqValid && seq < hlsSeq) { seq++; continue; }   // 已消费的旧段
    for (int i = 0; i < hlsSegN; i++)                        // 队列去重（next: 统一 seq++）
      if (hlsSeg[i] == u) goto next;
    if (hlsSegN < 6) { hlsSeg[hlsSegN] = u; hlsSegSeq[hlsSegN] = seq; hlsSegN++; queued = true; }
  next:
    seq++;
  }
  if (!hlsSeqValid && hlsSegN > 0) {
    // 直播冷启动：丢弃积压，保留最新 2 段（当前播一段 + 预连下一段）
    if (hlsSegN >= 2) {
      hlsSeg[0] = hlsSeg[hlsSegN - 2]; hlsSegSeq[0] = hlsSegSeq[hlsSegN - 2];
      hlsSeg[1] = hlsSeg[hlsSegN - 1]; hlsSegSeq[1] = hlsSegSeq[hlsSegN - 1];
      hlsSegN = 2;
    } else {
      hlsSeg[0] = hlsSeg[hlsSegN - 1];
      hlsSegSeq[0] = hlsSegSeq[hlsSegN - 1];
      hlsSegN = 1;
    }
  }
  if (queued || hlsSegN > 0) { hlsSeqValid = true; return true; }
  return false;
}

static void hlsStep() {
  switch (hlsPhase) {
    case HLS_IDLE:
      return;

    case HLS_RETRY:
      if ((int32_t)(millis() - hlsWaitMs) < 0) return;
      hlsUrl = hlsMasterUrl.length() ? hlsMasterUrl : hlsUrl;  // 变体 token 可能过期，回主清单重取
      hlsPhase = HLS_MASTER;
      // fallthrough

    case HLS_MASTER: {
      radioHlsInfoSet("linking");
      WiFiClient c;
      if (!radioHttpOpen(c, hlsUrl, 2500)) { c.stop(); hlsFail("master"); return; }
      String body = hlsReadAll(c, 2048, 3000);
      c.stop();
      if (body.indexOf("#EXT-X-TARGETDURATION") >= 0 || body.indexOf("#EXTINF") >= 0) {
        hlsPhase = HLS_MEDIA;
        if (!hlsParseMedia(body)) hlsWaitMs = millis() + 1000;
        else dlogf("[HLS] media-direct segs=%d", hlsSegN);
        break;
      }
      int vi = body.indexOf("#EXT-X-STREAM-INF");
      if (vi < 0) { hlsFail("no media"); return; }
      int nl = body.indexOf('\n', vi);
      int nl2 = body.indexOf('\n', nl + 1);
      String v = body.substring(nl + 1, nl2 > 0 ? nl2 : body.length());
      v.trim();
      int bw = body.indexOf("BANDWIDTH=", vi);
      if (bw >= 0) {
        String num = "";
        int e = bw + 10;
        while (e < (int)body.length() && isDigit(body[e])) num += body[e++];
        radioHlsInfoSet("HLS " + String(num.toInt() / 1000) + "k");
      }
      hlsUrl = hlsResolve(hlsUrl, v);
      dlogf("[HLS] variant %s... bw=%dk", hlsUrl.substring(0, 72).c_str(), bw >= 0 ? (int)(body.substring(bw + 10, bw + 20).toInt() / 1000) : 0);
      hlsPhase = HLS_MEDIA;
      break;
    }

    case HLS_MEDIA: {
      if (hlsSegN > hlsSegPos) { hlsPhase = HLS_SEG_OPEN; break; }
      if (hlsWaitMs && (int32_t)(millis() - hlsWaitMs) < 0) return;
      hlsWaitMs = 0;
      WiFiClient c;
      if (!radioHttpOpen(c, hlsUrl, 2500)) { c.stop(); hlsFail("media"); return; }
      String body = hlsReadAll(c, 4096, 3000);
      c.stop();
      hlsSegN = hlsSegPos = 0;
      if (!hlsParseMedia(body)) {
        radioHlsInfoSet("waiting");
        hlsWaitMs = millis() + 1000;         // 无新段：1s 后重拉清单
        if (++hlsWaiting >= 3 && hlsMasterUrl.length()) {   // 连续无段：变体 token 过期，回主清单
          dlogf("[HLS] waiting x3 -> refetch master");
          hlsWaiting = 0;
          hlsUrl = hlsMasterUrl;
          hlsPhase = HLS_MASTER;
        }
      } else {
        hlsWaiting = 0;
        dlogf("[HLS] media segs=%d", hlsSegN);
      }
      break;
    }

    case HLS_SEG_OPEN: {
      String u = hlsResolve(hlsUrl, hlsSeg[hlsSegPos]);
      hlsCli.stop();
      hlsCli = WiFiClient();
      if (!radioHttpOpen(hlsCli, u, 2500)) { hlsCli.stop(); hlsFail("segment"); return; }
      hlsSegBytes = 0;
      hlsPhase = HLS_SEG_BODY;
      break;
    }

    case HLS_SEG_BODY: {
      uint8_t buf[2048];
      int avail = hlsCli.available();
      if (avail > 0) {
        int want = avail > (int)sizeof(buf) ? (int)sizeof(buf) : avail;
        int got = hlsCli.read(buf, want);
        if (got > 0) {
          radioBytes += got;
          hlsSegBytes += got;
          tsDemux(buf, got);
        }
      } else if (!hlsCli.connected()) {
        hlsCli.stop();
        dlogf("[HLS] seg done seq=%u bytes=%u in=%u fed=%u ring=%u", (unsigned)hlsSegSeq[hlsSegPos], (unsigned)hlsSegBytes, (unsigned)decInBytes, (unsigned)decFedBytes, (unsigned)decAacRing.avail());
        hlsSeq = hlsSegSeq[hlsSegPos] + 1;   // 该段消费完成
        hlsSegPos++;
        hlsPrefetched = false;
        if (hlsNextOpen) {                   // 预连段就绪：无缝切换，不回 MEDIA
          hlsCli = hlsNextCli;
          hlsNextCli = WiFiClient();
          hlsNextOpen = false;
          hlsSegBytes = 0;
          dlogf("[HLS] seamless switch");
          // 保持 HLS_SEG_BODY，继续读新段
        } else if (hlsSegPos < hlsSegN) {
          hlsSegBytes = 0;
          hlsPhase = HLS_SEG_OPEN;           // 队列还有段，直接开
        } else {
          hlsSegN = hlsSegPos = 0;
          hlsWaitMs = millis() + 100;
          hlsPhase = HLS_MEDIA;
        }
        break;
      }
      // 段过半且队列将尽：提前拉清单补队列（此刻剩余数据+缓冲足够垫住同步阻塞）
      if (!hlsPrefetched && hlsWaitMs == 0 && hlsSegBytes >= 150000 && hlsSegPos + 1 >= hlsSegN) {
        hlsPrefetched = true;
        WiFiClient c;
        if (radioHttpOpen(c, hlsUrl, 2500)) {
          String body = hlsReadAll(c, 4096, 2500);
          c.stop();
          int before = hlsSegN;
          hlsParseMedia(body);               // 追加入队（去重+seq 过滤已有）
          if (hlsSegN > before) dlogf("[HLS] prefill +%d", hlsSegN - before);
        } else {
          c.stop();
        }
      }
      // 段播到 ~75% 且队列有下一段时提前建连（建连阻塞由剩余数据+缓冲垫住）
      if (!hlsNextOpen && hlsSegPos + 1 < hlsSegN && hlsSegBytes >= 200000) {
        String u = hlsResolve(hlsUrl, hlsSeg[hlsSegPos + 1]);
        hlsNextCli.stop();
        hlsNextCli = WiFiClient();
        if (radioHttpOpen(hlsNextCli, u, 2500)) {
          hlsNextOpen = true;
          dlogf("[HLS] prefetch next connected");
        } else {
          hlsNextCli.stop();                 // 预连失败不致命：下次重试
        }
      }
      break;
    }
  }
}

static void hlsStart(const String& url) {
  hlsReset();
  hlsUrl = url;
  hlsMasterUrl = url;
  hlsPhase = HLS_MASTER;
}
