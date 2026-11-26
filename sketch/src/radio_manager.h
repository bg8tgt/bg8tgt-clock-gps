#pragma once
// ============================================================================
// radio_manager.h — 网络收音机 v5（radio-esp32-kit 移植：常驻播放任务 + 大缓冲）
// ----------------------------------------------------------------------------
//   1) ICY/HTTP MP3 流 → Helix MP3 解码 → 内置 DAC 出声
//      —— 由常驻 radioPlay 任务（核1/优先级6）拉流解码，不再与 UI 刷新抢 loop
//   2) HLS(m3u8) → 分片下载 → TS 解复用 → AAC/MP3 解码（沿用 loop 状态机）
//   3) PCM/L16 直通 + PC 中继（tcp/8099，备用通路，仍保留）
// 卡顿修复（radio-esp32-kit docs/01-stutter-playbook.md 对齐）：
//   #1  WiFi.setSleep(false)（main.cpp 已有，wifiConnect 重连后补设）
//   #3  播放任务优先级 6、双核绑核 1、常驻不复建（防堆碎片）
//   #5  无 PSRAM 用 48KB 网络环（有 PSRAM 512KB），逐级回退 32KB
//   #6  开播预缓冲 20KB（≤ring 45%，3s 超时兜底）
//   #9  音量变化只写一个 int，不再整表写 NVS
//   #10 单次网络读 1KB + 环形缓冲块 memcpy
//   +   修复 icy-metaint 解析错位（substring(11)→(12)）：元数据此前从未剥离，
//       元数据块直接灌进 MP3 解码器造成规律性杂音/卡顿
//   +   HTTP 状态行校验（非 200 不再当音频喂解码器）
// 电台表：默认 130 个实测可用源（radio-esp32-kit stations.csv / web_radio.h 同步），
//         只存 flash；NVS 仅在用户编辑后存整表 blob（ver=7）。
// 解码管线见 radio_decoder.h；解码器库：sketch/libraries/libhelix（Helix codec）
// ============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>    // 网络连接（v1.7.20 DNS 直查改用 lwIP 原生 socket，见下）
#include <lwip/sockets.h>  // v1.7.20：TCP DNS 兜底直查用 lwIP 原生 socket
#include "lwip/dns.h"      // v1.7.20：dns_clear_cache() 清投毒负缓存
#include "lwip/ip_addr.h"  // v1.7.21：ipaddr_ntoa(dns_getserver(n)) 打印 DNS 服务器槽
#include "WiFiClientSecure.h"
#include <WiFiServer.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "ESP_I2S.h"

// ============================================================================

// ---------------- 诊断日志环形缓冲（USB 串口不稳时用 /api/log 远程看） ----------------
#define DLOG_LINES 48
#define DLOG_LEN   112
static char dlogBuf[DLOG_LINES][DLOG_LEN];
static volatile int dlogHead = 0, dlogCount = 0;
static void dlogf(const char* fmt, ...) {
  char line[DLOG_LEN];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  strncpy(dlogBuf[dlogHead], line, DLOG_LEN - 1);
  dlogBuf[dlogHead][DLOG_LEN - 1] = 0;
  dlogHead = (dlogHead + 1) % DLOG_LINES;
  if (dlogCount < DLOG_LINES) dlogCount++;
  Serial.println(line);
}

#define RADIO_I2S_BCLK 18
#define RADIO_I2S_LRCK 19
#define RADIO_I2S_DOUT 23
#define RADIO_MAX_STATIONS 160      // 130 内置实测台 + 用户扩充余量
#define RADIO_PCM_PORT 8099
#define RADIO_I2S_ENABLE 1

// 播放任务绑核：双核绑核 1（核 0 是 WiFi/lwIP/Arduino loop），单核只能 0。
//   v1.7.22 曾实验绑核 0（怀疑跨核 socket 问题），实机证明无效 → 恢复核 1。
// v1.7.35：worker 从 core1 移到 core0。实机症状：界面严重卡顿 / 触摸迟钝 / 整屏刷新卡。
//   根因：worker(core1,prio6) 与 Arduino loop(core1,prio1) 同核，解码时持续抢占 loop，
//   触摸 8ms 采样与 TFT 整屏刷新(~15ms@80MHz)被饿死；DAC 44.1kHz ISR 也在 core1 反复打断。
//   ESP32 双核标准分工是 core0 网络 / core1 应用，worker 与 WiFi/lwIP 同核后，core1 只剩 UI。
#define RADIO_PLAY_CORE 0
#define RADIO_PLAY_STACK 8192       // v1.7.31：实机 hwm=12232/16384（最多只用 4152B），减半仍留 4KB 余量；省 8KB heap
#define RADIO_PLAY_PRIO 6

enum {
  RADIO_OFF = 0,
  RADIO_CONNECTING,
  RADIO_PLAYING,
  RADIO_NODEC,       // 已连通但没有解码器
  RADIO_HLS,         // HLS 清单已解析
  RADIO_PCM_LINK,
  RADIO_ERROR
};

enum { RS_ICY = 0, RS_HLS = 1, RS_PCM = 2 };

struct RadioStation {
  String name;
  String url;
};

RadioStation radioStations[RADIO_MAX_STATIONS];
uint8_t radioKind[RADIO_MAX_STATIONS];
int radioCount = 0;
int radioIndex = 0;

// ---------------- 电台分组（列表排序 + UI 组标签） ----------------
// 0=中央级 1=云南本地 2=其他省台 3=地方城市 4=网络/国际
// 用台名推断而非额外存字段：默认表、NVS 自定义表、新增台三种来源都能自动归组，
// 也不影响 radioSave() 的 blob 格式（仍是 name\nurl\n）。
static uint8_t radioGroupOfName(const String& n) {
  if (n.indexOf("中国之声") >= 0 || n.indexOf("国际新闻广播") >= 0) return 0;
  if (n.startsWith("云南") || n.startsWith("昆明")) return 1;
  if (n.indexOf("Paradise") >= 0) return 4;
  static const char* city[] = {
    "广州", "深圳", "珠海", "鹤山", "潮州", "惠州", "怀集", "湖州", "无锡", "常州",
    "温州", "宁波", "青岛", "济南", "潍坊", "襄阳", "郑州", "西安", "长沙", "太原",
    "沈阳", "武汉", "金鹰", "东广"
  };
  for (uint8_t i = 0; i < sizeof(city) / sizeof(city[0]); i++)
    if (n.startsWith(city[i])) return 3;
  static const char* prov[] = {
    "北京", "上海", "天津", "重庆", "河北", "河南", "山东", "山西", "陕西", "辽宁",
    "吉林", "黑龙江", "龙广", "江苏", "浙江", "安徽", "福建", "江西", "湖北", "楚天",
    "湖南", "广东", "广西", "海南", "四川", "贵州", "青海", "宁夏", "新疆", "内蒙古",
    "西藏", "甘肃", "两广"
  };
  for (uint8_t i = 0; i < sizeof(prov) / sizeof(prov[0]); i++)
    if (n.startsWith(prov[i])) return 2;
  return 3;
}

// 组名（中文，字模已在 cjk_font.h 收录：中央/云南/省/地方/网络）
static const char* radioGroupLabel(uint8_t g) {
  switch (g) {
    case 0: return "中央台";
    case 1: return "云南台";
    case 2: return "省台";
    case 4: return "网络台";
    default: return "地方台";
  }
}

// 稳定分组排序：确保任何来源的电台表都按「中央 → 云南 → 省台 → 地方」排列。
// 只在加载/增删电台时调用（130 台冒泡约几毫秒，不进热路径）。
static void radioSortByGroup() {
  for (int i = 1; i < radioCount; i++) {
    RadioStation st = radioStations[i];
    uint8_t kg = radioKind[i];
    uint8_t g = radioGroupOfName(st.name);
    int j = i - 1;
    while (j >= 0 && radioGroupOfName(radioStations[j].name) > g) {
      radioStations[j + 1] = radioStations[j];
      radioKind[j + 1] = radioKind[j];
      j--;
    }
    radioStations[j + 1] = st;
    radioKind[j + 1] = kg;
  }
}
volatile int radioState = RADIO_OFF;
int radioVolume = 70;
String radioTitle = "";
String radioHlsInfo = "";
int radioKbps = 0;
volatile int radioBufPct = 0;
volatile unsigned long radioBytes = 0;   // worker 写 / loop 每秒清零算码率
unsigned long radioBps = 0;
bool radioAudioOK = false;

// ---------------- 跨任务文本（worker 写 / loop 读）----------------
// radioTitle / radioHlsInfo 是 String（堆对象），worker 直接赋值会与 loop 侧的读取
// （radio_view / main.cpp 串口日志 / web）竞争，撕裂的指针可致堆损坏 → panic 重启。
// 改为：任意任务写固定 char 缓冲（临界区内拷贝 + 版本号），只有 loop 任务把它落到 String；
// loop 任务自己调用 setter 时立即生效，worker 调用时由 radioLoop() 下一圈应用。
static char radioTitleRaw[72];
static char radioHlsRaw[40];
static volatile uint8_t radioTitleVer = 0, radioTitleApplied = 0;
static volatile uint8_t radioHlsVer = 0, radioHlsApplied = 0;
static portMUX_TYPE radioTextMux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t radioLoopTaskH = nullptr;

static void radioTextApply() {
  if (!radioLoopTaskH || xTaskGetCurrentTaskHandle() != radioLoopTaskH) return;  // 只允许 loop 任务触碰 String
  bool tDirty, hDirty;
  char tb[sizeof(radioTitleRaw)], hb[sizeof(radioHlsRaw)];
  portENTER_CRITICAL(&radioTextMux);
  tDirty = (radioTitleVer != radioTitleApplied);
  hDirty = (radioHlsVer != radioHlsApplied);
  if (tDirty) memcpy(tb, radioTitleRaw, sizeof(tb));
  if (hDirty) memcpy(hb, radioHlsRaw, sizeof(hb));
  radioTitleApplied = radioTitleVer;
  radioHlsApplied = radioHlsVer;
  portEXIT_CRITICAL(&radioTextMux);
  if (tDirty) radioTitle = tb;
  if (hDirty) radioHlsInfo = hb;
}

static void radioTextSet(char* dst, uint8_t cap, const char* src, volatile uint8_t& ver) {
  portENTER_CRITICAL(&radioTextMux);
  if (src) { strncpy(dst, src, cap - 1); dst[cap - 1] = 0; } else dst[0] = 0;
  ver++;
  portEXIT_CRITICAL(&radioTextMux);
  radioTextApply();
}
static void radioTitleSet(const char* s) { radioTextSet(radioTitleRaw, sizeof(radioTitleRaw), s, radioTitleVer); }
static void radioTitleSet(const String& s) { radioTitleSet(s.c_str()); }
static void radioHlsInfoSet(const char* s) { radioTextSet(radioHlsRaw, sizeof(radioHlsRaw), s, radioHlsVer); }
static void radioHlsInfoSet(const String& s) { radioHlsInfoSet(s.c_str()); }

