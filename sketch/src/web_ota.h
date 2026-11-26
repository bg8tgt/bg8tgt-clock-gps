#pragma once
// ============================================================================
// web_ota.h — Web 升级 + 状态页 + 收音机配置（v1.2）
//   GET  /            状态页（时间/GPS/电池/网络/收音机/内存）
//   GET  /api/status  JSON 状态（供脚本/监控）
//   GET  /update      固件上传页面（Basic Auth）
//   POST /update      固件上传（HTTPUpdateServer）
//   GET  /radio       电台列表 + 编辑
//   POST /radio/save  保存电台（name/url/index）
//   POST /radio/del   删除电台
//   POST /reboot      重启
//   认证：admin / bg8tgt（wifi_manager.h 的 OTA_USER/OTA_PASS）
// ============================================================================
#include <WiFi.h>
#include <Wire.h>
#include <WebServer.h>
#include <HTTPUpdateServer.h>
#include <Update.h>
#include <time.h>
#include "wifi_manager.h"
#include "gps_manager.h"
#include "radio_manager.h"
#include "clock_controller.h"

#define CLOCK_FWVER "v1.7.39"

WebServer* otaServer = nullptr;
HTTPUpdateServer otaUpdater;

// ---------- 小工具 ----------
static String htmlEscape(const String& s) {
  String o; o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '&') o += "&amp;";
    else o += c;
  }
  return o;
}

static String fmtUptime(unsigned long ms) {
  unsigned long s = ms / 1000;
  char b[24];
  sprintf(b, "%lud %02lu:%02lu:%02lu", s / 86400, (s / 3600) % 24, (s / 60) % 60, s % 60);
  return String(b);
}

static void otaFmtCoord(char* out, double v) {
  bool neg = v < 0;
  if (neg) v = -v;
  long ip = (long)v;
  long fp = (long)((v - (double)ip) * 100000.0 + 0.5);
  if (fp >= 100000) { fp -= 100000; ip++; }
  sprintf(out, "%s%ld.%05ld", neg ? "-" : "", ip, fp);
}

static void otaFmtVolt(char* out, float v) {
  long mv = (long)(v * 1000.0f + 0.5f);
  sprintf(out, "%ld.%02ldV", mv / 1000, (mv % 1000) / 10);
}

// ---------- 公共 CSS ----------
static const char* CSS =
  "<style>"
  // 与设备端同一套「天空蓝渐变」语言：深空蓝底 → 卡片渐变 → 天空蓝亮边
  "body{font-family:Consolas,Menlo,monospace;background:linear-gradient(180deg,#0b2240 0%,#02060e 100%);"
  "color:#e6f3ff;margin:0;padding:16px;min-height:100vh}"
  ".w{max-width:560px;margin:0 auto}"
  "h1{font-size:18px;letter-spacing:3px;color:#81d4fa;margin:0 0 2px;"
  "text-shadow:0 0 12px #4fc3f755}"
  ".v{color:#6d92b4;font-size:11px;letter-spacing:2px;margin-bottom:14px}"
  ".g{border:1px solid #2a5f8a;border-radius:8px;padding:12px;margin-bottom:12px;"
  "background:linear-gradient(180deg,#0f2a46 0%,#08182a 100%)}"
  ".r{display:flex;justify-content:space-between;padding:6px 2px;border-bottom:1px dashed #1c4a70;font-size:13px}"
  ".r:last-child{border-bottom:0}"
  ".k{color:#82b0d4}.x{color:#cdedff}"
  "a.b{display:block;text-align:center;margin-top:10px;padding:12px;border:1px solid #4fc3f7;"
  "border-radius:6px;color:#81d4fa;text-decoration:none;letter-spacing:2px;"
  "background:linear-gradient(180deg,#123a5c 0%,#0a2138 100%)}"
  "a.b:hover{background:linear-gradient(180deg,#1a527f 0%,#0e2f4e 100%);color:#cdedff}"
  "input{width:100%;box-sizing:border-box;padding:9px;margin:4px 0;background:#071627;color:#e6f3ff;"
  "border:1px solid #2a5f8a;border-radius:4px;font-family:inherit}"
  "button{width:100%;padding:11px;margin-top:8px;color:#04121f;border:0;"
  "background:linear-gradient(180deg,#81d4fa 0%,#29b6f6 60%,#0288d1 100%);"
  "border-radius:5px;font-weight:bold;letter-spacing:2px;cursor:pointer}"
  "button.d{background:linear-gradient(180deg,#ff8a8a 0%,#e53935 100%);color:#fff}"
  ".tag{display:inline-block;padding:1px 7px;border:1px solid #4fc3f799;border-radius:10px;"
  "font-size:11px;color:#81d4fa;margin-left:6px}"
  "</style>";

