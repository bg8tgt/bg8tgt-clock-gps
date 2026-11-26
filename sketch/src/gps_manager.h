#pragma once
// ============================================================================
// gps_manager.h — ATGM336H GPS：NMEA 解析 / 波特率协商 / 时间同步 / 卫星表 / RGB 灯
// ----------------------------------------------------------------------------
// 本轮（V2）针对"搜星慢 / 精度差 / 时间不同步"的根因修复：
//  [G1] 语句集 bug：$PCAS03 字段序为 GGA,GLL,GSA,GSV,RMC,VTG,ZDA,...
//       原命令 "1,1,1,1,0,1,..." 把 RMC 关成了 0 → 收不到 RMC（无日期/无时间同步），
//       gps_syncSystemTime() 只在 RMC 分支调用 → GPS 校时实际从未生效（只能靠 NTP）。
//       现改为 GGA=1,GLL=0,GSA=1,GSV=1,RMC=1,其余 0，并带 NMEA 校验和。
//  [G2] 波特率：9600 下 2Hz 双模 NMEA 约 1.6KB/s > 960B/s 上限 → 句子上溢丢字/截断。
//       现自动协商到 115200（PCAS01,5），失败自动回退 9600 并把频率降到 1Hz。
//  [G3] 频率 2Hz→5Hz（115200 下），定位收敛与校时反应更快；9600 回退时用 1Hz。
//  [G4] 逐字符 String 拼接 → 定长 char 缓冲，零堆分配；新增 NMEA 校验和校验，
//       杜绝被截断的句子污染经纬度/时间（精度直接提升）。
//  [G5] 校时改为"秒跳变即刻同步"，把无 PPS 情况下的相位误差从 ~0.5s 压到 ≤0.2s。
//  [G6] 卫星表按 (星座,PRN) 去重（原来 GPS/BDS 同号 PRN 互相覆盖），并定时清理。
// ============================================================================
#include <Arduino.h>
#include <sys/time.h>
#include <TFT_eSPI.h>
#include <Preferences.h>

extern TFT_eSPI tft;

// ---------------- GPS 状态 ----------------
bool gps_hasFix = false;
bool gps_timeSynced = false;
bool gps_dateValid = false;
int  gps_satellites = 0;      // GGA：参与定位的卫星数
int  gps_fixQuality = 0;      // GGA 定位质量 0~8
float gps_altitude = 0;  bool gps_altitudeValid = false;
float gps_hdop = 0;      bool gps_hdopValid = false;
double gps_lat = 0, gps_lon = 0;
bool gps_latValid = false, gps_lonValid = false;
char gps_latDir = 'N', gps_lonDir = 'E';
int gps_utc_hour = 0, gps_utc_min = 0, gps_utc_sec = 0;
int gps_year = 2024, gps_month = 1, gps_day = 1;
unsigned long gps_lastFixTime = 0;
unsigned long gps_lastSync = 0;
unsigned long gps_lastNmea = 0;   // 最近一条合法 NMEA 的 millis（诊断用）
uint32_t gps_baud = 9600;
int gpsRxPin = 27;                 // 自动探测后可被改写
int gpsTxPin = 26;
bool gpsPinsDetected = false;
// 本板（ESP32-2432S028R PLUS）没有 GPS 模块，GPIO26 是 AUDIO_IN/DAC、GPIO27 是 CN3 CS
// → 默认关闭 GPS，把 26 让给音频；需要外接 GPS 时通过 /api/gps?en=1 打开
bool gpsEnabled = false;

// ---------------- 卫星表（雷达页数据源） ----------------
#define MAX_SATS 48
struct SatInfo {
  int prn;
  int elevation;       // 0-90
  int azimuth;         // 0-359
  int snr;             // 0-99，0=未跟踪
  char constellation;  // 'G'=GPS 'B'=BDS 'L'=GLO 'A'=GAL
  unsigned long lastSeen;
};
SatInfo gps_sats[MAX_SATS];
int gps_satCount = 0;