// ===== v1.7.27: LwipTcpClient —— 原生 lwIP socket 替代 WiFiClient =====
class LwipTcpClient : public Client {
  int fd = -1;
  uint32_t recvTimeoutMs = 1000;
  int peekByte = -1;                  // peek() 预读缓存
  bool doConnect(const IPAddress& ip, uint16_t port, int timeoutMs) {
    stop();
    unsigned long tSock = millis();
    fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { Serial.printf("[LWI] socket fail errno=%d\n", errno); return 0; }
    // ★ 用阻塞 connect —— 实机 rawsock 诊断证明阻塞 lwip_connect 稳定 51ms 成功；
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    uint8_t* ab = (uint8_t*)&sa.sin_addr.s_addr;
    ab[0] = ip[0]; ab[1] = ip[1]; ab[2] = ip[2]; ab[3] = ip[3];
    unsigned long tCon = millis();
    int rc = lwip_connect(fd, (struct sockaddr*)&sa, sizeof(sa));
    bool ok = (rc == 0);
    Serial.printf("[LWI] sock=%d sockCost=%lu connectCost=%lu rc=%d errno=%d\n",
                  fd, (unsigned long)(tCon - tSock), (unsigned long)(millis() - tCon), rc, errno);
    if (!ok) { stop(); return 0; }
    struct timeval rtv; rtv.tv_sec = recvTimeoutMs / 1000; rtv.tv_usec = (recvTimeoutMs % 1000) * 1000;
    lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    // v1.7.31：移除 SO_SNDTIMEO。实机对照铁证：loop 中 rawsock（不设此选项）
    //   write 96B 一次成功并收到 HTTP 200；worker 中设 1s 后 select 报可写，但
    //   lwip_write 返回 EAGAIN(11)。lwIP 的 SO_SNDTIMEO 走 netconn write_timeout，
    //   超时即 ERR_TIMEOUT→EAGAIN，把碎片化下的 pbuf 延迟分配误判为永久失败。
    //   改回 rawsock 已验证的选项组合。
    peekByte = -1;
    return 1;
  }
public:
  LwipTcpClient() = default;
  ~LwipTcpClient() override { stop(); }
  LwipTcpClient(const LwipTcpClient&) = delete;
  LwipTcpClient& operator=(const LwipTcpClient&) = delete;
  LwipTcpClient(LwipTcpClient&& o) noexcept : fd(o.fd), recvTimeoutMs(o.recvTimeoutMs), peekByte(o.peekByte) { o.fd = -1; }
  LwipTcpClient& operator=(LwipTcpClient&& o) noexcept {
    if (this != &o) { stop(); fd = o.fd; recvTimeoutMs = o.recvTimeoutMs; peekByte = o.peekByte; o.fd = -1; }
    return *this;
  }
  // Client 虚函数
  int connect(IPAddress ip, uint16_t port) override { return doConnect(ip, port, 3000) ? 1 : 0; }
  int connect(IPAddress ip, uint16_t port, uint32_t timeoutMs) { return doConnect(ip, port, (int)timeoutMs) ? 1 : 0; }
  int connect(const char*, uint16_t) override { return 0; }   // 本工程只用 IP 连接
  uint8_t connected() override {
    // ★ v1.7.22：只判断 fd 有效。不要在 getsockopt(SO_ERROR) 非零时返回 false——
    //   实机 connect 成功后 errno 会残留 128（非致命），若据此判断开，
    //   header 循环第一行就退出 → statusLine 空 → "bad status []" → 连上却无流。
    //   真正的断开由 read()<=0 / available()+recv 检测，header 循环另有 4s 超时兜底。
    return fd >= 0 ? 1 : 0;
  }
  operator bool() override { return fd >= 0; }
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    if (fd < 0) return 0;
    size_t done = 0;
    int wrRetry = 0;
    while (done < len) {
      // v1.7.30：先 select 等可写（2s 上限），避免 worker 里 lwip_write 无界阻塞
      fd_set wset; FD_ZERO(&wset); FD_SET(fd, &wset);
      struct timeval tv; tv.tv_sec = 2; tv.tv_usec = 0;
      int sr = lwip_select(fd + 1, nullptr, &wset, nullptr, &tv);
      if (sr <= 0) { dlogf("[LWI] write select timeout/exit fd=%d sr=%d errno=%d", fd, sr, errno); break; }
      int w = lwip_write(fd, data + done, len - done);
      if (w <= 0) {
        if (errno == EINTR) continue;
        // 8-bit 池瞬时紧张时 pbuf 分配会短暂失败；有界重试 5×20ms，不无界阻塞
        if ((errno == EAGAIN || errno == ENOMEM) && ++wrRetry <= 5) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        dlogf("[LWI] write fail w=%d errno=%d done=%u/%u retry=%d",
              w, errno, (unsigned)done, (unsigned)len, wrRetry);
        break;
      }
      done += w;
    }
    return done;
  }
  int available() override {
    if (fd < 0) return 0;
    if (peekByte >= 0) return 1;
    // ★ v1.7.28：DONTWAIT 探测在 worker 任务里恒 EAGAIN（实机 conn=1 avail=0 但
    //   loop 任务 rawsock 阻塞 read 能拿 268B）。改为阻塞 MSG_PEEK，靠 SO_RCVTIMEO
    //   限时，贴合 rawsock 已验证路径。头循环有 4s 总超时兜底，不会卡死。
    uint8_t probe[256];
    int r = lwip_recv(fd, probe, sizeof(probe), MSG_PEEK);   // 阻塞，SO_RCVTIMEO 限时
    if (r > 0) return r;
    return 0;
  }
  int read() override {
    if (peekByte >= 0) { int b = peekByte; peekByte = -1; return b; }
    if (fd < 0) return -1;
    uint8_t b;
    int r = lwip_recv(fd, &b, 1, 0);   // 阻塞，SO_RCVTIMEO 限时
    return r > 0 ? (int)b : -1;
  }
  int read(uint8_t* buf, size_t len) override {
    if (fd < 0) return -1;
    if (peekByte >= 0 && len > 0) { buf[0] = (uint8_t)peekByte; peekByte = -1;
      if (len == 1) return 1;
      int r2 = lwip_recv(fd, buf + 1, len - 1, 0);
      return r2 > 0 ? r2 + 1 : 1;
    }
    return lwip_recv(fd, buf, len, 0);   // 阻塞，SO_RCVTIMEO 限时
  }
  int peek() override {
    if (peekByte >= 0) return peekByte;
    uint8_t b;
    int r = lwip_recv(fd, &b, 1, MSG_PEEK);
    if (r > 0) { peekByte = b; return b; }
    return -1;
  }
  void flush() override { /* 原生 write 同步发出，无需 flush */ }
  void stop() override {
    if (fd < 0) return;
    // v1.7.27: SO_LINGER 在本 SDK 未编译(ENOPROTOOPT)，改用已编译的 SO_REUSEADDR 回收
    int one = 1; lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    lwip_close(fd);
    fd = -1; peekByte = -1;
  }
  // 附加接口（radioClient 用到）
  void setNoDelay(bool) { /* 忽略 */ }
  void setTimeout(uint32_t ms) {
    recvTimeoutMs = ms;
    if (fd >= 0) {
      struct timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
      lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
  }
  // Print 的 write(const char*) 等由基类提供；确保 String print 走 write
  size_t print(const String& s) { return write((const uint8_t*)s.c_str(), s.length()); }
};

static LwipTcpClient radioClient;   // v1.7.27: 原生socket，MSG_PEEK绕过FIONREAD(worker里恒0)
   // v1.7.22：回退 Arduino WiFiClient（原生 socket 实验在 worker 读路径失败）
static WiFiClientSecure radioTls;   // v1.7.14：https 流（出口对 80 明文大流量限速，改走 TLS/443）
static WiFiServer radioPcmServer(RADIO_PCM_PORT);
static WiFiClient radioPcmCli;
static bool radioPcmServerUp = false;
static I2SClass radioI2S;
static int radioMetaInt = 0;
static int radioIcyAudioLeft = 0;
static int radioIcyMetaLen = 0;
static char radioMetaBuf[256];
static int radioMetaBufLen = 0;
unsigned long radioLastBpsWin = 0;
static uint8_t radioKbpsHoldSec = 0;      // v1.7.37：码率平滑保持计数（见 radioLoop 统计窗口）
unsigned long radioTuneMs = 0; // 选台时刻（HLS 首帧超时判定 / 显示）
volatile int radioRetry = 0;            // worker 断流自动重连计数（首帧恢复后清零）

// ★ v1.7.22：ERROR 自动恢复看护（从 S3 工程移植）。
//   经典板原逻辑：断流重试 5 次耗尽 → 永久停在 RADIO_ERROR，只能靠用户手动按播放键/切台。
//   实机多次出现「连上后 6s 断流 → 重试耗尽 → ERROR 卡死」。这里记录进入 ERROR 的时刻，
//   radioLoop() 看护到停留超时且 worker 已空闲时，自动重连当前台（带退避，避免风暴）。
static unsigned long radioErrorSinceMs = 0;   // 进入 ERROR 的时刻（0 = 当前非 ERROR）
static int radioAutoRecoverCnt = 0;            // 连续自动恢复次数（成功播放后清零）
#define RADIO_ERROR_RECOVER_MS 12000UL         // ERROR 停留 12s 后自动重连（给手动操作留窗口）
#define RADIO_AUTO_RECOVER_MAX 5               // 连续自动恢复上限，超过则停手等待人工介入

static void radioAudioEnd();
static void decStopAll();               // 定义在 radio_decoder.h（radioHttpOpen 之后 include）
void radioWorkerStart();                // 分配缓冲 + 创建常驻任务（定义在 decoder 之后）

// ---------------- 音频输出配置（可在线修改，NVS 持久化） ----------------
// 输出模式：0 = 外部 I2S 功放；1 = 板载 DAC(GPIO26) + AUDIO_EN(GPIO4)  ← 本板默认
#define AUDIO_MODE_DAC 1
int audioMode = AUDIO_MODE_DAC;
int audioBclk = RADIO_I2S_BCLK;
int audioLrck = RADIO_I2S_LRCK;
int audioDout = RADIO_I2S_DOUT;
int audioRate = 44100;
int audioDacPin = 26;        // 手册：AUDIO_IN / DAC
int audioAmpPin = 4;         // 手册：AUDIO_EN（功放使能）
bool audioAmpHigh = true;
int audioDacRate = 22050;
bool audioEnabled = true;
volatile uint32_t audioUnderruns = 0;

// ---------------- DAC 输出（定时器 ISR + 环形缓冲，不阻塞主循环） ----------------
// v1.7.32：32KB（743ms @44.1kHz）。实机铁证：worker 连续 3 次 read 超时（~0.92s）
//   期间 DAC 满速空转 40623 次，音频被拉长成「慢放/卡顿」。8KB 仅 186ms 扛不住，
//   v1.7.31 误减到 4KB 更糟。输出环需覆盖 ≥0.9s 网络空窗。
//   全局 RAM 仅 25%（83KB/327KB），+24KB 静态无 pressure；MP3 解码器已常驻，
//   运行时不再申请大块，heap 仍够。head/tail 为 uint16_t，32768 索引安全。
#define DAC_RING 32768
// 开播水位：攒够 8KB（≈186ms @44.1kHz）才让 ISR 消费。低于此值时环只进不出，
//   避免「一开播就空转」——这是「第一句正常、之后沙哑」的直接原因。
#define DAC_PRIME 8192
static volatile uint8_t dacRing[DAC_RING];
static volatile uint16_t dacHead = 0, dacTail = 0;
static hw_timer_t* dacTimer = nullptr;
static bool dacRunning = false;

// v1.7.37：切台/连接期门控。旧版无数据时直接 return，DAC 保持上一次电压（直流偏置），
//   听感就是「慢放、沙哑」——把波形拉平了。改为：
//   ① 任何无数据时刻一律输出中点 128（真静音），不再保持旧电平；
//   ② 只有本会话「确实在供数据」(dacActive) 时才累加 underrun，避免切台连接期
//      （DNS+connect 约 1~2s）虚增几万次空转计数，掩盖真实掉帧。
static volatile bool dacActive = false;

static void IRAM_ATTR dacIsr() {
  uint16_t t = dacTail;
  if (t == dacHead) {
    if (dacActive) audioUnderruns++;
    dacWrite(audioDacPin, 128);          // 无数据 → 中点静音，绝不保持旧电平
    return;
  }
  uint8_t v = dacRing[t];
  dacTail = (uint16_t)((t + 1) & (DAC_RING - 1));
  dacWrite(audioDacPin, v);
}

static void dacStart() {
  if (dacRunning) return;
  dacActive = false;                                    // 先静音，等 dacPushSample 攒够 DAC_PRIME 再放行
  pinMode(audioDacPin, ANALOG);
  dacWrite(audioDacPin, 128);
  if (audioAmpPin >= 0) {
    pinMode(audioAmpPin, OUTPUT);
    digitalWrite(audioAmpPin, audioAmpHigh ? HIGH : LOW);
  }
  dacTimer = timerBegin(5000000);                       // 5MHz 计数：48kHz 需 104.17 tick，误差仅 +0.16%
  timerAttachInterrupt(dacTimer, &dacIsr);
  timerAlarm(dacTimer, 5000000UL / audioDacRate, true, 0); // 周期性触发
  timerStart(dacTimer);
  dacRunning = true;
  Serial.printf("[AUDIO] DAC on GPIO%d @%dHz, amp en GPIO%d\n", audioDacPin, audioDacRate, audioAmpPin);
}

static void dacStop() {
  if (!dacRunning) return;
  timerStop(dacTimer);
  timerDetachInterrupt(dacTimer);
  timerEnd(dacTimer);
  dacTimer = nullptr;
  dacWrite(audioDacPin, 128);
  dacDisable(audioDacPin);
  if (audioAmpPin >= 0) digitalWrite(audioAmpPin, audioAmpHigh ? LOW : HIGH);
  dacActive = false;
  dacRunning = false;
}

// 播放中按流采样率重配 DAC 定时器（解码器每帧上报采样率）
static void dacSetRate(int rate) {
  if (rate < 8000) rate = 8000;
  if (rate > 48000) rate = 48000;
  if ((int)audioDacRate == rate) return;
  audioDacRate = rate;
  if (dacRunning) timerAlarm(dacTimer, 5000000UL / audioDacRate, true, 0);
  Serial.printf("[AUDIO] dac rate -> %dHz\n", audioDacRate);
}

// 单个 PCM 样本（已含音量）→ 环形缓冲；解码器与直通路径共用
static inline void dacPushSample(int32_t v) {
  uint16_t nh = (uint16_t)((dacHead + 1) & (DAC_RING - 1));
  if (nh == dacTail) { return; }
  dacRing[dacHead] = (uint8_t)((v + 32768) >> 8);
  dacHead = nh;
  // v1.7.37 输出环预缓冲（jitter buffer prime）：
  //   旧版「首个样本到达就开播」→ 环里只有约 26ms 数据，网络稍有抖动立刻 underrun，
  //   实机表现为「第一句正常、之后沙哑」（t0 台实测 7.6 万次空转 ≈1.7s）。
  //   改为攒够 DAC_PRIME（8KB ≈186ms @44.1kHz）才让 ISR 开始消费，
  //   ISR 在此之前只输出中点静音，环只进不出，很快就达标。
  if (!dacActive && (uint16_t)(dacHead - dacTail) >= DAC_PRIME) dacActive = true;
}

// v1.7.33：DAC 输出环已用字节数（解码节流用）。uint16_t 环形坐标差。
static inline size_t dacRingUsed() {
  uint16_t h = dacHead, t = dacTail;
  return (size_t)((uint16_t)(h - t) & (DAC_RING - 1));
}

// 16bit 立体声 PCM → 单声道 8bit 环形缓冲（音量缩放）
size_t dacPushPCM(const uint8_t* buf, size_t len) {
  const int16_t* s = (const int16_t*)buf;
  size_t frames = len / 4;
  for (size_t i = 0; i < frames; i++) {
    int32_t mix = ((int32_t)s[i * 2] + (int32_t)s[i * 2 + 1]) / 2;
    dacPushSample(mix * radioVolume / 100);
  }
  return frames * 4;
}

void audioLoad() {
  Preferences p;
  p.begin("audio_cfg", true);
  audioMode = p.getInt("mode", AUDIO_MODE_DAC);
  audioBclk = p.getInt("bclk", RADIO_I2S_BCLK);
  audioLrck = p.getInt("lrck", RADIO_I2S_LRCK);
  audioDout = p.getInt("dout", RADIO_I2S_DOUT);
  audioRate = p.getInt("rate", 44100);
  audioDacPin = p.getInt("dpin", 26);
  audioAmpPin = p.getInt("apin", 4);
  audioAmpHigh = p.getBool("ahigh", true);
  audioDacRate = p.getInt("drate", 22050);
  audioEnabled = p.getBool("en", true);
  p.end();

  // ★ v1.7.24 防呆：2432S0248R-PLUS 板上 GPIO25 是 XPT2046 触摸 SPI 的 CLK，
  //   同时又是 DAC1。若误把 DAC 脚设成 25，会和触摸时钟打架、音频/触摸双废。
  //   本板音频必须走 GPIO26(DAC2)。这里强制纠正并告警。
  if (audioDacPin == 25) {
    Serial.println("[AUDIO] WARN: dpin=25 conflicts with XPT2046 CLK, forced to 26(DAC2)");
    audioDacPin = 26;
  }
  Serial.printf("[AUDIO] mode=%d dac=%d amp=%d@%d I2S=%d/%d/%d en=%d\n",
                audioMode, audioDacPin, audioAmpPin, (int)audioAmpHigh,
                audioBclk, audioLrck, audioDout, (int)audioEnabled);
}