// ---------- 状态页 ----------
void otaStatusHandler() {
  time_t now = time(nullptr);
  struct tm* t = localtime(&now);
  char timeBuf[24];
  strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", t);

  int bat = clockCtrl.getBatteryLevel();
  char voltBuf[12], latBuf[16] = "--", lonBuf[16] = "--";
  otaFmtVolt(voltBuf, clockCtrl.getBatteryVoltage());
  if (gps_latValid) otaFmtCoord(latBuf, gps_lat);
  if (gps_lonValid) otaFmtCoord(lonBuf, gps_lon);

  String html;
  html.reserve(2600);
  html += "<!DOCTYPE html><html><head><meta charset='utf-8'>"
          "<meta name='viewport' content='width=device-width,initial-scale=1'>"
          "<title>BG8TGT Clock</title>";
  html += CSS;
  html += "</head><body><div class='w'><h1>BG8TGT<span class='tag'>CLOCK</span></h1>";
  html += "<div class='v'>" CLOCK_FWVER " / ESP32</div><div class='g'>";

  html += "<div class='r'><span class='k'>TIME</span><span class='x'>" + String(timeBuf) + "</span></div>";
  html += "<div class='r'><span class='k'>TITLE</span><span class='x'>" + htmlEscape(clock_title) + "</span></div>";
  html += "<div class='r'><span class='k'>IP / RSSI</span><span class='x'>" + WiFi.localIP().toString() +
          " / " + String(WiFi.RSSI()) + "dBm</span></div>";
  html += "<div class='r'><span class='k'>UPTIME</span><span class='x'>" + fmtUptime(millis()) + "</span></div>";
  html += "<div class='r'><span class='k'>HEAP</span><span class='x'>" + String(ESP.getFreeHeap()) + " B</span></div>";
  html += "</div><div class='g'>";
  html += "<div class='r'><span class='k'>GPS</span><span class='x'>" + String(gps_satellites) + " SAT / " +
          (gps_hasFix ? "FIX" : "NO FIX") + " / " + String(gps_baud) + " baud</span></div>";
  html += "<div class='r'><span class='k'>LAT / LON</span><span class='x'>" + String(latBuf) + " , " + String(lonBuf) + "</span></div>";
  html += "<div class='r'><span class='k'>TIME SRC</span><span class='x'>" + String(gps_timeSynced ? "GPS" : "NTP/--") + "</span></div>";
  html += "<div class='r'><span class='k'>BATTERY</span><span class='x'>" + String(bat) + "% (" + String(voltBuf) + ")</span></div>";
  html += "</div><div class='g'>";
  html += "<div class='r'><span class='k'>RADIO</span><span class='x'>" + String(radioStateText()) +
          " / " + String(radioKbps) + " kbps</span></div>";
  html += "<div class='r'><span class='k'>NOW</span><span class='x'>" +
          htmlEscape(radioTitle.length() ? radioTitle : radioStations[radioIndex].name) + "</span></div>";
  html += "</div>";
  html += "<a class='b' href='/update'>FIRMWARE UPDATE</a>";
  html += "<a class='b' href='/radio'>RADIO STATIONS</a>";
  html += "<a class='b' href='/audio'>AUDIO / I2S TEST</a>";
  html += "<div class='v' style='margin-top:12px'>upgrade: " OTA_USER " / ****</div>";
  html += "</div></body></html>";
  otaServer->send(200, "text/html; charset=utf-8", html);
}