// ---------------- NMEA 行缓冲 ----------------
#define GPS_LINE_MAX 128
static char gps_line[GPS_LINE_MAX];
static uint8_t gps_lineLen = 0;
static bool gps_inSentence = false;
static int gps_lastSyncSec = -1;
static unsigned long gps_lastPrune = 0;

static int gps_findSat(char cons, int prn) {
  for (int i = 0; i < gps_satCount; i++) {
    if (gps_sats[i].prn == prn && gps_sats[i].constellation == cons) return i;
  }
  if (gps_satCount < MAX_SATS) {
    int idx = gps_satCount++;
    gps_sats[idx].prn = prn;
    gps_sats[idx].constellation = cons;
    gps_sats[idx].snr = 0;
    gps_sats[idx].elevation = 0;
    gps_sats[idx].azimuth = 0;
    gps_sats[idx].lastSeen = millis();
    return idx;
  }
  return -1;
}

// ---------------- 命令发送（带 NMEA 校验和） ----------------
void gps_sendCmd(const char* body) {
  uint8_t cs = 0;
  for (const char* p = body; *p; p++) cs ^= (uint8_t)*p;
  char line[48];
  snprintf(line, sizeof(line), "$%s*%02X", body, cs);
  Serial1.print(line);
  Serial1.print("\r\n");
}

// ---------------- 波特率协商 ----------------
// 判断一行是不是合法的 NMEA（错误波特率下收到的乱码几乎不可能满足）
static bool gps_lineIsNmea(const char* s, int n) {
  if (n < 12 || s[0] != '$') return false;
  bool comma = false, star = false;
  for (int i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c < 0x20 || c > 0x7E) return false;
    if (c == ',') comma = true;
    if (c == '*') star = true;
  }
  return comma && star;
}

// 以"收到一整条合法 NMEA"为准判定波特率，避免随机 0x24 造成误判
static bool gps_probe(uint32_t baud, uint16_t ms) {
  Serial1.end();
  Serial1.setRxBufferSize(2048);
  Serial1.begin(baud, SERIAL_8N1, gpsRxPin, gpsTxPin);
  char buf[96];
  int n = 0;
  bool got = false;
  unsigned long t0 = millis();
  while (millis() - t0 < ms && !got) {
    while (Serial1.available()) {
      char c = (char)Serial1.read();
      if (c == '$') { n = 0; buf[n++] = c; continue; }
      if (n == 0) continue;
      if (c == '\n') {
        if (gps_lineIsNmea(buf, n)) got = true;
        n = 0;
        if (got) break;
        continue;
      }
      if (c == '\r') continue;
      if (n < (int)sizeof(buf) - 1) buf[n++] = c;
      else n = 0;
    }
    if (!got) delay(1);
  }
  return got;
}

static void gps_flush() {
  while (Serial1.available()) Serial1.read();
  gps_lineLen = 0;
  gps_inSentence = false;
}

// 引脚自动探测：部分板子的 GPS 不在 27/26，逐对试听（每对 320ms，看是否收到合法 NMEA）
static const int8_t gps_pairs[][2] = {
  {27, 26}, {26, 27}, {16, 17}, {17, 16}, {4, 5}, {5, 4}, {18, 19}, {23, 19}
};