void audioSaveEx(int mode, int bclk, int lrck, int dout, int rate,
                 int dpin, int apin, bool ahigh, int drate) {
  // ★ v1.7.24 防呆：同上，禁止把 DAC 脚写成 25（触摸 CLK/DAC1 撞车）
  if (dpin == 25) {
    Serial.println("[AUDIO] WARN: reject dpin=25 (XPT2046 CLK conflict), use 26");
    dpin = 26;
  }
  audioMode = mode;
  audioBclk = bclk; audioLrck = lrck; audioDout = dout; audioRate = rate;
  audioDacPin = dpin; audioAmpPin = apin; audioAmpHigh = ahigh; audioDacRate = drate;
  Preferences p;
  p.begin("audio_cfg", false);
  p.putInt("mode", mode);
  p.putInt("bclk", bclk); p.putInt("lrck", lrck); p.putInt("dout", dout); p.putInt("rate", rate);
  p.putInt("dpin", dpin); p.putInt("apin", apin); p.putBool("ahigh", ahigh); p.putInt("drate", drate);
  p.end();
  radioAudioEnd();                      // 让下次播放用新配置重新初始化
}

// ---------------- 源类型判定 ----------------
static uint8_t radioKindOf(const String& url) {
  String u = url; u.toLowerCase();
  if (u.endsWith(".m3u8") || u.indexOf(".m3u8?") >= 0) return RS_HLS;
  if (u.indexOf("pcm") >= 0 || u.indexOf("l16") >= 0 || u.endsWith(".wav")) return RS_PCM;
  return RS_ICY;
}

// ---------------- 默认电台表（radio-esp32-kit 130 个实测可用源，2026-11 逐个验证） ----------------
// 全部为蜻蜓 FM lhttp 直连 MP3 + Radio Paradise；加载时蜻蜓统一升级 https（v1.7.14，出口 80 限速），
// 名称与 kit 同步，个别异体字按简体规范（沉阳→沈阳、寧波→宁波、寧夏→宁夏）。
struct RadioDefault { const char* name; const char* url; };
static const RadioDefault kDefaultStations[] = {
  // ---- 中央级电台（国家级，最优先） ----
  {"中国之声",              "http://lhttp.qingting.fm/live/15318317/64k.mp3"},
  {"国际新闻广播",        "http://lhttp.qingting.fm/live/20500172/64k.mp3"},
  // ---- 云南本地（省级 + 昆明） ----
  {"云南新闻广播 FM105.8", "http://lhttp.qingting.fm/live/1926/64k.mp3"},
  {"云南经济广播 FM88.7", "http://lhttp.qingting.fm/live/1927/64k.mp3"},
  {"云南交通广播 FM91.8", "http://lhttp.qingting.fm/live/1928/64k.mp3"},
  {"云南音乐广播 FM97",   "http://lhttp.qingting.fm/live/1929/64k.mp3"},
  {"云南民族广播 SW7210", "http://lhttp.qingting.fm/live/1933/64k.mp3"},
  {"昆明阳光广播",        "http://lhttp.qingting.fm/live/1934/64k.mp3"},
  {"昆明汽车广播 FM95.4", "http://lhttp.qingting.fm/live/1936/64k.mp3"},
  {"昆明资讯频率",        "http://lhttp.qingting.fm/live/1937/64k.mp3"},
  // ---- 其他省 / 直辖市 / 自治区台 ----
  {"上海经典947",           "http://lhttp.qingting.fm/live/267/64k.mp3"},
  {"上海新闻广播",        "http://lhttp.qingting.fm/live/270/64k.mp3"},
  {"上海动感101",           "http://lhttp.qingting.fm/live/274/64k.mp3"},
  {"北京音乐广播 FM97.4", "http://lhttp.qingting.fm/live/332/64k.mp3"},
  {"北京文艺广播 FM87.6", "http://lhttp.qingting.fm/live/333/64k.mp3"},
  {"北京交通广播 FM103.9", "http://lhttp.qingting.fm/live/336/64k.mp3"},
  {"北京新闻广播 FM100.6", "http://lhttp.qingting.fm/live/339/64k.mp3"},
  {"广东南方生活广播 FM93.6", "http://lhttp.qingting.fm/live/468/64k.mp3"},
  {"广东城市之声爱车 FM103.6", "http://lhttp.qingting.fm/live/469/64k.mp3"},
  {"广东优悦广播 FM105.7", "http://lhttp.qingting.fm/live/470/64k.mp3"},
  {"广东文体广播 FM107.7", "http://lhttp.qingting.fm/live/471/64k.mp3"},
  {"重庆音乐广播 FM88.1", "http://lhttp.qingting.fm/live/647/64k.mp3"},
  {"四川民族广播 AM954",  "http://lhttp.qingting.fm/live/1115/64k.mp3"},
  {"广东新闻频道 FM91.4", "http://lhttp.qingting.fm/live/1254/64k.mp3"},
  {"广东珠江经济台 FM97.4", "http://lhttp.qingting.fm/live/1259/64k.mp3"},
  {"广东音乐之声 FM99.3", "http://lhttp.qingting.fm/live/1260/64k.mp3"},
  {"广东羊城交通广播 FM105.2", "http://lhttp.qingting.fm/live/1262/64k.mp3"},
  {"楚天交通广播 FM92.7", "http://lhttp.qingting.fm/live/1291/64k.mp3"},
  {"重庆新闻广播 FM96.8", "http://lhttp.qingting.fm/live/1498/64k.mp3"},
  {"重庆交通广播 FM95.5", "http://lhttp.qingting.fm/live/1500/64k.mp3"},
  {"重庆都市广播 FM93.8", "http://lhttp.qingting.fm/live/1502/64k.mp3"},
  {"陕西交通广播 FM91.6", "http://lhttp.qingting.fm/live/1601/64k.mp3"},
  {"陕西农村广播 AM900",  "http://lhttp.qingting.fm/live/1602/64k.mp3"},
  {"河北新闻广播 FM104.3", "http://lhttp.qingting.fm/live/1644/64k.mp3"},
  {"河北故事广播 FM107.9", "http://lhttp.qingting.fm/live/1645/64k.mp3"},
  {"河北交通广播 FM99.2", "http://lhttp.qingting.fm/live/1646/64k.mp3"},
  {"河北音乐广播 FM102.4", "http://lhttp.qingting.fm/live/1649/64k.mp3"},
  {"河北农民广播 AM558",  "http://lhttp.qingting.fm/live/1650/64k.mp3"},
  {"河北旅游广播 AM603",  "http://lhttp.qingting.fm/live/1651/64k.mp3"},
  {"山东音乐广播 FM99.1", "http://lhttp.qingting.fm/live/1665/64k.mp3"},
  {"福建新闻广播 FM103.6", "http://lhttp.qingting.fm/live/1731/64k.mp3"},
  {"福建交通广播 FM100.7", "http://lhttp.qingting.fm/live/1733/64k.mp3"},
  {"福建私家车广播 FM98.7", "http://lhttp.qingting.fm/live/1736/64k.mp3"},
  {"广西新闻910 FM91.0",    "http://lhttp.qingting.fm/live/1753/64k.mp3"},
  {"广西女主播电台 FM97.0", "http://lhttp.qingting.fm/live/1754/64k.mp3"},
  {"广西私家车930 FM93.0", "http://lhttp.qingting.fm/live/1756/64k.mp3"},
  {"广西北部湾之声 FM96.4", "http://lhttp.qingting.fm/live/1757/64k.mp3"},
  {"宁夏交通广播 FM98.4", "http://lhttp.qingting.fm/live/1840/64k.mp3"},
  {"海南新闻广播 FM88.6", "http://lhttp.qingting.fm/live/1861/64k.mp3"},
  {"海南国际旅游之声 FM103.8", "http://lhttp.qingting.fm/live/1862/64k.mp3"},
  {"新疆新闻广播 FM96.1", "http://lhttp.qingting.fm/live/1902/64k.mp3"},
  {"新疆蒙古语广播",     "http://lhttp.qingting.fm/live/1903/64k.mp3"},
  {"新疆私家车广播 FM92.9", "http://lhttp.qingting.fm/live/1909/64k.mp3"},
  {"新疆交通广播 FM94.9", "http://lhttp.qingting.fm/live/1910/64k.mp3"},
  {"安徽小说评书",        "http://lhttp.qingting.fm/live/1951/64k.mp3"},
  {"江苏交通广播 FM101.1", "http://lhttp.qingting.fm/live/4054/64k.mp3"},
  {"浙江之声 FM88",         "http://lhttp.qingting.fm/live/4518/64k.mp3"},
  {"浙江财富广播 FM95",   "http://lhttp.qingting.fm/live/4519/64k.mp3"},
  {"浙江交通之声 FM93",   "http://lhttp.qingting.fm/live/4522/64k.mp3"},
  {"浙江女主播电台 FM104.5", "http://lhttp.qingting.fm/live/4524/64k.mp3"},
  {"广东股市广播 FM95.3", "http://lhttp.qingting.fm/live/4847/64k.mp3"},
  {"浙江动听音乐调频 FM96.8", "http://lhttp.qingting.fm/live/4866/64k.mp3"},
  {"河北生活广播 FM88.8", "http://lhttp.qingting.fm/live/4867/64k.mp3"},
  {"河北私家车广播 FM90.7", "http://lhttp.qingting.fm/live/4868/64k.mp3"},
  {"陕西音乐广播 FM98.8", "http://lhttp.qingting.fm/live/4873/64k.mp3"},
  {"广西音乐台 FM95.0",    "http://lhttp.qingting.fm/live/4875/64k.mp3"},
  {"海南音乐广播 FM94.5", "http://lhttp.qingting.fm/live/4878/64k.mp3"},
  {"四川新闻综合广播 FM98.1", "http://lhttp.qingting.fm/live/4906/64k.mp3"},
  {"海南交通广播 FM100",  "http://lhttp.qingting.fm/live/4911/64k.mp3"},
  {"江苏新闻广播 FM93.7", "http://lhttp.qingting.fm/live/4944/64k.mp3"},
  {"龙广交通广播 FM99.8", "http://lhttp.qingting.fm/live/4973/64k.mp3"},
  {"龙广新闻广播 FM94.6", "http://lhttp.qingting.fm/live/4974/64k.mp3"},
  {"龙广青苹果之声 FM104.6", "http://lhttp.qingting.fm/live/4976/64k.mp3"},
  {"青海交通音乐广播 FM97.2", "http://lhttp.qingting.fm/live/5009/64k.mp3"},
  {"江苏新闻综合广播 AM702", "http://lhttp.qingting.fm/live/5055/64k.mp3"},
  {"两广之声音乐台",     "http://lhttp.qingting.fm/live/20500149/64k.mp3"},
  // ---- 地方城市频道 ----
  {"东广新闻台 FM90.9",    "http://lhttp.qingting.fm/live/275/64k.mp3"},
  {"沈阳都市广播 FM92.1", "http://lhttp.qingting.fm/live/1099/64k.mp3"},
  {"沈阳音乐广播 FM98.6", "http://lhttp.qingting.fm/live/1101/64k.mp3"},
  {"宁波交通广播 FM93.9", "http://lhttp.qingting.fm/live/1140/64k.mp3"},
  {"温州绿色之声 FM93.8", "http://lhttp.qingting.fm/live/1158/64k.mp3"},
  {"太原音乐广播 FM102.6", "http://lhttp.qingting.fm/live/1185/64k.mp3"},
  {"郑州汽车广播 FM91.2", "http://lhttp.qingting.fm/live/1211/64k.mp3"},
  {"郑州新闻广播 FM98.6", "http://lhttp.qingting.fm/live/1220/64k.mp3"},
  {"郑州车道931",           "http://lhttp.qingting.fm/live/1221/64k.mp3"},
  {"郑州私家车 FM91.8",    "http://lhttp.qingting.fm/live/1222/64k.mp3"},
  {"郑州经典广播 FM107.9", "http://lhttp.qingting.fm/live/1223/64k.mp3"},
  {"广州花都广播 FM100.5", "http://lhttp.qingting.fm/live/1263/64k.mp3"},
  {"深圳飞扬音乐971",     "http://lhttp.qingting.fm/live/1271/64k.mp3"},
  {"深圳快乐1062交通广播", "http://lhttp.qingting.fm/live/1272/64k.mp3"},
  {"深圳私家车广播 FM94.2", "http://lhttp.qingting.fm/live/1273/64k.mp3"},
  {"珠海电台先锋951",     "http://lhttp.qingting.fm/live/1274/64k.mp3"},
  {"珠海电台交通音乐875", "http://lhttp.qingting.fm/live/1275/64k.mp3"},
  {"鹤山电台104.7",         "http://lhttp.qingting.fm/live/1286/64k.mp3"},
  {"武汉经典音乐广播",  "http://lhttp.qingting.fm/live/1297/64k.mp3"},
  {"襄阳交通广播 FM89.0", "http://lhttp.qingting.fm/live/1307/64k.mp3"},
  {"襄阳交通广播 FM89.0B", "http://lhttp.qingting.fm/live/1308/64k.mp3"},
  {"西安新闻广播 FM95.0", "http://lhttp.qingting.fm/live/1610/64k.mp3"},
  {"西安交通广播 FM104.3", "http://lhttp.qingting.fm/live/1611/64k.mp3"},
  {"西安音乐广播 FM93.1", "http://lhttp.qingting.fm/live/1612/64k.mp3"},
  {"济南经济广播 FM90.9", "http://lhttp.qingting.fm/live/1668/64k.mp3"},
  {"济南私家车广播 FM93.6", "http://lhttp.qingting.fm/live/1670/64k.mp3"},
  {"济南音乐广播88.7",    "http://lhttp.qingting.fm/live/1671/64k.mp3"},
  {"济南故事广播 FM104.3", "http://lhttp.qingting.fm/live/1672/64k.mp3"},
  {"青岛新闻广播 FM107.6", "http://lhttp.qingting.fm/live/1673/64k.mp3"},
  {"青岛交通广播 FM89.7", "http://lhttp.qingting.fm/live/1676/64k.mp3"},
  {"无锡新闻广播 FM93.7", "http://lhttp.qingting.fm/live/2777/64k.mp3"},
  {"无锡交通广播 FM106.9", "http://lhttp.qingting.fm/live/2780/64k.mp3"},
  {"常州交通广播 FM90",   "http://lhttp.qingting.fm/live/2796/64k.mp3"},
  {"湖州综合广播湖州之声", "http://lhttp.qingting.fm/live/2810/64k.mp3"},
  {"湖州交通文艺广播 FM98.5", "http://lhttp.qingting.fm/live/2811/64k.mp3"},
  {"湖州经济广播 FM103.5", "http://lhttp.qingting.fm/live/2812/64k.mp3"},
  {"太原私家车Radio FM104.4", "http://lhttp.qingting.fm/live/4018/64k.mp3"},
  {"长沙城市之声 FM101.7", "http://lhttp.qingting.fm/live/4237/64k.mp3"},
  {"潮州交通音乐广播 FM91.4", "http://lhttp.qingting.fm/live/4594/64k.mp3"},
  {"潮州戏曲广播 FM103.1", "http://lhttp.qingting.fm/live/4595/64k.mp3"},
  {"潮州新闻综合广播 FM94.0", "http://lhttp.qingting.fm/live/4596/64k.mp3"},
  {"怀集音乐之声",        "http://lhttp.qingting.fm/live/4804/64k.mp3"},
  {"广州新闻电台 FM96.2", "http://lhttp.qingting.fm/live/4848/64k.mp3"},
  {"潍坊音乐优生活 FM90.8", "http://lhttp.qingting.fm/live/4865/64k.mp3"},
  {"长沙新闻广播 FM105.0", "http://lhttp.qingting.fm/live/4877/64k.mp3"},
  {"太原交通广播 FM107",  "http://lhttp.qingting.fm/live/4900/64k.mp3"},
  {"郑州活力944",           "http://lhttp.qingting.fm/live/4921/64k.mp3"},
  {"金鹰955电台",           "http://lhttp.qingting.fm/live/4937/64k.mp3"},
  {"广州交通电台 FM106.1", "http://lhttp.qingting.fm/live/4955/64k.mp3"},
  {"青岛故事广播 FM95.2", "http://lhttp.qingting.fm/live/4956/64k.mp3"},
  {"惠州新闻综合广播 FM100", "http://lhttp.qingting.fm/live/5016/64k.mp3"},
  {"黔西南金州之声 FM107.9", "http://lhttp.qingting.fm/live/5045/64k.mp3"},
  {"襄阳音乐广播",        "http://lhttp.qingting.fm/live/5057/64k.mp3"},
  // ---- 网络 / 国际音乐台 ----
  {"RadioParadise",             "https://stream.radioparadise.com/mp3-128"},
};
static const int kDefaultStationCount = sizeof(kDefaultStations) / sizeof(kDefaultStations[0]);