// ---------- JSON 状态 ----------
void otaApiStatus() {
  String j;
  j.reserve(420);
  char voltBuf[12];
  otaFmtVolt(voltBuf, clockCtrl.getBatteryVoltage());
  j += "{\"fw\":\"" CLOCK_FWVER "\"";
  j += ",\"uptime\":" + String(millis() / 1000);
  j += ",\"heap\":" + String(ESP.getFreeHeap());
  j += ",\"rssi\":" + String(WiFi.RSSI());
  j += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  j += ",\"sats\":" + String(gps_satellites);
  j += ",\"fix\":" + String(gps_hasFix ? "true" : "false");
  j += ",\"baud\":" + String(gps_baud);
  j += ",\"trk\":" + String(gps_satCount);
  j += ",\"nmeaAge\":" + String(gps_lastNmea ? (millis() - gps_lastNmea) : 999999);
  j += ",\"rx\":" + String(gpsRxPin) + ",\"tx\":" + String(gpsTxPin);
  j += ",\"gpsEn\":" + String(gpsEnabled ? "true" : "false");
  j += ",\"audio\":{\"mode\":\"" + String(audioMode == AUDIO_MODE_DAC ? "DAC" : "I2S") +
       "\",\"pin\":" + String(audioDacPin) + ",\"ok\":" + String(radioAudioOK ? "true" : "false") +
       ",\"underrun\":" + String(audioUnderruns) + "}";
  j += ",\"bat\":" + String(clockCtrl.getBatteryLevel());
  j += ",\"volt\":\"" + String(voltBuf) + "\"";
  j += ",\"radio\":{\"state\":\"" + String(radioStateText()) + "\",\"kbps\":" + String(radioKbps) +
       ",\"station\":\"" + htmlEscape(radioStations[radioIndex].name) + "\"}";
  j += "}";
  otaServer->send(200, "application/json; charset=utf-8", j);
}