static void gps_pinAutodetect() {
  for (uint8_t i = 0; i < sizeof(gps_pairs) / sizeof(gps_pairs[0]); i++) {
    int rx = gps_pairs[i][0], tx = gps_pairs[i][1];
    Serial1.end();
    Serial1.setRxBufferSize(2048);
    Serial1.begin(9600, SERIAL_8N1, rx, tx);
    char buf[96];
    int n = 0;
    bool got = false;
    unsigned long t0 = millis();
    while (millis() - t0 < 320 && !got) {
      while (Serial1.available()) {
        char c = (char)Serial1.read();
        if (c == '$') { n = 0; buf[n++] = c; continue; }
        if (n == 0) continue;
        if (c == '\n') {
          if (gps_lineIsNmea(buf, n)) { got = true; break; }
          n = 0;
          continue;
        }
        if (c == '\r') continue;
        if (n < (int)sizeof(buf) - 1) buf[n++] = c; else n = 0;
      }
      if (!got) delay(2);
    }
    if (got) {
      gpsRxPin = rx; gpsTxPin = tx; gpsPinsDetected = true;
      Serial.printf("[GPS] pins detected RX=%d TX=%d\n", rx, tx);
      return;
    }
  }
  gpsRxPin = 27; gpsTxPin = 26;
  Serial.println("[GPS] pin autodetect: no signal on any pair, fallback RX27/TX26");
}

void gpsLoad() {
  Preferences p;
  p.begin("gps_cfg", true);
  gpsEnabled = p.getBool("en", false);
  gpsRxPin = p.getInt("rx", 27);
  gpsTxPin = p.getInt("tx", 26);
  p.end();
  Serial.printf("[GPS] en=%d rx=%d tx=%d\n", (int)gpsEnabled, gpsRxPin, gpsTxPin);
}

void gpsSetEnabled(bool en, int rx = -1, int tx = -1) {
  gpsEnabled = en;
  if (rx > 0) gpsRxPin = rx;
  if (tx > 0) gpsTxPin = tx;
  Preferences p;
  p.begin("gps_cfg", false);
  p.putBool("en", gpsEnabled);
  p.putInt("rx", gpsRxPin);
  p.putInt("tx", gpsTxPin);
  p.end();
}

void gps_init() {
  gps_lineLen = 0; gps_inSentence = false;
  if (!gpsEnabled) {
    Serial.printf("[GPS] disabled (board has no GPS; GPIO26 used by audio)\n");
    return;
  }
  gps_lastSyncSec = -1;
  gps_satCount = 0;

  // RGB LED：GPIO17=红 GPIO22=绿 GPIO16=蓝（共阴，HIGH=亮）
  //   ★ v1.7.24 修正旧注释笔误（旧写 22=红/16=绿/17=蓝，与实际引脚相反）
  //   与手册 2432S0248R-PLUS 一致：R17 / G22 / B16
  pinMode(17, OUTPUT); pinMode(22, OUTPUT); pinMode(16, OUTPUT);
  digitalWrite(17, LOW); digitalWrite(22, LOW); digitalWrite(16, LOW);

  // 1) 先确认引脚上有数据（9600），再谈波特率
  gps_pinAutodetect();

  // 2) 先探测 115200（上一次已协商过则直接命中，冷启动时仍是 9600）
  if (gps_probe(115200, 400)) {
    gps_baud = 115200;
  } else if (gps_probe(9600, 400)) {
    gps_baud = 9600;
    gps_sendCmd("PCAS01,5");            // 9600 → 115200
    delay(120);
    if (gps_probe(115200, 600)) {
      gps_baud = 115200;
    } else {
      gps_probe(9600, 300);
      gps_baud = 9600;                  // 模块不接受 → 回退
    }
  } else {
    gps_baud = 9600;
    gps_probe(9600, 200);
  }

  // 语句集：GGA(1) GLL(0) GSA(0) GSV(1) RMC(1) VTG(0) ZDA(0) ANT(0)...
  // GSA 只提供 2D/3D 标记，界面不用 → 关闭，省带宽与解析
  gps_sendCmd("PCAS03,1,0,0,1,1,0,0,0,0,0,0,0,0,0,0,0,0");
  delay(60);
  // 输出频率：115200 用 5Hz；回退 9600 用 1Hz（避免再次溢出）
  gps_sendCmd(gps_baud >= 115200 ? "PCAS02,200" : "PCAS02,1000");
  delay(60);
  // GPS + BDS 双模
  gps_sendCmd("PCAS04,5");
  delay(60);
  gps_flush();

  Serial.printf("[GPS] init done RX=%d TX=%d baud=%u %s\n",
                gpsRxPin, gpsTxPin, (unsigned)gps_baud, gps_baud >= 115200 ? "5Hz" : "1Hz");
}