// 默认表只从 flash 加载，不写 NVS（130 台逐键写会撑爆 nvs 分区；见 radioSave 的 blob 方案）
static void radioDefaults() {
  radioCount = 0;
  for (int i = 0; i < kDefaultStationCount && radioCount < RADIO_MAX_STATIONS; i++) {
    radioStations[radioCount].name = kDefaultStations[i].name;
    String u = kDefaultStations[i].url;
    // v1.7.14：出口对 80 明文限速时 https 可绕过，但 TLS+解码器双活堆不足且预留方案实测引发
    //   启动不稳（v1.7.16 回退）→ 默认仍走 http（表内仅 RadioParadise 保留 https 源备用）。
    radioStations[radioCount].url = u;
    radioKind[radioCount] = radioKindOf(u);
    radioCount++;
  }
  // 表内已按组排好；这里再稳定排序一次，保证以后调整表体顺序也不会破坏分组
  radioSortByGroup();
}

// v1.7.14：电台表 String 堆副本临时卸载——TLS 握手需要两块连续 16.4KB（mbedtls in/out 缓冲），
//   会话时堆碎片恰好差 ~100B；表副本 ~15KB 释放后最大连续块恢复到启动时的 ~36KB。
//   卸载窗口（~2s）内电台名短暂为空（UI/日志安全），握手+解码器落位后立即 radioDefaults() 重建。
static void radioTableRelease() {
  for (int i = 0; i < radioCount; i++) { radioStations[i].name = String(); radioStations[i].url = String(); }
}

// v1.7.31：删除 TLS 34KB 常驻预留。全工程搜索确认 radioTlsReserveMake() 从未被调用，
//   而 TLS 路径总是先 free（空操作）再卸表；这块 34KB 连续内存白白常驻，正是 8-bit
//   池碎片化的主要来源之一。TLS 继续沿用已有的 radioTableRelease() 卸表腾块路径。

void radioSave();

// NVS blob 解析：name\nurl\n... → radioStations
static bool radioParseBlob(const char* buf, int expect) {
  radioCount = 0;
  const char* p = buf;
  String name, url;
  bool haveName = false;
  while (*p && radioCount < expect) {
    const char* nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    if (len > 0 && len < 180) {
      String tok;                    // WString 无 (ptr,len) 构造，用 concat
      tok.concat(p, len);
      if (!haveName) { name = tok; haveName = true; }
      else {
        url = tok;
        if (url.length() > 0) {
          radioStations[radioCount].name = name.length() ? name : ("ST" + String(radioCount + 1));
          radioStations[radioCount].url = url;
          radioKind[radioCount] = radioKindOf(url);
          radioCount++;
        }
        name = ""; url = "";
        haveName = false;
      }
    }
    if (!nl) break;
    p = nl + 1;
  }
  return radioCount > 0;
}

void radioLoad() {
  Preferences p;
  p.begin("radio_cfg", true);
  int ver = p.getInt("ver", 1);
  radioVolume = p.getInt("vol", 70);
  int n = p.getInt("count", 0);
  bool loaded = false;
  if (ver >= 7 && n > 0 && n <= RADIO_MAX_STATIONS) {
    size_t len = p.getBytesLength("list");
    if (len > 0 && len < 20 * 1024) {
      char* buf = (char*)malloc(len + 1);
      if (buf) {
        size_t got = p.getBytes("list", buf, len);
        if (got == len) {
          buf[len] = 0;
          loaded = radioParseBlob(buf, n);
        }
        free(buf);
      }
    }
  }
  p.end();
  if (!loaded) {
    radioDefaults();
    // 仅写版本/音量标记（几个字节），整表留在 flash
    Preferences p2;
    p2.begin("radio_cfg", false);
    p2.putInt("ver", 7);
    p2.putInt("vol", radioVolume);
    p2.putInt("count", 0);
    p2.end();
  } else {
    // NVS 表（可能是旧版本保存的顺序）也统一按「中央 → 云南 → 省台 → 地方」排列
    radioSortByGroup();
  }
  dlogf("[RADIO] loaded %d stations (nvs=%d ver=%d)", radioCount, (int)loaded, ver);
  radioLoopTaskH = xTaskGetCurrentTaskHandle();   // setup() 跑在 loopTask：只有它能把文本落到 String
  radioWorkerStart();        // 分配网络环 + 创建常驻播放任务（定义在 decoder 之后）
}

// 整表持久化（blob，用户编辑/删除电台时才调用；~60B/台，130 台约 7.5KB）
void radioSave() {
  String d;
  d.reserve(radioCount * 64 + 16);
  for (int i = 0; i < radioCount; i++) {
    d += radioStations[i].name;
    d += '\n';
    d += radioStations[i].url;
    d += '\n';
  }
  Preferences p;
  p.begin("radio_cfg", false);
  p.putInt("ver", 7);
  p.putInt("vol", radioVolume);
  p.putInt("count", radioCount);
  size_t w = p.putBytes("list", d.c_str(), d.length());
  p.end();
  dlogf("[RADIO] save %d stations, blob %u/%u B", radioCount, (unsigned)w, (unsigned)d.length());
}

// 音量单独落盘：调音量不再触发整表 flash 写（卡顿手册 #9）
void radioSaveVol() {
  Preferences p;
  p.begin("radio_cfg", false);
  p.putInt("vol", radioVolume);
  p.end();
}

static String radioSanitize(const String& s) {
  String o;
  o.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\r' || c == '\n' || c == '\0') continue;   // blob 按 \n 分隔，必须剔除
    o += c;
  }
  return o;
}

void radioSetStation(int idx, const String& name, const String& url) {
  if (idx < 0 || idx >= RADIO_MAX_STATIONS) return;
  if (idx >= radioCount) radioCount = idx + 1;
  radioStations[idx].name = radioSanitize(name);
  radioStations[idx].url = radioSanitize(url);
  radioKind[idx] = radioKindOf(radioStations[idx].url);
  radioSave();
}

void radioDeleteStation(int idx) {
  if (idx < 0 || idx >= radioCount) return;
  for (int i = idx; i < radioCount - 1; i++) {
    radioStations[i] = radioStations[i + 1];
    radioKind[i] = radioKind[i + 1];
  }
  radioCount--;
  if (radioIndex >= radioCount) radioIndex = radioCount ? radioCount - 1 : 0;
  radioSave();
}