// ---------- 电台配置页（每页 24 台，130+ 内置台不再一次性拼几十 KB HTML） ----------
void otaRadioPage() {
  const int PER_PAGE = 24;
  int p = otaServer->hasArg("p") ? otaServer->arg("p").toInt() : 0;
  int pages = (radioCount + PER_PAGE - 1) / PER_PAGE;
  if (pages < 1) pages = 1;
  if (p < 0) p = 0;
  if (p >= pages) p = pages - 1;
  int i0 = p * PER_PAGE;
  int i1 = i0 + PER_PAGE;
  if (i1 > radioCount) i1 = radioCount;

  String html;
  html.reserve((i1 - i0) * 420 + 2400);
  html += "<!DOCTYPE html><html><head><meta charset='utf-8'>"
          "<meta name='viewport' content='width=device-width,initial-scale=1'>"
          "<title>Radio</title>";
  html += CSS;
  html += "</head><body><div class='w'><h1>RADIO<span class='tag'>STATIONS</span></h1>";
  html += "<div class='v'>" + String(radioStateText()) + " / " + String(radioKbps) + " kbps / " +
          String(radioCount) + " stations</div>";
  String ip = WiFi.localIP().toString();
  for (int i = i0; i < i1; i++) {
    const char* kind = (radioKind[i] == RS_HLS) ? "HLS" : (radioKind[i] == RS_PCM ? "PCM" : "MP3");
    html += "<div class='g'><div class='r'><span class='k'>#" + String(i + 1) + " · " + kind +
            "</span><span class='x'>" + htmlEscape(radioStations[i].name) + "</span></div>";
    html += "<div class='r'><span class='k'>URL</span><span class='x' style='font-size:11px'>" +
            htmlEscape(radioStations[i].url) + "</span></div>";
    // 一键中继命令（PC 解码 → 设备播放）
    html += "<div class='r'><span class='k'>PLAY ON PC</span><span class='x' style='font-size:10px;word-break:break-all'>";
    html += "ffmpeg -i \"" + htmlEscape(radioStations[i].url) + "\" -f s16le -ar 44100 -ac 2 tcp://" + ip + ":" + String(RADIO_PCM_PORT);
    html += "</span></div>";
    html += "<form method='post' action='/radio/save'><input type='hidden' name='i' value='" + String(i) + "'>";
    html += "<input name='n' value='" + htmlEscape(radioStations[i].name) + "'>";
    html += "<input name='u' value='" + htmlEscape(radioStations[i].url) + "'>";
    html += "<button>SAVE #" + String(i + 1) + "</button></form>";
    html += "<form method='post' action='/radio/del'><input type='hidden' name='i' value='" + String(i) + "'>";
    html += "<button class='d'>DELETE #" + String(i + 1) + "</button></form></div>";
  }
  // 分页导航
  if (pages > 1) {
    html += "<div class='g'><div class='r'><span class='k'>PAGE</span><span class='x'>" + String(p + 1) + " / " + String(pages) + "</span></div>";
    if (p > 0) html += "<a class='b' style='margin-top:6px' href='/radio?p=" + String(p - 1) + "'>&lt; PREV</a>";
    if (p + 1 < pages) html += "<a class='b' style='margin-top:6px' href='/radio?p=" + String(p + 1) + "'>NEXT &gt;</a>";
    html += "</div>";
  }
  html += "<div class='g'><div class='r'><span class='k'>ADD</span><span class='x'>new station</span></div>";
  html += "<form method='post' action='/radio/save'><input type='hidden' name='i' value='" + String(radioCount) + "'>";
  html += "<input name='n' placeholder='name'><input name='u' placeholder='http://....mp3 or http://....m3u8'>";
  html += "<button>ADD</button></form></div>";
  html += "<a class='b' href='/'>BACK</a></div></body></html>";
  otaServer->send(200, "text/html; charset=utf-8", html);
}

void otaRadioSave() {
  int i = otaServer->arg("i").toInt();
  String n = otaServer->arg("n");
  String u = otaServer->arg("u");
  if (u.length() > 0) radioSetStation(i, n, u);
  otaServer->sendHeader("Location", "/radio", true);
  otaServer->send(302, "text/plain", "");
}

void otaRadioDel() {
  int i = otaServer->arg("i").toInt();
  radioDeleteStation(i);
  otaServer->sendHeader("Location", "/radio", true);
  otaServer->send(302, "text/plain", "");
}

// ---------------- 诊断日志（USB 串口掉线时用 /api/log 远程看） ----------------
void otaApiLog() {
  String out = "";
  out.reserve(DLOG_LINES * 60);
  int n = dlogCount < DLOG_LINES ? dlogCount : DLOG_LINES;
  for (int i = 0; i < n; i++) {
    int idx = (dlogHead - n + i + DLOG_LINES * 2) % DLOG_LINES;
    out += dlogBuf[idx];
    out += '\n';
  }
  otaServer->send(200, "text/plain; charset=utf-8", out);
}

void otaApiStations() {
  String j = "[";
  j.reserve(radioCount * 96 + 16);
  for (int i = 0; i < radioCount; i++) {
    if (i) j += ",";
    const char* kind = (radioKind[i] == RS_HLS) ? "HLS" : (radioKind[i] == RS_PCM ? "PCM" : "MP3");
    j += "{\"i\":" + String(i) + ",\"name\":\"" + htmlEscape(radioStations[i].name) +
         "\",\"url\":\"" + htmlEscape(radioStations[i].url) + "\",\"kind\":\"" + kind + "\"}";
  }
  j += "]";
  otaServer->send(200, "application/json; charset=utf-8", j);
}