// ---------------- 时间：历法 → epoch ----------------
long gps_daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  long yoe = y - era * 400;
  long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// 秒跳变即同步：无 PPS 时把相位误差从 ~0.5s 压到 ≤1 个语句周期
static void gps_syncSystemTime() {
  if (!gps_dateValid) return;
  long days = gps_daysFromCivil(gps_year, gps_month, gps_day);
  time_t epoch = days * 86400L + gps_utc_hour * 3600L + gps_utc_min * 60L + gps_utc_sec;

  struct timeval tv;
  gettimeofday(&tv, NULL);
  long diff = (long)(epoch - tv.tv_sec);
  bool secondChanged = (gps_utc_sec != gps_lastSyncSec);
  bool tooOld = (millis() - gps_lastSync > 600000UL);

  if (!gps_timeSynced || tooOld || (secondChanged && diff != 0)) {
    tv.tv_sec = epoch;
    tv.tv_usec = 0;
    settimeofday(&tv, NULL);
    gps_lastSyncSec = gps_utc_sec;
    if (!gps_timeSynced) {
      Serial.printf("[GPS] Time synced: %04d-%02d-%02d %02d:%02d:%02d UTC\n",
                    gps_year, gps_month, gps_day, gps_utc_hour, gps_utc_min, gps_utc_sec);
    }
    gps_timeSynced = true;
    gps_lastSync = millis();
  } else if (secondChanged) {
    gps_lastSyncSec = gps_utc_sec;
  }
}

// ---------------- 字段解析辅助 ----------------
static inline int gps_hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// 取下一个逗号分隔字段；无剩余返回空串且 ptr 置空
static char* gps_field(char*& p) {
  static char empty[1] = {0};
  if (!p) return empty;
  char* s = p;
  char* c = strchr(s, ',');
  if (c) { *c = 0; p = c + 1; } else { p = nullptr; }
  return s;
}

static inline int gps_i(const char* s) { return (*s) ? atoi(s) : 0; }

// 手写定点小数解析（最多 4 位小数）：替代 atof，避免链接 strtod/dtoa（约 6KB 库代码）
static double gps_fd(const char* s) {
  if (!s || !*s) return 0.0;
  bool neg = false;
  if (*s == '-') { neg = true; s++; } else if (*s == '+') { s++; }
  uint32_t ip = 0, fp = 0, div = 1;
  int fd = 0;
  while (*s >= '0' && *s <= '9') { ip = ip * 10 + (uint32_t)(*s - '0'); s++; }
  if (*s == '.') {
    s++;
    while (*s >= '0' && *s <= '9' && fd < 4) {
      fp = fp * 10 + (uint32_t)(*s - '0');
      div *= 10;
      fd++;
      s++;
    }
  }
  double v = (double)ip + (double)fp / (double)div;
  return neg ? -v : v;
}

// hhmmss.ss → 时/分/秒
static bool gps_parseTime(const char* t) {
  if (!t || strlen(t) < 6) return false;
  gps_utc_hour = (t[0] - '0') * 10 + (t[1] - '0');
  gps_utc_min = (t[2] - '0') * 10 + (t[3] - '0');
  gps_utc_sec = (t[4] - '0') * 10 + (t[5] - '0');
  return (gps_utc_hour < 24 && gps_utc_min < 60 && gps_utc_sec < 60);
}