// ---------------- I2S ----------------
static void radioAudioBegin() {
  if (radioAudioOK) return;
  if (!audioEnabled) { Serial.println("[AUDIO] disabled"); return; }
  if (audioMode == AUDIO_MODE_DAC) {
    dacStart();
    radioAudioOK = dacRunning;
    return;
  }
#if RADIO_I2S_ENABLE
  radioI2S.setPins(audioBclk, audioLrck, audioDout);
  radioAudioOK = radioI2S.begin(I2S_MODE_STD, audioRate, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  Serial.printf("[AUDIO] I2S %s BCLK=%d LRCK=%d DOUT=%d rate=%d\n",
                radioAudioOK ? "ok" : "FAILED", audioBclk, audioLrck, audioDout, audioRate);
#endif
}
static void radioAudioEnd() {
  if (audioMode == AUDIO_MODE_DAC) {
    dacStop();
    radioAudioOK = false;
    return;
  }
#if RADIO_I2S_ENABLE
  if (!radioAudioOK) return;
  radioI2S.end();
  radioAudioOK = false;
#endif
}

size_t radioWritePCM(const uint8_t* buf, size_t len) {
  if (audioMode == AUDIO_MODE_DAC) {
    if (!radioAudioOK) return len;
    return dacPushPCM(buf, len);
  }
#if RADIO_I2S_ENABLE
  if (!radioAudioOK) return len;
  static int16_t tmp[512];
  size_t n = len / 2;
  if (n > 512) n = 512;
  const int16_t* src = (const int16_t*)buf;
  for (size_t i = 0; i < n; i++) tmp[i] = (int16_t)((int32_t)src[i] * radioVolume / 100);
  radioI2S.write((const uint8_t*)tmp, n * 2);
  return n * 2;
#else
  (void)buf; return len;
#endif
}

// 测试音：1kHz 正弦，直接送 I2S（验证声卡/功放通路）
void audioBeep(int ms) {
  radioAudioBegin();
  if (!radioAudioOK) { Serial.println("[AUDIO] beep: output not ready"); return; }
  if (audioMode == AUDIO_MODE_DAC) {
    int total = audioDacRate * ms / 1000;
    uint32_t ph = 0, step = (uint32_t)(65536.0f * 1000.0f / (float)audioDacRate);
    int16_t tmp[128 * 2];
    int done = 0;
    while (done < total) {
      int n = 0;
      while (n < 128 && done < total) {
        float sv = sinf((float)ph * 6.2831853f / 65536.0f);
        int16_t v = (int16_t)((int)(sv * 9000.0f) * radioVolume / 100);
        tmp[n * 2] = v; tmp[n * 2 + 1] = v;
        ph = (ph + step) & 0xFFFF;
        n++; done++;
      }
      dacPushPCM((uint8_t*)tmp, n * 4);
      delay(3);                       // 等环形缓冲消化
    }
    Serial.printf("[AUDIO] DAC beep %dms done (underrun=%u)\n", ms, (unsigned)audioUnderruns);
    return;
  }
  static int16_t buf[512];
  int total = (audioRate / 1000) * ms;                 // 总采样数
  uint32_t phase = 0;
  uint32_t step = (uint32_t)(65536.0f * 1000.0f / (float)audioRate);  // 1kHz
  for (int done = 0; done < total; done += 256) {
    int n = total - done; if (n > 256) n = 256;
    for (int i = 0; i < n; i++) {
      float s = sinf((float)phase * 6.2831853f / 65536.0f);
      int16_t v = (int16_t)((int)(s * 9000.0f) * radioVolume / 100);
      buf[i * 2] = v;
      buf[i * 2 + 1] = v;
      phase = (phase + step) & 0xFFFF;
    }
    radioI2S.write((const uint8_t*)buf, n * 4);
  }
  Serial.printf("[AUDIO] beep %dms done\n", ms);
}

// 引脚扫频试音：依次在候选 (BCLK,LRCK,DOUT) 上放 400ms 1kHz 音，串口打印序号
void audioSweep(int msPer) {
  static const int8_t sets[][3] = {
    {18, 19, 23},   // 1 默认（MAX98357/PCM5102 常见接法）
    {23, 19, 18},   // 2
    {4, 5, 18},     // 3
    {5, 18, 19},    // 4
    {26, 25, 22},   // 5 LyraT 风格
    {5, 25, 26}     // 6
  };
  int b0 = audioBclk, l0 = audioLrck, d0 = audioDout;
  for (uint8_t i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
    radioAudioEnd();
    audioBclk = sets[i][0];
    audioLrck = sets[i][1];
    audioDout = sets[i][2];
    radioAudioBegin();
    Serial.printf("[AUDIO] sweep #%d pins %d/%d/%d %s\n", i + 1,
                  audioBclk, audioLrck, audioDout, radioAudioOK ? "ok" : "fail");
    if (radioAudioOK) {
      // 直接发声（不重复 begin）
      static int16_t buf[256];
      int total = (audioRate / 1000) * msPer;
      uint32_t ph = 0, step = (uint32_t)(65536.0f * 1000.0f / (float)audioRate);
      for (int done = 0; done < total; done += 128) {
        int n = total - done; if (n > 128) n = 128;
        for (int k = 0; k < n; k++) {
          float s = sinf((float)ph * 6.2831853f / 65536.0f);
          int16_t v = (int16_t)((int)(s * 9000.0f) * radioVolume / 100);
          buf[k * 2] = v; buf[k * 2 + 1] = v;
          ph = (ph + step) & 0xFFFF;
        }
        radioI2S.write((const uint8_t*)buf, n * 4);
      }
    }
    radioAudioEnd();
    delay(350);
  }
  audioBclk = b0; audioLrck = l0; audioDout = d0;
  Serial.println("[AUDIO] sweep done");
}

// ---------------- 连接 ----------------
static void radioClose() {
  // v1.7.27: radioClient 已是 LwipTcpClient，其 stop() 内含 SO_REUSEADDR 回收
  radioClient.stop();
  if (radioTls) radioTls.stop();          // v1.7.14：https 会话同样要关（TLS 内部另管 PCB）
}

static bool radioParseUrl(const String& url, String& host, int& port, String& path, bool& tls) {
  String u = url;
  tls = url.startsWith("https://");          // v1.7.14：https → 443 + TLS 客户端
  int scheme = u.indexOf("://");
  if (scheme > 0) u = u.substring(scheme + 3);
  int slash = u.indexOf('/');
  String hp = (slash < 0) ? u : u.substring(0, slash);
  path = (slash < 0) ? "/" : u.substring(slash);
  int colon = hp.indexOf(':');
  if (colon > 0) { host = hp.substring(0, colon); port = hp.substring(colon + 1).toInt(); }
  else { host = hp; port = tls ? 443 : 80; }
  if (port <= 0) port = tls ? 443 : 80;
  return host.length() > 0;
}
static bool radioParseUrl(const String& url, String& host, int& port, String& path) {
  bool dummyTls; return radioParseUrl(url, host, port, path, dummyTls);
}

// DNS 缓存（同 host 只解析一次，段/清单反复拉取时省 50~500ms 同步阻塞）
// ★ v1.7.11：加 10 分钟 TTL——CDN 边缘节点会轮换/下线，实测曾拿着限流窗口内解析到的旧 IP 连了 6 小时 tcp fail
//   （/api/net 全新解析的 IP 却能秒连 200 OK）；连接失败/空响应时也会主动失效重解析
static String dnsCacheHost = "";
static IPAddress dnsCacheIp;
static uint32_t dnsCacheMs = 0;
#define DNS_CACHE_TTL_MS 600000UL
// v1.7.19：IP 有效性校验。实机 DHCP 的本地 DNS 把 lhttp.qingting.fm 解析成 0.0.0.0，
//   WiFi.hostByName() 竟返回 true → 旧代码拿 0.0.0.0 去 connect 必然 tcp fail，
//   还把 0.0.0.0 缓存 10 分钟反复失败。这里统一拦截。
static bool ipIsValid(const IPAddress& ip) {
  return ip[0] != 0 || ip[1] != 0 || ip[2] != 0 || ip[3] != 0;
}
static bool dnsCacheValid(const String& host) {
  return host == dnsCacheHost && dnsCacheMs && millis() - dnsCacheMs < DNS_CACHE_TTL_MS && ipIsValid(dnsCacheIp);
}
static void dnsCacheDrop() { dnsCacheHost = ""; dnsCacheMs = 0; }

// v1.7.20：DNS 查询需可被切台/停止打断——播放控制变量定义前移到此处
//   （原定义在下方 962 行；DNS 等待循环需引用，故提前，仅此一处定义）
static volatile uint32_t radioGen = 0;      // 播放代际：旧会话不得改写新会话状态
static volatile bool radioStopReq = false;
// v1.7.21：软看门狗打点变量/宏一并前移——radioDnsResolve() 必须在两轮无界
//   hostByName 前后 RADIO_WDT_FEED()，而宏原本定义在 1040 行（使用点之后）会编译失败。
//   实机证据（streamdiag2.txt:71）：DNS 阶段累计 >15s 且全程不打点 → loop 侧误判
//   worker stuck 并 radioClose()，把刚要连上的会话直接打断。
static volatile uint32_t radioWdtFeedMs = 0;   // worker 最近一次打点（0=会话外）
static volatile bool radioStuckReq = false;     // loop 侧判定 worker 卡死并已关 socket
#define RADIO_WDT_FEED() do { radioWdtFeedMs = millis(); } while (0)

// ---- v1.7.21 根因修复：lwIP 原生 UDP socket 直查「网关 DNS」----
// 动机：设备 hostByName() 在本网络 19ms 就返回 0.0.0.0（立即失败，非超时），说明
//   lwIP DNS 子系统的全局状态（服务器槽被 DHCP 续租覆盖 / dns_table 残留投毒条目）
//   不可靠。宿主机同网段实测网关 DNS 192.168.10.1 对 lhttp.qingting.fm 返回干净的
//   A=123.60.16.94。直查网关 DNS 完全绕开 DNS 服务器列表与 dns_table，是自包含的。
static bool radioDnsQueryUdpGw(const char* host, IPAddress& out) {
  IPAddress gw = WiFi.gatewayIP();
  if (!ipIsValid(gw)) { dlogf("[DNSG] no gateway"); return false; }

  uint8_t q[256];
  int n = 0;
  uint16_t txid = (uint16_t)((millis() & 0xFFFF) ^ 0x5A5A);
  q[n++] = txid >> 8; q[n++] = txid & 0xFF;
  q[n++] = 0x01; q[n++] = 0x00;
  q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0;
  const char* p = host;
  while (*p && n < 220) {
    const char* dot = strchr(p, '.');
    int len = dot ? (int)(dot - p) : (int)strlen(p);
    if (len <= 0 || len > 63 || n + 1 + len > 220) return false;
    q[n++] = (uint8_t)len; memcpy(q + n, p, len); n += len;
    p = dot ? dot + 1 : p + len;
  }
  q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;

  int fd = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) { dlogf("[DNSG] socket FAIL errno=%d", errno); return false; }
  struct timeval rtv; rtv.tv_sec = 1; rtv.tv_usec = 200000;
  lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));

  struct sockaddr_in dest;
  memset(&dest, 0, sizeof(dest));
  dest.sin_family = AF_INET;
  dest.sin_port = htons(53);
  // 显式按字节填，避免 IPAddress→uint32 的主机/网络序歧义
  uint8_t* ab = (uint8_t*)&dest.sin_addr.s_addr;
  ab[0] = gw[0]; ab[1] = gw[1]; ab[2] = gw[2]; ab[3] = gw[3];

  // 低堆时 PBUF_POOL 可能瞬时见底（实机 errno=12 ENOMEM），让出后重试 3 次
  int sent = -1;
  for (int attempt = 0; attempt < 3; attempt++) {
    sent = lwip_sendto(fd, q, n, 0, (struct sockaddr*)&dest, sizeof(dest));
    if (sent == n) break;
    vTaskDelay(20);
  }
  if (sent != n) {
    dlogf("[DNSG] sendto FAIL sent=%d errno=%d heap=%lu largest=%u", sent, errno,
          (unsigned long)ESP.getFreeHeap(),
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    lwip_close(fd);
    return false;
  }

  uint8_t r[512];
  struct sockaddr_in from; socklen_t fl = sizeof(from);
  int got = lwip_recvfrom(fd, r, sizeof(r), 0, (struct sockaddr*)&from, &fl);
  lwip_close(fd);
  if (got <= 12) { dlogf("[DNSG] no reply got=%d gw=%s", got, gw.toString().c_str()); return false; }
  if (r[0] != (txid >> 8) || r[1] != (txid & 0xFF)) { dlogf("[DNSG] txid mismatch"); return false; }

  int qd = (r[4] << 8) | r[5];
  int an = (r[6] << 8) | r[7];
  auto skipName = [&](int at) -> int {
    int guard = 0;
    while (at < got && guard++ < 64) {
      uint8_t l = r[at];
      if (l == 0) { at++; break; }
      if ((l & 0xC0) == 0xC0) { at += 2; break; }
      at += 1 + l;
    }
    return at;
  };
  int pos = 12;
  for (int i = 0; i < qd && pos < got; i++) { pos = skipName(pos); pos += 4; }
  for (int i = 0; i < an && pos + 10 <= got; i++) {
    pos = skipName(pos);
    if (pos + 10 > got) break;
    int type = (r[pos] << 8) | r[pos + 1];
    int rdl = (r[pos + 8] << 8) | r[pos + 9];
    pos += 10;
    if (type == 1 && rdl == 4 && pos + 4 <= got) {
      IPAddress ip(r[pos], r[pos + 1], r[pos + 2], r[pos + 3]);
      if (ipIsValid(ip)) { out = ip; return true; }
    }
    pos += rdl;
  }
  dlogf("[DNSG] no valid A gw=%s an=%d got=%d", gw.toString().c_str(), an, got);
  return false;
}

// 统一解析入口（v1.7.20 根因修复）：
//   核心修复是 WiFi 连接后 dns_clear_cache()：清掉本地 DNS 投毒的 0.0.0.0 负缓存，
//   之后 hostByName 会用 setDNS 设置的公共 DNS 重新解析。
//   v1.7.21 流程：hostByName → 清缓存重试 → UDP 直查网关 DNS → 失败即返回。
// v1.7.23：按用户要求改用本地 DNS，策略改为「本地网关 UDP 直查优先」。
//   实机证据（verify_v1723_live.txt）：设备开机 3.4h 后 DHCP 续租把 srv0 从
//   119.29.29.29 覆盖回 61.166.150.123，该 DNS 对电台域名返回 0.0.0.0，且
//   hostByName 阻塞 14001ms；v1.7.22 的慢查询守卫(>8s)直接 return false，把唯一
//   能绕开污染的 UDP 网关兜底整个砍掉 → 必然 dns fail。
//   直查网关 53 完全绕开 dns 服务器槽 / dns_table 两处会被 DHCP 续租覆盖、
//   被投毒负缓存污染的全局状态，是"本地 DNS"里唯一自包含可信的路径：自带 1.2s
//   SO_RCVTIMEO 有界；宿主机同网段实测网关返回干净 A=123.60.16.94。
static bool radioDnsResolve(const char* host, IPAddress& out, uint32_t guardGen = 0) {
  const uint32_t dnsT0 = millis();
  out = IPAddress(0, 0, 0, 0);

  // ① 首选：直查本地网关 DNS（UDP，有界）。查询期间全程喂狗、可被切台/停止打断。
  RADIO_WDT_FEED();
  if (guardGen && (radioGen != guardGen || radioStopReq || radioStuckReq)) return false;
  if (radioDnsQueryUdpGw(host, out) && ipIsValid(out)) {
    dlogf("[NET] dns via local gw %s -> %s (%lums)", host, out.toString().c_str(),
          (unsigned long)(millis() - dnsT0));
    return true;
  }
  RADIO_WDT_FEED();

  // ② 兜底：hostByName（跟随 DHCP 下发的本地 DNS）。仅在网关直查失败时走，且只走一次——
  //   绝不叠加"清缓存再查一次"：那会把两次各 14s 的无界阻塞叠加，拖爆 15s 软看门狗。
  //   v1.7.22 曾在此前用 >8s 守卫直接 return false 掐断兜底，本版已移除。
  if (guardGen && (radioGen != guardGen || radioStopReq || radioStuckReq)) return false;
  out = IPAddress(0, 0, 0, 0);
  RADIO_WDT_FEED();
  if (WiFi.hostByName(host, out) && ipIsValid(out)) {
    dlogf("[NET] dns via hostByName %s -> %s (%lums)", host, out.toString().c_str(),
          (unsigned long)(millis() - dnsT0));
    return true;
  }
  RADIO_WDT_FEED();
  dlogf("[NET] dns fail %s cost=%lums srv0=%s gw=%s (local gw + hostByName both failed)", host,
        (unsigned long)(millis() - dnsT0), ipaddr_ntoa(dns_getserver(0)),
        WiFi.gatewayIP().toString().c_str());
  out = IPAddress(0, 0, 0, 0);
  return false;
}

// ---- v1.7.21 架构级根因修复：DNS 预解析移到 core0（setup 阶段） ----
// 实机证据（verify_v1721_udp.txt）：
//   [NET]  hbn#1 ok=1 ip=0.0.0.0 srv0=119.29.29.29 srv1=119.29.29.29 gw=192.168.10.1 cost=17ms
//   [DNSG] sendto FAIL sent=-1 errno=12   ← ENOMEM，core1 worker 里连一个 UDP 包都发不出去
//   [NET]  dns fail ... cost=13652ms
//   而同一时刻 core0 的 NTP 域名解析、宿主机同网段 UDP 53 全部正常。
// 结论：在 core1 播放 worker（低堆 + socket/PBUF 池被 Web/PCM/NTP 占用）里做
//   lwIP DNS/UDP 查询会被资源击穿。故在开机 core0、网络刚连、socket 池最干净时
//   一次性解析默认 host 并写入 dnsCache；播放会话直接命中缓存，worker 全程不碰 DNS。
//   这也顺带根治了「DNS 拖慢会话 → 首帧超时误判 → 15s 看门狗」整条链。
void radioWarmupDns() {
  if (WiFi.status() != WL_CONNECTED) return;
  dns_clear_cache();
  const char* host = "lhttp.qingting.fm";   // 默认电台表绝大多数台共用此 host
  IPAddress ip;
  const uint32_t t0 = millis();
  bool ok = radioDnsQueryUdpGw(host, ip) && ipIsValid(ip);
  if (!ok) {
    ip = IPAddress(0, 0, 0, 0);
    ok = WiFi.hostByName(host, ip) && ipIsValid(ip);
  }
  if (ok) {
    dnsCacheHost = host; dnsCacheIp = ip; dnsCacheMs = millis();
    dlogf("[NET] warmup DNS %s -> %s cost=%lums (core0, cached)",
          host, ip.toString().c_str(), (unsigned long)(millis() - t0));
  } else {
    dlogf("[NET] warmup DNS FAILED %s cost=%lums (session will retry)",
          host, (unsigned long)(millis() - t0));
  }
}