void otaApiTune() {
  int i = otaServer->arg("i").toInt();
  String act = otaServer->arg("a");
  if (act == "stop") { radioStop(); }
  else if (act == "next") { radioNext(); }
  else if (act == "prev") { radioPrev(); }
  else if (i >= 0 && i < radioCount) { radioTune(i); }
  // v1.7.20 根因修复：原代码在此构造含 5 个动态字段的大 JSON 再 send()，
  //   tune 后 worker(core1) 正在 DNS/TCP 分配缓冲，双核同时 new String → 堆碎片
  //   → bad_alloc → std::terminate → abort()（实机 backtrace: otaApiTune:273 →
  //   WebServer::send → operator new → __terminate）。改为极简固定响应，
  //   不拼接任何动态字符串，彻底避开响应路径的堆分配。完整状态可由 /api/status 单独轮询。
  otaServer->send(200, "application/json", "{\"ok\":true}");
}

// ---------- 音频输出测试 ----------
void otaAudioPage() {
  String ip = WiFi.localIP().toString();
  String html;
  html.reserve(1800);
  html += "<!DOCTYPE html><html><head><meta charset='utf-8'>"
          "<meta name='viewport' content='width=device-width,initial-scale=1'><title>Audio</title>";
  html += CSS;
  html += "</head><body><div class='w'><h1>AUDIO<span class='tag'>I2S</span></h1>";
  html += "<div class='v'>BCLK " + String(audioBclk) + " / LRCK " + String(audioLrck) +
          " / DOUT " + String(audioDout) + " / " + String(audioRate) + "Hz</div>";
  html += "<div class='g'>";
  html += "<div class='r'><span class='k'>I2S STATE</span><span class='x'>" +
          String(radioAudioOK ? "RUNNING" : "IDLE/FAILED") + "</span></div>";
  html += "<div class='r'><span class='k'>OUTPUT</span><span class='x'>" +
          String(audioEnabled ? "ENABLED" : "DISABLED") + "</span></div>";
  html += "<div class='r'><span class='k'>VOLUME</span><span class='x'>" + String(radioVolume) + "%</span></div>";
  html += "</div>";
  html += "<div class='r'><span class='k'>MODE</span><span class='x'>" +
          String(audioMode == AUDIO_MODE_DAC ? "DAC (onboard GPIO26)" : "EXTERNAL I2S") + "</span></div>";
  html += "<div class='r'><span class='k'>AMP EN</span><span class='x'>GPIO" + String(audioAmpPin) +
          " " + String(audioAmpHigh ? "HIGH=ON" : "LOW=ON") + "</span></div>";
  html += "<div class='r'><span class='k'>UNDERRUN</span><span class='x'>" + String(audioUnderruns) + "</span></div>";
  html += "<div class='g'><div class='r'><span class='k'>TEST</span><span class='x'>1kHz 500ms</span></div>";
  html += "<button onclick=\"fetch('/audio/test?ms=500').then(r=>r.json()).then(j=>alert('I2S='+j.i2s+' ms='+j.ms))\">PLAY TEST TONE</button></div>";
  html += "<div class='g'><div class='r'><span class='k'>SWEEP</span><span class='x'>6 组引脚依次响 400ms</span></div>";
  html += "<button onclick=\"this.innerText='playing...';fetch('/audio/sweep?ms=400').then(r=>r.json()).then(j=>this.innerText='SWEEP AGAIN (1..6)')\">SWEEP PINS 1-6</button></div>";
  html += "<div class='g'><form method='post' action='/audio/save'>";
  html += "<input name='mode' value='" + String(audioMode) + "' placeholder='mode 0=I2S 1=DAC'>";
  html += "<input name='dpin' value='" + String(audioDacPin) + "' placeholder='DAC pin (26)'>";
  html += "<input name='apin' value='" + String(audioAmpPin) + "' placeholder='AMP EN pin (4)'>";
  html += "<input name='ahigh' value='" + String(audioAmpHigh ? 1 : 0) + "' placeholder='amp enable level 1/0'>";
  html += "<input name='drate' value='" + String(audioDacRate) + "' placeholder='DAC sample rate'>";
  html += "<input name='bclk' value='" + String(audioBclk) + "' placeholder='BCLK'>";
  html += "<input name='lrck' value='" + String(audioLrck) + "' placeholder='LRCK'>";
  html += "<input name='dout' value='" + String(audioDout) + "' placeholder='DOUT'>";
  html += "<input name='rate' value='" + String(audioRate) + "' placeholder='rate'>";
  html += "<input name='vol' value='" + String(radioVolume) + "' placeholder='volume 0-100'>";
  html += "<button>SAVE AUDIO CFG</button></form></div>";
  html += "<a class='b' href='/'>BACK</a>";
  html += "<div class='v' style='margin-top:10px'>relay: ffmpeg ... tcp://" + ip + ":" + String(RADIO_PCM_PORT) + "</div>";
  html += "</div></body></html>";
  otaServer->send(200, "text/html; charset=utf-8", html);
}