// ddmmyy → 年月日
static bool gps_parseDate(const char* t) {
  if (!t || strlen(t) < 6) return false;
  int d = (t[0] - '0') * 10 + (t[1] - '0');
  int m = (t[2] - '0') * 10 + (t[3] - '0');
  int y = (t[4] - '0') * 10 + (t[5] - '0') + 2000;
  if (d < 1 || d > 31 || m < 1 || m > 12) return false;
  gps_day = d; gps_month = m; gps_year = y;
  gps_dateValid = true;
  return true;
}

// 度分格式 → 十进制度
static bool gps_parseCoord(const char* v, const char* dir, int degDigits, double& out, char& outDir, bool& valid) {
  int n = (int)strlen(v);
  if (n < degDigits + 2) return false;
  double deg = 0;
  for (int i = 0; i < degDigits; i++) deg = deg * 10 + (v[i] - '0');
  int ip = (int)(deg + 0.5);
  double mm = gps_fd(v + degDigits);
  double val = ip + mm / 60.0;
  char d = (dir && *dir) ? *dir : 'N';
  if (d == 'S' || d == 'W') val = -val;
  out = val; outDir = d; valid = true;
  return true;
}

// ---------------- 句子处理 ----------------
static void gps_onRMC(char* p) {
  gps_field(p);                        // 报文名
  char* t = gps_field(p);
  char* st = gps_field(p);
  char* lat = gps_field(p);
  char* ns = gps_field(p);
  char* lon = gps_field(p);
  char* ew = gps_field(p);
  gps_field(p); gps_field(p);          // 地面速度 / 航向
  char* dt = gps_field(p);

  if (!gps_parseTime(t)) return;

  if (st[0] == 'A') {
    gps_hasFix = true;
    gps_lastFixTime = millis();
    gps_parseCoord(lat, ns, 2, gps_lat, gps_latDir, gps_latValid);
    gps_parseCoord(lon, ew, 3, gps_lon, gps_lonDir, gps_lonValid);
    if (gps_dateValid) gps_syncSystemTime();
    else if (gps_parseDate(dt)) gps_syncSystemTime();
  } else {
    gps_hasFix = false;
    gps_latValid = false;
    gps_lonValid = false;
  }
}

static void gps_onGGA(char* p) {
  gps_field(p);
  char* t = gps_field(p);
  char* lat = gps_field(p);
  char* ns = gps_field(p);
  char* lon = gps_field(p);
  char* ew = gps_field(p);
  char* q = gps_field(p);
  char* sats = gps_field(p);
  char* hdop = gps_field(p);
  char* alt = gps_field(p);

  gps_parseTime(t);
  gps_fixQuality = gps_i(q);
  gps_satellites = gps_i(sats);

  if (gps_fixQuality >= 1) {
    gps_hasFix = true;
    gps_lastFixTime = millis();
    if (!gps_latValid) gps_parseCoord(lat, ns, 2, gps_lat, gps_latDir, gps_latValid);
    if (!gps_lonValid) gps_parseCoord(lon, ew, 3, gps_lon, gps_lonDir, gps_lonValid);
  } else {
    gps_hasFix = false;
  }

  if (hdop[0]) { gps_hdop = (float)gps_fd(hdop); gps_hdopValid = true; }
  if (alt[0]) { gps_altitude = (float)gps_fd(alt); gps_altitudeValid = true; }

  // RMC 未启用/丢失时的兜底校时（缺日期，需已从 RMC 得到日期）
  if (gps_hasFix && gps_dateValid && !gps_timeSynced) gps_syncSystemTime();
}

static void gps_onGSV(char* p, char cons) {
  gps_field(p);                        // 报文名
  gps_field(p);                        // 总条数
  gps_field(p);                        // 本条序号
  gps_field(p);                        // 视野内卫星总数
  for (int s = 0; s < 4; s++) {
    char* prnS = gps_field(p);
    if (!prnS || !prnS[0]) break;
    char* elS = gps_field(p);
    char* azS = gps_field(p);
    char* snrS = gps_field(p);         // 最后一条可能缺失 → 返回空串
    int prn = gps_i(prnS);
    if (prn <= 0) continue;
    int idx = gps_findSat(cons, prn);
    if (idx < 0) continue;
    gps_sats[idx].elevation = gps_i(elS);
    gps_sats[idx].azimuth = gps_i(azS);
    gps_sats[idx].snr = gps_i(snrS);
    gps_sats[idx].lastSeen = millis();
  }
}