// 打开一个 HTTP 连接并跳过响应头；返回 true 表示可读 body（内部实现）
static bool radioHttpOpenOnce(WiFiClient& c, const String& url, int timeoutMs) {
  String host, path;
  int port = 80;
  if (!radioParseUrl(url, host, port, path)) return false;
  IPAddress ip;
  if (dnsCacheValid(host)) {
    ip = dnsCacheIp;
  } else {
    // v1.7.20：统一走 radioDnsResolve（hostByName 无效时 UDP 直查公共 DNS 兜底）
    if (!radioDnsResolve(host.c_str(), ip)) {
      dnsCacheDrop();
      radioHlsInfoSet("dns fail"); dlogf("[NET] dns fail/invalid %s -> %s", host.c_str(), ip.toString().c_str()); return false;
    }
    dnsCacheHost = host;
    dnsCacheIp = ip;
    dnsCacheMs = millis();
  }
  if (!c.connect(ip, port, timeoutMs)) { radioHlsInfoSet("tcp fail"); dnsCacheDrop(); dlogf("[NET] tcp fail %s:%d", host.c_str(), port); return false; }
  c.setNoDelay(true);
  c.print(String("GET ") + path + " HTTP/1.0\r\n" +
          "Host: " + host + "\r\n" +
          "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n" +
          "Accept: */*\r\n" +
          "Connection: close\r\n\r\n");
  // 跳头（只要还有缓冲数据就继续读，避免服务器 close 后 connected() 变 false）
  String line;
  unsigned long t0 = millis();
  while ((c.connected() || c.available()) && millis() - t0 < timeoutMs) {
    if (!c.available()) { delay(2); continue; }
    int ch = c.read();
    if (ch < 0) { delay(2); continue; }              // 读失败也让出，禁止自旋
    if (ch == '\r') continue;
    if (ch == '\n') { if (line.length() == 0) return true; line = ""; continue; }
    if (line.length() < 100) line += (char)ch;   // ★ 同上：必须 (char)ch
  }
  radioHlsInfoSet("no header");
  dlogf("[NET] no header %s", host.c_str());
  return false;
}

// 对偶发丢包/瞬断：失败后快速重试一次（间歇性 no header 的有效穿透）
static bool radioHttpOpen(WiFiClient& c, const String& url, int timeoutMs = 4000) {
  if (radioHttpOpenOnce(c, url, timeoutMs)) return true;
  c.stop();
  c = WiFiClient();
  delay(60);
  return radioHttpOpenOnce(c, url, timeoutMs);
}

// 解码管线（HLS/TS 拉流 + MP3/AAC 解码 → PCM）：
// 依赖上方 dacPushSample/dacSetRate/radioVolume/radioHttpOpen 等定义
#include "radio_decoder.h"

// ICY 元数据（StreamTitle → radioTitle；过滤非 ASCII，屏上无 UTF-8 字库）
static void radioParseMeta() {
  radioMetaBuf[radioMetaBufLen < 255 ? radioMetaBufLen : 255] = 0;
  const char* p = strstr(radioMetaBuf, "StreamTitle='");
  if (!p) return;
  p += 13;
  const char* e = strchr(p, '\'');
  if (!e) return;
  int len = (int)(e - p);
  if (len <= 0) { radioTitleSet(""); return; }
  char t[72];
  if (len > 70) len = 70;
  int j = 0;
  for (int i = 0; i < len; i++) {         // 过滤非 ASCII（屏上无 UTF-8 字库）
    if ((unsigned char)p[i] >= 0x80) continue;
    t[j++] = p[i];
  }
  t[j] = 0;
  radioTitleSet(t);
}

// ---------------- 常驻播放任务（radio-esp32-kit RadioWorker 模型） ----------------
// 切台 = 登记请求 + 递增代际 + 任务通知唤醒；任务全生命周期只创建一次，
// 不再每台 xTaskCreate/自杀（防内部 RAM 碎片化导致切台哑掉）。
// v1.7.20：radioGen/radioStopReq 已前移到 DNS 区（769 行附近）定义，此处不再重复。
static volatile int radioWant = -1;         // 待播台号（-1=空闲）
static volatile bool radioPlayRun = false;
static volatile uint32_t radioBeat = 0;    // worker 心跳（每圈 +1，loop 侧 1Hz 读：判断死活）
// ★ RTC 掉电不丢的卡点标记：看门狗/复位后 boot 时打印，直接定位卡死位置
#include <esp_attr.h>
#include <soc/rtc.h>
RTC_NOINIT_ATTR uint32_t radioStepMagic;
RTC_NOINIT_ATTR char radioLastStep[24];
RTC_NOINIT_ATTR int32_t radioWdtAddErr;    // 0=软看门狗启用（v1.7.10 起不再订阅硬件 TWDT）
// v1.7.21：radioWdtFeedMs / radioStuckReq / RADIO_WDT_FEED 已前移到 774 行（DNS 区之前），此处不再重复定义
#define RADIO_STEP_MAGIC 0x52414431u       // 'RAD1'
static void radioStep(const char* s) {
  radioStepMagic = RADIO_STEP_MAGIC;
  strncpy(radioLastStep, s, sizeof(radioLastStep) - 1);
  radioLastStep[sizeof(radioLastStep) - 1] = 0;
}
static TaskHandle_t radioTaskH = nullptr;
static size_t radioRingSize = 0;            // 网络环容量（运行时按内存规划）
static size_t radioPrimeBytes = 0;          // 开播预缓冲