void otaAudioSave() {
  int mode = otaServer->arg("mode").toInt();
  int b = otaServer->arg("bclk").toInt();
  int l = otaServer->arg("lrck").toInt();
  int d = otaServer->arg("dout").toInt();
  int r = otaServer->arg("rate").toInt();
  int dp = otaServer->arg("dpin").toInt();
  int ap = otaServer->arg("apin").toInt();
  int ah = otaServer->arg("ahigh").toInt();
  int dr = otaServer->arg("drate").toInt();
  int v = otaServer->arg("vol").toInt();
  if (b <= 0) b = audioBclk;
  if (l <= 0) l = audioLrck;
  if (d <= 0) d = audioDout;
  if (r < 8000 || r > 96000) r = audioRate;
  if (dp <= 0) dp = audioDacPin;
  if (ap < 0) ap = audioAmpPin;
  if (dr < 8000 || dr > 48000) dr = audioDacRate;
  if (v >= 0 && v <= 100) radioVolume = v;
  audioSaveEx(mode, b, l, d, r, dp, ap, ah != 0, dr);
  radioSaveVol();                // 只落盘音量，不整表写 NVS
  otaServer->sendHeader("Location", "/audio", true);
  otaServer->send(302, "text/plain", "");
}

void otaAudioSweepHandler() {
  int ms = otaServer->arg("ms").toInt();
  if (ms <= 0 || ms > 1500) ms = 400;
  audioSweep(ms);
  // 恢复被借用引脚（背光/RGB/GPS 串口）
  ledcAttach(21, 5000, 8);
  ledcWrite(21, isDimmed ? 12 : 204);
  pinMode(17, OUTPUT); pinMode(22, OUTPUT); pinMode(16, OUTPUT);
  digitalWrite(17, LOW); digitalWrite(22, LOW); digitalWrite(16, LOW);
  Serial1.end();
  Serial1.begin(gps_baud, SERIAL_8N1, gpsRxPin, gpsTxPin);
  radioAudioEnd();
  otaServer->send(200, "application/json; charset=utf-8",
                  "{\"ok\":true,\"sets\":6,\"ms\":" + String(ms) + "}");
}

void otaAudioTest() {
  int ms = otaServer->arg("ms").toInt();
  if (ms <= 0 || ms > 3000) ms = 500;
  audioBeep(ms);
  String j = "{\"i2s\":" + String(radioAudioOK ? "true" : "false");
  j += ",\"ms\":" + String(ms) + ",\"bclk\":" + String(audioBclk);
  j += ",\"lrck\":" + String(audioLrck) + ",\"dout\":" + String(audioDout) + "}";
  otaServer->send(200, "application/json; charset=utf-8", j);
}

// GPS 开关：/api/gps?en=1&rx=27&tx=26
void otaApiGps() {
  int en = otaServer->arg("en").toInt();
  int rx = otaServer->arg("rx").toInt();
  int tx = otaServer->arg("tx").toInt();
  bool want = (en == 1);
  gpsSetEnabled(want, rx, tx);
  if (want) gps_init();
  String j = "{\"gpsEn\":" + String(gpsEnabled ? "true" : "false");
  j += ",\"rx\":" + String(gpsRxPin) + ",\"tx\":" + String(gpsTxPin) + "}";
  otaServer->send(200, "application/json; charset=utf-8", j);
}