static void gps_handleSentence(char* s) {
  if (s[0] == 0 || s[1] == 0 || s[2] == 0) return;
  char cons = 'G';
  if (s[0] == 'B' && s[1] == 'D') cons = 'B';
  else if (s[0] == 'G' && s[1] == 'L') cons = 'L';
  else if (s[0] == 'G' && s[1] == 'A') cons = 'A';
  const char* type = s + 2;

  if (type[0] == 'R' && type[1] == 'M' && type[2] == 'C') gps_onRMC(s);
  else if (type[0] == 'G' && type[1] == 'G' && type[2] == 'A') gps_onGGA(s);
  else if (type[0] == 'G' && type[1] == 'S' && type[2] == 'V') gps_onGSV(s, cons);
}

// 校验和：$ 与 * 之间所有字节 XOR
static bool gps_checksumOk(char* s) {
  char* star = strchr(s, '*');
  if (!star) return false;
  if (!star[1] || !star[2]) return false;
  int hi = gps_hexval(star[1]), lo = gps_hexval(star[2]);
  if (hi < 0 || lo < 0) return false;
  uint8_t cs = 0;
  for (char* q = s; q < star; q++) cs ^= (uint8_t)*q;
  *star = 0;
  return cs == (uint8_t)((hi << 4) | lo);
}

// ---------------- 主循环解析 ----------------
void gps_parseNMEA() {
  if (!gpsEnabled) return;
  while (Serial1.available()) {
    char c = (char)Serial1.read();
    if (c == '$') {
      gps_inSentence = true;
      gps_lineLen = 0;
      continue;
    }
    if (!gps_inSentence) continue;
    if (c == '\r') continue;
    if (c == '\n') {
      gps_inSentence = false;
      gps_line[gps_lineLen] = 0;
      if (gps_lineLen > 6 && gps_checksumOk(gps_line)) { gps_lastNmea = millis(); gps_handleSentence(gps_line); }
      gps_lineLen = 0;
      // 定时清理 30s 未更新的卫星（不逐句清理，省 CPU）
      if (millis() - gps_lastPrune > 5000) {
        gps_lastPrune = millis();
        int w = 0;
        for (int i = 0; i < gps_satCount; i++) {
          if (millis() - gps_sats[i].lastSeen < 30000) {
            if (w != i) gps_sats[w] = gps_sats[i];
            w++;
          }
        }
        gps_satCount = w;
      }
      continue;
    }
    if (gps_lineLen < GPS_LINE_MAX - 1) gps_line[gps_lineLen++] = c;
    else gps_inSentence = false;       // 超长行丢弃
  }
}

// RGB 状态灯：无卫星红闪 / 搜索中黄(红+绿) / 已定位绿
// 手册映射：RGB_R=GPIO17  RGB_G=GPIO22  RGB_B=GPIO16（原代码 R/B 接反）
void gps_updateLED() {
  if (gps_hasFix) {
    digitalWrite(17, LOW); digitalWrite(22, HIGH); digitalWrite(16, LOW);     // 绿
  } else if (gps_satellites > 0 || gps_satCount > 0) {
    digitalWrite(17, HIGH); digitalWrite(22, HIGH); digitalWrite(16, LOW);    // 黄
  } else {
    bool on = (millis() / 500) % 2;
    digitalWrite(17, on ? HIGH : LOW); digitalWrite(22, LOW); digitalWrite(16, LOW);  // 红闪
  }
}