// 一趟播放会话：连接 → 头解析 → 预缓冲 → 拉流解码 → 断流自愈重连。
// 只有 gen 未变时才允许写 radioState；退出前自己收尾（关连接/解码器/音频）。
static void radioSession(int idx, uint32_t myGen) {
  const String url = radioStations[idx].url;
  const String name = radioStations[idx].name;
  const bool pcmUrl = (radioKind[idx] == RS_PCM);
  dlogf("[RADIO] session '%s' gen=%lu heap=%lu largest=%lu", name.c_str(), (unsigned long)myGen,
        (unsigned long)ESP.getFreeHeap(), (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

  for (;;) {  // ---- 断流重连环（蜻蜓免费源间歇停发，最多 5 次）----
    if (myGen != radioGen || radioStopReq) return;

    // ---- 连接 + 响应头 ----
    radioClose();
    String host, path;
    int port = 80;
    bool useTls = false;
    if (!radioParseUrl(url, host, port, path, useTls)) {
      if (myGen == radioGen) { radioState = RADIO_ERROR; radioHlsInfoSet("bad url"); }
      return;
    }
    IPAddress ip;
    if (dnsCacheValid(host)) ip = dnsCacheIp;
    else {
      RADIO_WDT_FEED();                  // DNS（首次最长 ~10s）前打点
      radioStep("dns");
      // v1.7.20：UDP 直查公共 DNS 优先，hostByName 兜底；查询期间可被切台/停止打断
      if (!radioDnsResolve(host.c_str(), ip, myGen)) {
        if (myGen != radioGen || radioStopReq) return;  // 被切台/停止中止，不写错误状态
        dnsCacheDrop();
        if (myGen == radioGen) { radioState = RADIO_ERROR; radioHlsInfoSet("dns fail"); }
        dlogf("[NET] dns fail/invalid %s -> %s", host.c_str(), ip.toString().c_str());
        return;
      }
      dnsCacheHost = host; dnsCacheIp = ip; dnsCacheMs = millis();
    }
    // v1.7.19：记录本次解析到的边缘 IP——bad status/tcp fail 时据此判断是否为
    //   CDN 边缘节点黑洞化/限流（同一 host 换 IP 即好）；/api/log 可直接读到。
    dlogf("[NET] connect %s -> %s:%d", host.c_str(), ip.toString().c_str(), port);
    // ★ v1.7.14：出口对 80 明文 HTTP 大流量限速（实测：HTTPS 264KB 完整拉取、HTTP 10KB 即卡死，
    //   小体积 HTTP 正常）→ https 源改走 TLS/443。TLS 握手峰值 ~25KB 堆：先握手（小缓冲压峰）
    //   再预分配解码器；明文 HTTP 源保持「先预分配解码器再连接」的原序。
    Client* rc = nullptr;
    bool tableReleased = false;
    if (useTls) {
      radioStep("tls");
      RADIO_WDT_FEED();                      // TLS 握手（≤5s）前打点
      radioTableRelease(); tableReleased = true;   // v1.7.31：无预留块，临时卸表给 mbedtls 双 16.4KB 缓冲腾连续块
      radioTls.setInsecure();                // 公共电台流不做证书校验（省堆、避免 SNI/时间偏差误拒）
      if (!radioTls.connect(host.c_str(), port, 5000)) {   // 按主机名连接 → 自动 SNI（按 IP 连无 SNI，边缘节点拒握手）
        char eb[96] = {0};
        radioTls.lastError(eb, sizeof(eb) - 1);
        if (tableReleased) { radioDefaults(); tableReleased = false; }
        radioHlsInfoSet("tls fail"); dnsCacheDrop();
        dlogf("[NET] tls fail %s:%d heap=%lu largest=%u err=%s", host.c_str(), port, (unsigned long)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), eb);
        goto giveup_or_retry;
      }
      rc = &radioTls;
      radioTls.setTimeout(1000);
      RADIO_WDT_FEED();                      // 握手后打点，再进解码器预分配/头解析
      dlogf("[NET] tls up %s heap=%lu largest=%u", host.c_str(), (unsigned long)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    // ★ v1.7.9：解码器在 TCP 连接前预分配。串口回溯实锤：连接后 lwip pbuf/头部 String 会把堆切碎，
    //   此时 begin() 内 new 失败 → bad_alloc → terminate → abort 重启（reset=4，last step=hdr）。
    if (!pcmUrl) {
      radioStep("dec");
      decStartMp3();
      if (!decMp3On && !tableReleased) {           // ★ v1.7.17：堆碎片把开机 36.8KB 大块蚕食到 ~30KB 时解码器分块装不下 →
        radioTableRelease(); tableReleased = true; //   临时卸载电台表（开机连续分配的 ~15KB 合并成整块）
        decStartMp3();                            //   重试一次
        radioDefaults(); tableReleased = false;    //   立即重建（解码器已落位）
      }
      if (!decMp3On) {                     // begin 失败（堆不足）：干净报 ERROR，不碰网络
        if (myGen == radioGen) radioHlsInfoSet("low mem");
        dlogf("[RADIO] decoder prealloc failed heap=%lu largest=%u", (unsigned long)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        if (tableReleased) { radioDefaults(); tableReleased = false; }
        return;
      }
    }
    if (tableReleased) { radioDefaults(); tableReleased = false; }   // TLS+解码器已落位，重建电台表
    if (!rc) {
      radioStep("tcp");
      RADIO_WDT_FEED();                     // connect（≤3s）前打点
      bool tcpOk = radioClient.connect(ip, port, 3000);
      if (!tcpOk) {
        // v1.7.21：不再 dnsCacheDrop()。实机该 host 只有 1 个 A 记录 123.60.16.94，
        //   重解析换不出新 IP，反而每轮重连都要再走一次无界 hostByName（放大 15s
        //   卡死/看门狗误判）。保留缓存，让退避后直接重试 connect，更快自愈。
        dlogf("[NET] tcp fail %s:%d ip=%s heap=%lu mtu=%d",
              host.c_str(), port, ip.toString().c_str(),
              (unsigned long)ESP.getFreeHeap(), (int)wifiStaMtu());
        radioHlsInfoSet("tcp fail");
        // ★ v1.7.25：connect 失败也必须 RST 关闭半开的 radioClient，否则失败的 PCB
        //   残留在 lwIP 池里，反复重连累计耗尽 → 第 7 次起永久连不上（实机已复现）。
        radioClose();
        goto giveup_or_retry;
      }
      RADIO_WDT_FEED();                     // connect 后打点，再进头解析
      dlogf("[DBG] TCP connected, setting opts");
      radioClient.setNoDelay(true);
      // v1.7.38：读超时 300ms → 60ms。铁证：worker 主循环把 decFeed 放在每圈末尾，
      //   read 阻塞 300ms 期间输出环只出不进（44.1kHz 消耗 13KB），若网络正好空窗
      //   就直接打穿缓冲 → 偶发卡顿（60s 实测 3 次 130~310ms 空转）。
      //   缩短到 60ms 后循环密集，输出环每次只掉 2.6KB 就被补回，水位稳定在 70%。
      radioClient.setTimeout(60);
      rc = &radioClient;
    }
    dlogf("[DBG] sending GET request (%u bytes)", (unsigned)(path.length() + host.length() + 60));
    rc->print(String("GET ") + path + " HTTP/1.0\r\n" +
              "Host: " + host + "\r\n" +
              // v1.7.17：实测蜻蜓边缘对 movecar-radio/1.0 UA 静默（连上但不回包）；diag 可正常收流
              // （同机同 IP 的 /api/net（UA=diag）对照验证）；且不请求 Icy-MetaData
              "User-Agent: diag\r\n" +
              "Connection: close\r\n\r\n");
    dlogf("[DBG] GET sent, entering header loop");
    RADIO_WDT_FEED();

    {
      int metaInt = 0;
      bool isPcm = pcmUrl;
      bool chunked = false;                  // 对端强制 chunked 时解包（兑底，正常不应出现）
      String line, statusLine;
      unsigned long t0 = millis();
      radioStep("hdr");
      int hdrAvailLog = 0;
      // v1.7.29：去掉 available() 门槛——实机 worker 里 available() 恒 0 导致 read()
      //   永不调用（loop 的 rawsock 直接 read 能拿 499B）。改为直接阻塞 read，
      //   靠 SO_RCVTIMEO(300ms) 限时 + 4s 总超时兜底。
      while (millis() - t0 < 4000) {
        int ch = rc->read();
        if (ch < 0) {
          if (++hdrAvailLog == 1) dlogf("[NET] hdr wait data conn=%d (首帧未到)", (int)rc->connected());
          vTaskDelay(1); RADIO_WDT_FEED(); continue;                      // 读失败/超时也让出+喂狗
        }
        if (ch == '\r') continue;
        if (ch == '\n') {
          if (line.length() == 0) break;
          if (statusLine.length() == 0) statusLine = line;
          String low = line; low.toLowerCase();
          if (low.startsWith("icy-metaint:")) metaInt = line.substring(12).toInt();  // ★ 修复：偏移 12（旧版 11 连冒号一起转 → 恒 0）
          if (low.startsWith("transfer-encoding:") && low.indexOf("chunked") >= 0) chunked = true;
          if (low.startsWith("content-type:")) {
            String ct = low.substring(13);
            if (ct.indexOf("pcm") >= 0 || ct.indexOf("l16") >= 0 || ct.indexOf("wav") >= 0) isPcm = true;
          }
          line = "";
          continue;
        }
        if (line.length() < 120) line += (char)ch;   // ★ 必须转 char：int 重载会把 ASCII 码拼成十进制文本（本次 ERROR 根因）
      }
      // 非 200（错误页/重定向）不再当音频喂解码器（喂了会长时间杂音）
      if (!statusLine.startsWith("ICY 200") && statusLine.indexOf(" 200") < 0) {
        radioHlsInfoSet(statusLine.length() ? ("http " + statusLine.substring(0, 12)) : String("no header"));
        dlogf("[NET] bad status [%s]", statusLine.c_str());
        dnsCacheDrop();                        // v1.7.11：旧边缘节点黑洞化（回空/错码）→ 下次重连重新解析
        radioClose();
        goto giveup_or_retry;
      }
      if (myGen != radioGen || radioStopReq) { radioClose(); return; }   // 头解析最长 4s：期间被停止则不再启解码器

      // ---- 流状态初始化 ----
      dlogf("[NET] hdr ok status=[%s] metaInt=%d chunked=%d isPcm=%d decOn=%d",
            statusLine.c_str(), metaInt, chunked, isPcm, decMp3On);  // v1.7.20 诊断
      radioMetaInt = metaInt;
      radioIcyAudioLeft = metaInt;
      radioIcyMetaLen = 0;
      radioMetaBufLen = 0;
      radioTitleSet("");
      decMp3Ring.reset();
      if (isPcm) {
        if (decMp3On) decMp3Release();         // v1.7.19：PCM 直通真正需要让出 MP3 解码器内存时单独释放
        radioAudioBegin();                    // PCM 直通需立即开 DAC
        if (myGen == radioGen) {
          radioState = radioAudioOK ? RADIO_PLAYING : RADIO_NODEC;
          radioHlsInfoSet("PCM passthru");
        }
      } else {
        if (!decMp3Ring.ready()) {            // 缓冲没分出来：明确拒绝而不是空指针
          if (myGen == radioGen) { radioState = RADIO_ERROR; radioHlsInfoSet("no ring"); }
          dlogf("[RADIO] ring not ready, refuse play");
          radioClose();
          return;
        }
        if (!decMp3On) {                      // 正常已在连接前预分配（v1.7.9）；此处仅兼底
          decStartMp3();
          if (!decMp3On) { radioClose(); return; }   // begin 失败（堆不足），状态已置 ERROR
        }
        radioStep("dec");
        decFirstFrameMs = 0;                        // 重连后让下一帧重新触发首帧回调（置回 PLAYING / 清重连计数）
        if (myGen == radioGen) radioState = RADIO_CONNECTING;
      }

      unsigned long lastData = millis();
      unsigned long lastBufUpd = 0;
      bool primed = isPcm;                    // PCM 直通无需预缓冲
      const unsigned long primeStart = millis();
      // v1.7.21 根因修复：首帧超时必须从【响应头读完、进入拉流主环】起算，
      //   绝不能用 sessStart（会话起点，含 DNS/connect/阶梯重连退避）。
      //   实机 verify_v1720_noabort.txt:39-40：TCP 刚 connect 成功就立刻打印
      //   "no first frame in 12s -> NODEC"、beat=1（主环只转 1 圈），因为前两次
      //   tcp fail 的 3s/12s 退避早已把 12s 预算耗光。这就是 LINKED/NO CODEC、
      //   "连上了但没声音"、first data 从未出现的真因。每次重连进入本块都会重置。
      const unsigned long streamStart = millis();
      const size_t primeTarget = radioPrimeBytes;
      const size_t ringCap = radioRingSize ? radioRingSize : 1;

      // ---- 拉流-解码主环（1KB 块读 → [去chunk] → ICY剥离 → 环形缓冲 → 解码）----
      uint8_t buf[1024];                      // playbook #10：一次读 1KB
      uint8_t aud[1024];                      // 剥离后的纯音频（攒块入环）
      int readFails = 0;                      // 连续读失败计数（available>0 却 read≤0 的异常态）
      // chunked 解包状态：-1=读块长度行, >0=块数据剩余, 0=跳块尾 CRLF
      int chunkRemain = -1, chunkSkip = 0;
      String chunkSizeLine = "";
      bool chunkExt = false, chunkEnd = false;
      int an = 0;                             // aud 攒块游标
      // 单字节出口：ICY 剥离（若服务器主动下发）或纯音频入环
      auto stripByte = [&](uint8_t b) {
        if (radioMetaInt <= 0) { aud[an++] = b; }
        else if (radioIcyAudioLeft > 0) { radioIcyAudioLeft--; aud[an++] = b; }
        else if (radioIcyMetaLen == 0) {
          radioIcyMetaLen = b * 16;
          radioMetaBufLen = 0;
          if (radioIcyMetaLen == 0) radioIcyAudioLeft = radioMetaInt;
        } else {
          if (radioMetaBufLen < 255) radioMetaBuf[radioMetaBufLen++] = (char)b;
          radioIcyMetaLen--;
          if (radioIcyMetaLen == 0) { radioParseMeta(); radioIcyAudioLeft = radioMetaInt; }
        }
        if (an >= (int)sizeof(aud)) { decMp3Ring.push(aud, an); an = 0; }
      };
      while (myGen == radioGen && !radioStopReq && !chunkEnd) {
        radioBeat++;
        radioStep("read");
        // v1.7.29：直接阻塞 read（SO_RCVTIMEO 限时），不走 available() 门槛
        //   （worker 里 available 恒 0 会漏读所有数据）。
        {
          int got = rc->read(buf, sizeof(buf));
          if (got > 0) {
            if (radioBytes == 0) dlogf("[RADIO] first data got=%d isPcm=%d chunked=%d metaInt=%d", got, isPcm, chunked, radioMetaInt);  // v1.7.20 诊断
            readFails = 0;
            radioBytes += got;
            lastData = millis();
            if (isPcm) {
              radioWritePCM(buf, got);        // PCM 直通整块转发（保持 4 字节帧对齐）
            } else if (!chunked) {
              for (int i = 0; i < got; i++) stripByte(buf[i]);
            } else {
              // ---- chunked 传输层：解出纯流字节再进 stripByte ----
              for (int i = 0; i < got; i++) {
                uint8_t b = buf[i];
                if (chunkRemain < 0) {        // 十六进制块长度行（可含 ";扩展"，忽略）
                  if (b == '\n') {
                    chunkRemain = (int)strtol(chunkSizeLine.c_str(), nullptr, 16);
                    chunkSizeLine = ""; chunkExt = false; chunkSkip = 0;
                    if (chunkRemain == 0) { chunkEnd = true; break; }   // 0 长度块 = 正常收尾
                    continue;
                  }
                  if (b == '\r') continue;
                  if (b == ';') { chunkExt = true; continue; }
                  if (!chunkExt && chunkSizeLine.length() < 12) chunkSizeLine += (char)b;
                  continue;
                }
                if (chunkRemain > 0) { chunkRemain--; stripByte(b); continue; }
                if (chunkSkip < 2) { chunkSkip++; continue; }   // 跳块尾 CRLF
                chunkRemain = -1; chunkSkip = 0;
              }
            }
            if (an > 0 && !isPcm) { decMp3Ring.push(aud, an); an = 0; }
            if (!primed) {
              // 预缓冲（playbook #6）：攒够 primeTarget 或 3s 超时才开始解码
              if (decMp3Ring.avail() >= primeTarget || millis() - primeStart > 3000) {
                primed = true;
                dlogf("[RADIO] primed %u B in %lums", (unsigned)decMp3Ring.avail(), millis() - primeStart);
              }
            }
          } else {
            // v1.7.29：阻塞 read 返回 <=0 = 超时(SO_RCVTIMEO)或断开。
            if (!rc->connected()) break;         // 服务器断开 → 重连
            if (++readFails >= 100) {             // v1.7.38：100×60ms ≈ 6s 无数据 → 断线重连（原 20×300ms 等俦时长）
              radioHlsInfoSet("read err");
              dlogf("[NET] read fail x%d", readFails);
              break;
            }
          }
        }
        // v1.7.34 根因修复：解码独立于网络读取节奏。
        //   旧版 decFeed 关在 if(got>0) 内，网络空窗期(read<=0)即使输入环有十几 KB
        //   存粮也不解码 → 输出环耗尽 → DAC 空转把采样拉长 →「第一句正常、之后沙哑卡顿」。
        //   实机 diag_sandy 铁证：underrun 严格跟随 kbps=0 暴涨（10→16 万）。
        //   现在每趟都解码，输入环(32KB≈2s)作为主 jitter buffer 持续喂 DAC。
        if (primed && !isPcm) { radioStep("decfeed"); decFeed(decMp3, decMp3Ring); }
        vTaskDelay(1);                        // ★ 每趟必让出：无论读到与否都不许自旋
        RADIO_WDT_FEED();                  // 拉流/解码期间持续打点

        // 缓冲水位（UI 的 BUF 条，250ms 节流）
        if (millis() - lastBufUpd > 250) {
          lastBufUpd = millis();
          radioBufPct = isPcm ? 100 : (int)(decMp3Ring.avail() * 100 / ringCap);
        }
        // 断流：TCP 活着但 6s 无新数据 → 重连
        if (millis() - lastData > 6000) {
          radioHlsInfoSet("stalled");
          dlogf("[RADIO] stall 6s, reconnect");
          break;
        }
        // 首帧超时：从进入拉流环起 12s 没解出音频 → 判无法解码（v1.7.21：基准由
        //   sessStart 改为 streamStart；超时后走重连自愈，而不是直接 return 终止会话，
        //   避免某个坏边缘节点一次无数据就永久停在 NODEC）
        if (!isPcm && decFirstFrameMs == 0 && millis() - streamStart > 12000) {
          dlogf("[RADIO] no first frame in 12s (since hdr) bytes=%lu -> reconnect",
                (unsigned long)radioBytes);
          radioHlsInfoSet("no audio");
          radioClose();
          break;
        }
      }
    }
    // 本轮连接结束：gen 未变 → 重连同一台
    if (myGen != radioGen || radioStopReq) return;

  giveup_or_retry:
    if (radioStuckReq) {                        // v1.7.10：被软看门狗解救（socket 已被 loop 关闭）→ 干净收尾
      if (myGen == radioGen) { radioState = RADIO_ERROR; radioHlsInfoSet("stuck"); }
      dlogf("[RADIO] session aborted by soft watchdog (step=%s)", radioLastStep);
      radioClose();
      decStopAll();
      radioAudioEnd();
      return;
    }
    if (myGen != radioGen || radioStopReq) return;
    if (++radioRetry > 5) {
      if (myGen == radioGen) { radioState = RADIO_ERROR; if (!radioHlsRaw[0]) radioHlsInfoSet("stream dead"); }
      dlogf("[RADIO] give up after %d retries", radioRetry);
      radioClose();
      decStopAll();
      radioAudioEnd();
      return;
    }
    {
      // ★ v1.7.18：蜻蜓边缘对短时多次连接限速（实测 16s 内 6 连即被拒；单发连接 ~3 分钟后即恢复）。
      //   阶梯 3/12/30/60/120s，总跨度 ~3.7 分钟覆盖冷却窗口；期间喂狗并响应切台/停止。
      static const uint32_t kBackoff[5] = {3000, 12000, 30000, 60000, 120000};
      const uint32_t backoffMs = kBackoff[radioRetry - 1];
      dlogf("[RADIO] auto reconnect #%d in %lums", radioRetry, (unsigned long)backoffMs);
      const unsigned long until = millis() + backoffMs;
      while ((int32_t)(until - millis()) > 0) {
        if (radioGen != myGen || radioStopReq) return;
        RADIO_WDT_FEED();
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      if (radioGen != myGen || radioStopReq) return;
    }
  }
}

// 常驻任务：整个固件生命周期只创建一次；空闲时 100ms 轮询兜底 + 通知唤醒
static void radioWorker(void*) {
  bool needDacOff = false;   // v1.7.36：会话结束后待关 DAC 标志（停止/自然结束时置位）
  for (;;) {
    uint32_t myGen = radioGen;
    int idx = radioWant;
    if (idx < 0) {
      radioPlayRun = false;
      // v1.7.36：idle 时若上一会话是「停止/自然结束」，在此安全关 DAC（worker 上下文，
      //   避免 loop 跨核触碰 DAC/解码器）。切台路径不会置位，故 DAC 保持无缝。
      if (needDacOff) { radioAudioEnd(); needDacOff = false; }
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
      continue;
    }
    radioWant = -1;
    if (radioGen != myGen) continue;      // 快照期间又被切台/停止：作废重取
    radioStopReq = false;                 // 新会话开始前清停止标记（否则刚开播就退出）
    radioStuckReq = false;                // v1.7.10：清软看门狗标记
    radioPlayRun = true;
    radioRetry = 0;
    // ★ v1.7.10：不再订阅硬件 TWDT（5s 太紧：DNS≤10s / connect 3s / send 1s 等有界阻塞叠加实测超 5s → abort 重启）。
    //   改为软看门狗：worker 每圈 RADIO_WDT_FEED() 打点，radioLoop 发现 15s 无打点则跨任务关 socket 解除阻塞。
    radioWdtAddErr = 0;
    RADIO_WDT_FEED();
    radioStep("session");
    radioSession(idx, myGen);
    radioWdtFeedMs = 0;                    // 会话结束，停止软看门狗监控
    radioPlayRun = false;
    radioClose();                          // 会话结束后由 worker 自己关连接
    // ★ v1.7.36：会话收尾统一在 worker 上下文完成，loop 不再阻塞等待（消除跨核并发 panic）。
    decStopAll();                          // 重置解码器（MP3 warmup 常驻，reset 不分配内存）
    if (radioWant < 0) {
      needDacOff = true;                   // 停止 / 自然结束 → 下一轮 idle 关 DAC
      dacActive = false;                   // v1.7.37：立即停止统计空转，ISR 转中点静音
    } else {
      // 切台 → 保持 DAC 运行（避免功放反复开关的电流冲击/欠压），清掉旧台残留 PCM；
      //   dacActive=false 让新台连接期输出静音且不计 underrun，首帧到来自动置真。
      dacHead = 0; dacTail = 0; audioUnderruns = 0; needDacOff = false; dacActive = false;
    }
    dlogf("[RADIO] worker stack hwm=%u B", (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
  }
}

// 分配网络环 + 创建常驻播放任务（radioLoad 时首次调用；并可在选台前重试——开机堆紧张时首次可能失败）
void radioWorkerStart() {
  if (!decMp3Ring.ready()) {
    const size_t psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    const bool hasPsram = psram >= (2u * 1024 * 1024);
    radioRingSize = hasPsram ? 512 * 1024 : 32 * 1024;   // 无 PSRAM：32KB≈4s@64kbps（原 48KB 把运行时堆压到 53KB/最大块 30KB，
                                                          // 解码器分配易触顶；本机同时跑 TFT/Web/GPS，取 32KB 更稳）
    radioPrimeBytes = 20 * 1024;                          // ≈2.5s @64kbps
    size_t cap45 = radioRingSize * 45 / 100;              // 预缓冲不得超过环的 45%（否则攒不满）
    if (radioPrimeBytes > cap45) radioPrimeBytes = cap45;
    if (radioPrimeBytes < 4 * 1024) radioPrimeBytes = 4 * 1024;

    uint8_t* r = (uint8_t*)heap_caps_malloc(radioRingSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) r = (uint8_t*)heap_caps_malloc(radioRingSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!r && radioRingSize > 32 * 1024) {                // 逐级回退 32KB
      radioRingSize = 32 * 1024;
      cap45 = radioRingSize * 45 / 100;
      if (radioPrimeBytes > cap45) radioPrimeBytes = cap45;
      r = (uint8_t*)heap_caps_malloc(radioRingSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    decMp3Ring.bind(r, radioRingSize);
    dlogf("[RADIO] ring=%u B prime=%u psram=%u tier=%s heap=%lu",
          (unsigned)radioRingSize, (unsigned)radioPrimeBytes, (unsigned)psram,
          hasPsram ? "psram" : "internal", (unsigned long)ESP.getFreeHeap());
  }
  // ★ v1.7.19 核心：开机堆最干净时预热 MP3 解码器并常驻（实锤 low mem 根因修复）。
  //   放在环分配后、建任务前——此刻 heap 最高、连续块最大，begin() 必成。
  //   之后切台/停止只 reset，不再 end()/begin()，彻底避开运行时碎片导致的
  //   「largest=31732 卡边界 → begin FAILED → low mem → beat=0 → 无声」。
  decMp3Warmup();
  if (radioTaskH) return;

  if (xTaskCreatePinnedToCore(radioWorker, "radioPlay", RADIO_PLAY_STACK, nullptr,
                              RADIO_PLAY_PRIO, &radioTaskH, RADIO_PLAY_CORE) == pdPASS) {
    dlogf("[RADIO] worker ready core=%d prio=%d", RADIO_PLAY_CORE, RADIO_PLAY_PRIO);
  } else {
    radioTaskH = nullptr;
    dlogf("[RADIO] worker create FAILED");
  }
}

// ---------------- 选台 / 停止（loop 任务调用；worker/HLS 由内部调度） ----------------
void radioStop() {
  // 先递增代际再登记请求：worker 靠它判断「快照作废」，顺序反了会出现停了又响
  radioGen++;
  radioWant = -1;
  radioStopReq = true;
  if (radioTaskH) xTaskNotifyGive(radioTaskH);
  // HLS 状态机跑在 loop 任务（与 radioStop 同核），可安全在此重置；
  //   否则从 HLS 台切到 ICY 台后，radioLoop 仍会继续 hlsStep() 与 worker 抢网络/解码器。
  if (hlsPhase != HLS_IDLE) hlsReset();
  // ★ v1.7.36 根因修复：绝不在 loop(core1) 里阻塞等待 worker。
  //   旧版 `while(radioPlayRun && ... <4500) delay(2)` 会把 UI/触摸冻结最长 4.5s
  //   （=「切换容易卡顿」）；超时后仍无条件 decStopAll()，与仍在解码的 worker 并发
  //   访问同一解码器 → 堆/状态被撕裂 → panic 复位（=「切台导致系统重启」）。
  //   现改为纯信号：worker 会话结束时在自身上下文安全 decStopAll / radioAudioEnd，
  //   radioWant 决定 DAC 去留（停止=关，切台=保持无缝）。
  // v1.7.37：立即门控静音。切台/停止的瞬间起 ISR 输出中点并停止统计空转，
  //   直到新会话首个 PCM 样本到达（dacPushSample 置真）——消除连接期几万次虚增
  //   与「保持旧电平」造成的慢放/沙哑听感。
  dacActive = false;
  radioState = RADIO_OFF;
  radioTitleSet("");
  radioHlsInfoSet("");
  radioKbps = 0;
  radioBufPct = 0;
  radioKbpsHoldSec = 3;                   // 停止后不再保持旧码率
}

bool radioTune(int idx) {
  radioStop();
  if (idx < 0 || idx >= radioCount) return false;
  radioIndex = idx;
  radioTuneMs = millis();
  radioBytes = 0;
  radioBps = 0;
  radioKbps = 0;
  radioBufPct = 0;
  radioLastBpsWin = millis();
  radioKbpsHoldSec = 0;                   // 新会话：码率从零起算，不沿用上一台

  // --- HLS：沿用 radioLoop 异步状态机（本工程特有保留路径） ---
  if (radioKind[idx] == RS_HLS) {
    hlsStart(radioStations[idx].url);
    radioHlsInfoSet("linking");
    radioState = RADIO_CONNECTING;
    dlogf("[RADIO] tune HLS %s", radioStations[idx].name.c_str());
    return true;
  }

  // --- ICY / PCM：交给常驻 worker（核1/优先级6，不与 UI 抢 loop） ---
  if (!radioTaskH || !decMp3Ring.ready()) {
    radioWorkerStart();                    // 开机堆紧张分配失败时在选台前重试一次
    if (!radioTaskH || !decMp3Ring.ready()) {
      radioState = RADIO_ERROR;
      radioHlsInfoSet("no worker");
      dlogf("[RADIO] tune refused: worker/ring not ready");
      return false;
    }
  }
  radioHlsInfoSet("linking");
  radioState = RADIO_CONNECTING;
  radioGen++;
  radioWant = idx;
  radioBeat = 0;
  dlogf("[RADIO] tune %s (worker gen=%lu)", radioStations[idx].name.c_str(), (unsigned long)radioGen);   // 先打印再唤醒：worker 抢占不死也能看到选台记录
  xTaskNotifyGive(radioTaskH);
  return true;
}

void radioToggle() {
  if (radioState == RADIO_OFF || radioState == RADIO_ERROR) radioTune(radioIndex);
  else radioStop();
}
void radioNext() { if (radioCount) radioTune((radioIndex + 1) % radioCount); }
void radioPrev() { if (radioCount) radioTune((radioIndex + radioCount - 1) % radioCount); }
void radioScroll(int step) {
  if (!radioCount) return;
  int n = radioIndex + step;
  if (n < 0) n = 0;
  if (n >= radioCount) n = radioCount - 1;
  radioIndex = n;                       // 只移动选中项，不重连
}
void radioVolumeStep(int delta) {
  radioVolume += delta;
  if (radioVolume < 0) radioVolume = 0;
  if (radioVolume > 100) radioVolume = 100;
  radioSaveVol();                       // 只写一个 int，不再整表写 NVS（卡顿手册 #9）
}

// ---------------- PC 中继 ----------------
static void radioPcmService() {
  // v1.7.31：仅在无 PCM 客户端时节流轮询（每 loop 调 server.available() 纯属空转，
  //   8-bit 池紧张时放大碎片化）。有客户端时必须全速读取，否则 512B/100ms 会卡音频。
  bool pcmActive = radioPcmCli && radioPcmCli.connected();
  if (!pcmActive) {
    static unsigned long lastPcmPollMs = 0;
    unsigned long nowPcm = millis();
    if (nowPcm - lastPcmPollMs < 100) return;
    lastPcmPollMs = nowPcm;
  }
  if (!radioPcmServerUp) {
    radioPcmServer.begin();
    radioPcmServer.setNoDelay(true);
    radioPcmServerUp = true;
    Serial.printf("[RADIO] PCM link on tcp/%d\n", RADIO_PCM_PORT);
  }
  if (!radioPcmCli || !radioPcmCli.connected()) {
    WiFiClient nc = radioPcmServer.available();
    if (nc) {
      radioStop();                        // 先停 worker/HLS（等收尾）再接管音频
      radioPcmCli = nc;
      radioPcmCli.setNoDelay(true);
      radioAudioBegin();
      radioState = RADIO_PCM_LINK;
      radioTitleSet("PC RELAY");
      Serial.println("[RADIO] PCM client connected");
    }
  }
  if (radioPcmCli && radioPcmCli.connected()) {
    uint8_t buf[512];
    int avail = radioPcmCli.available();
    if (avail > 0) {
      int got = radioPcmCli.read(buf, avail > (int)sizeof(buf) ? (int)sizeof(buf) : avail);
      if (got > 0) { radioBytes += got; radioWritePCM(buf, got); }
    }
  } else if (radioState == RADIO_PCM_LINK) {
    radioState = RADIO_OFF;
    radioTitleSet("");
    radioAudioEnd();
    Serial.println("[RADIO] PCM client gone");
  }
}

// ---------------- 主循环（loop 任务：PC 中继 + HLS 状态机 + 每秒统计） ----------------
void radioLoop() {
  radioTextApply();                       // 把 worker 写入的曲名/状态文本落到 String（loop 任务独占）
  radioPcmService();

  // ★ v1.7.10 软看门狗：worker 会话期 15s 无打点 → 跨任务关闭其 socket，解除 DNS/connect/send 等阻塞调用
  //   （硬件 TWDT 5s 曾被有界网络阻塞叠加击穿 → abort 重启；现在改为可恢复的软看门狗 + 干净 ERROR）
  if (radioPlayRun && radioWdtFeedMs && millis() - radioWdtFeedMs > 15000) {
    dlogf("[RADIO] worker stuck %lus at step=%s -> close socket",
          (unsigned long)((millis() - radioWdtFeedMs) / 1000), radioLastStep);
    radioStuckReq = true;
    RADIO_WDT_FEED();                     // 重置打点，15s 后若仍卡可再次触发
    radioClose();                         // 关闭 socket 使阻塞中的 connect/send/recv 立即返回错误
  }

  // HLS 拉流 + 解码（非阻塞状态机；直连流已移交 worker）
  if (hlsPhase != HLS_IDLE) hlsStep();

  // HLS 首帧看护：20s 仍无首帧才放弃（避免无限重试占用）
  if (radioState == RADIO_CONNECTING && hlsPhase != HLS_IDLE && radioTuneMs &&
      millis() - radioTuneMs > 20000 && decFirstFrameMs == 0) {
    decStopAll();
    radioAudioEnd();
    radioState = RADIO_ERROR;
    radioHlsInfoSet("hls timeout");
    dlogf("[RADIO] HLS no first frame in 20s -> ERROR heap=%lu", (unsigned long)ESP.getFreeHeap());
  }

  // ★ v1.7.22：ERROR 自动恢复看护（从 S3 工程移植）。
  //   前提：处于 ERROR + worker 已空闲（radioPlayRun=false，避免与会话收尾竞争）+ 用户没有在切台。
  //   超过 RADIO_ERROR_RECOVER_MS 且自动恢复次数未耗尽 → 自动重连当前台。
  //   成功播放（state 回 PLAYING/HLS/PCM_LINK）时清零计数，说明网络恢复。
  if (radioState == RADIO_PLAYING || radioState == RADIO_HLS || radioState == RADIO_PCM_LINK) {
    if (radioAutoRecoverCnt) { radioAutoRecoverCnt = 0; dlogf("[RADIO] auto-recover OK, reset counter"); }
    radioErrorSinceMs = 0;
  } else if (radioState == RADIO_ERROR && !radioPlayRun) {
    if (radioErrorSinceMs == 0) {
      radioErrorSinceMs = millis();   // 首次进入 ERROR，开始计时
    } else if (millis() - radioErrorSinceMs > RADIO_ERROR_RECOVER_MS) {
      radioErrorSinceMs = 0;
      if (radioAutoRecoverCnt < RADIO_AUTO_RECOVER_MAX) {
        radioAutoRecoverCnt++;
        dlogf("[RADIO] auto-recover #%d/%d -> retune idx=%d info=%s",
              radioAutoRecoverCnt, RADIO_AUTO_RECOVER_MAX, radioIndex, radioHlsInfo.c_str());
        radioTune(radioIndex);        // 重连当前台；radioTune 内部会 radioStop 清干净状态
      } else {
        dlogf("[RADIO] auto-recover exhausted (%d), stay ERROR (manual intervention)",
              radioAutoRecoverCnt);
      }
    }
  } else {
    radioErrorSinceMs = 0;            // OFF/CONNECTING/NODEC 等状态不计时
  }

  // 每秒统计窗口（radioBytes 由 worker/中继累加，这里算码率后清零）
  unsigned long now = millis();
  if (now - radioLastBpsWin >= 1000) {
    unsigned long dt = now - radioLastBpsWin;
    unsigned long instBps = dt ? (radioBytes * 1000) / dt : 0;
    radioBytes = 0;
    radioLastBpsWin = now;
    // v1.7.37 码率平滑：TCP 是突发式的，某一秒没收到数据并不代表断流，但原始实现
    //   每秒直接覆盖 → kbps 在 0 / 200 之间乱跳，UI 上看着像「连不上流」。
    //   改为 EMA(α=1/3) 平滑 + 最多保持 3 秒：短暂空档沿用上次值，
    //   连续 3 秒无数据才归零（那时才是真断流）。
    if (instBps > 0) {
      radioBps = radioBps ? (radioBps * 2 + instBps) / 3 : instBps;
      radioKbpsHoldSec = 0;
    } else if (radioKbpsHoldSec < 3) {
      radioKbpsHoldSec++;                 // 短暂空档：保持上次码率
    } else {
      radioBps = 0;                       // 连续 3 秒无数据：确认为断流
    }
    radioKbps = (int)(radioBps * 8 / 1000);
    if (radioState == RADIO_PCM_LINK) radioBufPct = 100;
  }
}

const char* radioStateText() {
  switch (radioState) {
    case RADIO_OFF: return "STOPPED";
    case RADIO_CONNECTING: return "CONNECTING";
    case RADIO_PLAYING: return "PLAYING";
    case RADIO_HLS: return "HLS LINKED";
    case RADIO_PCM_LINK: return "PC RELAY";
    case RADIO_NODEC: return "LINKED/NO CODEC";
    default: return "ERROR";
  }
}