// I2C 扫描：用于识别板载 codec（ES8388=0x10, ES8311=0x18/0x19, ES7210=0x40 ...）
void otaApiI2C() {
  // 只扫空闲引脚（避开背光21/RGB22/TFT/触摸/GPS），并覆盖常见的 codec I2C 位置
  static const int8_t pairs[][2] = {
    {18, 19}, {19, 18}, {18, 23}, {23, 18}, {19, 23}, {23, 19}, {4, 5}, {5, 4}
  };
  String j = "[";
  for (uint8_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
    Wire.begin(pairs[i][0], pairs[i][1]);
    Wire.setClock(100000);
    delay(2);
    String found = "";
    for (uint8_t a = 0x08; a < 0x78; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) {
        char b[8];
        sprintf(b, "0x%02X", a);
        if (found.length()) found += ",";
        found += b;
      }
    }
    Wire.end();
    if (i) j += ",";
    j += "{\"sda\":" + String(pairs[i][0]) + ",\"scl\":" + String(pairs[i][1]) +
         ",\"dev\":\"" + found + "\"}";
    if (found.length()) Serial.printf("[I2C] SDA=%d SCL=%d -> %s\n", pairs[i][0], pairs[i][1], found.c_str());
  }
  j += "]";
  // 扫描会重配引脚：结束后恢复背光/RGB/GPS 串口，避免副作用
  ledcAttach(21, 5000, 8);
  ledcWrite(21, isDimmed ? 12 : 204);
  pinMode(17, OUTPUT); pinMode(22, OUTPUT); pinMode(16, OUTPUT);
  digitalWrite(17, LOW); digitalWrite(22, LOW); digitalWrite(16, LOW);
  Serial1.end();
  Serial1.begin(gps_baud, SERIAL_8N1, gpsRxPin, gpsTxPin);
  otaServer->send(200, "application/json; charset=utf-8", j);
}

// 网络诊断：/api/net?url=http://host/path  → DNS / TCP / HTTP 三步结果
void otaApiNet() {
  String url = otaServer->arg("url");
  String host, path = "/";
  int port = 80;
  int p = url.indexOf("://");
  String rest = (p > 0) ? url.substring(p + 3) : url;
  int slash = rest.indexOf('/');
  String hp = (slash < 0) ? rest : rest.substring(0, slash);
  if (slash >= 0) path = rest.substring(slash);
  int colon = hp.indexOf(':');
  if (colon > 0) { host = hp.substring(0, colon); port = hp.substring(colon + 1).toInt(); }
  else host = hp;

  String j = "{\"host\":\"" + host + "\",\"port\":" + String(port);
  IPAddress ip;
  unsigned long t0 = millis();
  if (!WiFi.hostByName(host.c_str(), ip)) {
    j += ",\"dns\":\"fail\",\"ms\":" + String(millis() - t0) + "}";
    otaServer->send(200, "application/json; charset=utf-8", j);
    return;
  }
  j += ",\"dns\":\"" + ip.toString() + "\",\"dnsMs\":" + String(millis() - t0);

  WiFiClient c;
  t0 = millis();
  bool ok = c.connect(ip, port, 4000);
  j += ",\"tcp\":" + String(ok ? "true" : "false") + ",\"tcpMs\":" + String(millis() - t0);
  if (ok) {
    int cap = otaServer->arg("cap").toInt();
    if (cap < 300) cap = 300;
    if (cap > 16384) cap = 16384;
    int ms = otaServer->arg("ms").toInt();
    if (ms < 500) ms = 3000;
    if (ms > 15000) ms = 15000;
    c.print(String("GET ") + path + " HTTP/1.0\r\nHost: " + host + "\r\nUser-Agent: diag\r\nConnection: close\r\n\r\n");
    String resp;
    resp.reserve(cap + 32);
    t0 = millis();
    // v1.7.19 修复：原代码 read() 返回 -1 时把 0xFF 当字符追加（垃圾+死循环风险），
    //   且 while 最长阻塞 15s 卡死 loop 里的 handleClient → 整个 Web 无响应（实机一调 /api/net 就挂）。
    //   现在：read<0 立即 break；超时上限压到 2s；无条件 yield；结束必 stop()。
    unsigned long netDeadline = millis() + (ms > 2000 ? 2000 : ms);
    while ((c.connected() || c.available()) && millis() < netDeadline && (int)resp.length() < cap) {
      if (!c.available()) { delay(2); continue; }
      int rc = c.read();
      if (rc < 0) { delay(2); continue; }        // 读失败也让出，绝不追加 0xFF
      resp += (char)rc;
    }
    c.stop();
    int nl = resp.indexOf('\n');
    String first = (nl > 0) ? resp.substring(0, nl) : resp;
    first.replace("\"", "'");
    j += ",\"http\":\"" + first + "\",\"got\":" + String(resp.length()) + ",\"ms\":" + String(millis() - t0);
    j += ",\"mtu\":" + String(wifiStaMtu());
  }
  j += "}";
  otaServer->send(200, "application/json; charset=utf-8", j);
}

// v1.7.13：MTU 在线调节（WAN 黑洞扫参）：/api/mtu?set=1000（仅影响后续新建连接）
void otaApiMtu() {
  int set = otaServer->arg("set").toInt();
  if (set >= 576 && set <= 1500) wifiWanMtuFixup(set);
  otaServer->send(200, "application/json", "{\"mtu\":" + String(wifiStaMtu()) + "}");
}

// ---------- 生命周期 ----------
void otaBegin() {
  if (otaServer) return;
  otaServer = new WebServer(80);
  otaServer->on("/", HTTP_GET, otaStatusHandler);
  otaServer->on("/api/status", HTTP_GET, otaApiStatus);
  otaServer->on("/radio", HTTP_GET, otaRadioPage);
  otaServer->on("/api/stations", HTTP_GET, otaApiStations);
  otaServer->on("/api/log", HTTP_GET, otaApiLog);
  otaServer->on("/api/net", HTTP_GET, otaApiNet);
  otaServer->on("/api/mtu", HTTP_GET, otaApiMtu);
  otaServer->on("/api/i2c", HTTP_GET, otaApiI2C);
  otaServer->on("/api/gps", HTTP_GET, otaApiGps);
  otaServer->on("/audio", HTTP_GET, otaAudioPage);
  otaServer->on("/audio/save", HTTP_POST, otaAudioSave);
  otaServer->on("/audio/test", HTTP_GET, otaAudioTest);
  otaServer->on("/audio/sweep", HTTP_GET, otaAudioSweepHandler);
  otaServer->on("/radio/tune", HTTP_GET, otaApiTune);
  otaServer->on("/radio/save", HTTP_POST, otaRadioSave);
  otaServer->on("/radio/del", HTTP_POST, otaRadioDel);
  otaServer->on("/reboot", HTTP_POST, []() {
    otaServer->send(200, "text/plain", "rebooting");
    delay(120);
    ESP.restart();
  });
  otaServer->on("/favicon.ico", HTTP_GET, []() { otaServer->send(204, "text/plain", ""); });
  otaUpdater.setup(otaServer, "/update", OTA_USER, OTA_PASS);
  otaServer->onNotFound([]() {
    otaServer->sendHeader("Location", "/", true);
    otaServer->send(302, "text/plain", "");
  });
  otaServer->begin();
  Serial.printf("[OTA] ready http://%s/\n", WiFi.localIP().toString().c_str());
}

void otaHandle() {
  if (otaServer && WiFi.status() == WL_CONNECTED) otaServer->handleClient();
}

void otaStop() {
  if (otaServer) {
    otaServer->stop();
    delete otaServer;
    otaServer = nullptr;
    Serial.println("[OTA] stopped");
  }
}
