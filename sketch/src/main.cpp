// ============================================================================
// BG8TGT 呼号时钟 — v1.2.0 TECH HUD
//   硬件：ESP32-WROOM-32E / ST7789 320x240 HSPI / XPT2046 / ATGM336H / RGB LED
//   页面：0 时钟 / 1 天气 / 2 GPS / 3 卫星雷达 / 4 网络收音机
//   导航：底部 6 键悬浮坞 + 双击/单击手势 + 长按菜单
//   注意：网络核心库必须排在 TFT_eSPI 之前（WebServer.h 使用非限定 FS）
// ============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPUpdateServer.h>
#include <Update.h>
#include <HTTPClient.h>
#include <esp_system.h>
#include <TFT_eSPI.h>
#include <SPI.h>
#include <Wire.h>
#include <ESP_I2S.h>
#include <MP3DecoderHelix.h>   // sketch/libraries/libhelix（收音机本地解码依赖，需直接 include 才进依赖扫描）
#include <AACDecoderHelix.h>

#ifndef AILY_TFT_SETUP_ACTIVE
#error "工程级 TFT 配置未生效：检查 sketch/src/User_Setups 遮蔽文件"
#endif

#include "wifi_manager.h"
#include "touch_input.h"
#include "weather_manager.h"
#include "gps_manager.h"
#include "ui_widgets.h"
#include "radio_manager.h"
#include "gps_view.h"
#include "radar_view.h"
#include "radio_view.h"
#include "clock_controller.h"
#include "clock_view.h"
#include "web_ota.h"

unsigned long lastDisplayTime = 0;
TFT_eSPI tft = TFT_eSPI();

WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 0);

#define FW_VERSION "v1.7.40"

// ★ v1.7.22 诊断：在设备上 raw GET 目标流并回显完整响应（header + body 前段）。
//   用途：worker 拿到 HTTP 200 但 body 零字节，需确认设备实际收到的完整 header
//   （对比宿主机：含 icy-metadata:1 / Server: elb / 无 Content-Length）。
static void radioRawProbe(int mtu = 0, int tries = 1) {
  const int origMtu = wifiStaMtu();
  if (mtu > 0) { wifiWanMtuFixup(mtu); Serial.printf("[RAW] MTU %d -> %d\n", origMtu, mtu); }
  for (int t = 0; t < tries; t++) {
    WiFiClient pc;
    unsigned long ct = millis();
    bool ok = pc.connect(IPAddress(123, 60, 16, 94), 80, 3000);
    Serial.printf("[RAW] try%d connect=%d cost=%lums heap=%lu\n", t + 1, (int)ok,
                  (unsigned long)(millis() - ct), (unsigned long)ESP.getFreeHeap());
    if (!ok) { pc.stop(); continue; }
    pc.setTimeout(1000);
    const char* req = "GET /live/267/64k.mp3 HTTP/1.0\r\nHost: lhttp.qingting.fm\r\n"
                      "User-Agent: diag\r\nConnection: close\r\n\r\n";
    errno = 0;
    size_t sent = pc.write(req, strlen(req));   // ★ 确认请求真的写进 TCP 栈
    int wrErrno = errno;
    Serial.printf("[RAW] try%d sent=%u/%u connected=%d errno=%d\n", t + 1, (unsigned)sent,
                  (unsigned)strlen(req), (int)pc.connected(), wrErrno);
    if (sent == 0) {   // ★ 写失败：延时后逐段重试，判断是否瞬态
      for (int rp = 0; rp < 3 && sent < strlen(req); rp++) {
        delay(50);
        errno = 0;
        size_t s3 = pc.write(req + sent, strlen(req) - sent);
        Serial.printf("[RAW] retry-write #%d sent=%u errno=%d\n", rp + 1, (unsigned)s3, errno);
        if (s3 == 0) break;
        sent += s3;
      }
    }
    static char out[800];
    int n = 0;
    unsigned long rt = millis();
    while (millis() - rt < 3000 && n < (int)sizeof(out) - 1) {
      if (!pc.available()) { delay(2); continue; }
      int ch = pc.read();
      if (ch < 0) { delay(2); continue; }
      out[n++] = (char)ch;
    }
    out[n] = 0;
    Serial.printf("[RAW] try%d recv=%d cost=%lums\n---RAW START---\n", t + 1, n,
                  (unsigned long)(millis() - rt));
    Serial.write(out, n);                     // 原始字节直出（含二进制），避免 String 处理 0 字节
    Serial.printf("\n---RAW END---\n");
    pc.stop();
  }
  if (mtu > 0) wifiWanMtuFixup(origMtu);      // 恢复原 MTU
}

// ★ v1.7.22：串口命令通道 —— 自动测试/现场调试用，不依赖 HTTP。
//   背景：设备换到新网络后 AP 客户端隔离，宿主机 ping/HTTP 全不通，无法远程触发选台；
//   但 COM3 串口双向始终可用。dlogf() 已把 [NET]/[RADIO]/[DEC] 诊断实时打到串口，
//   因此只需一条命令通道即可触发选台并抓全链路日志。
//   命令（回车/\n 结尾）：t / tN = 重连当前台/选第 N 台，s=停止，n=下一台，p=上一台，
//                        st=状态，h=帮助。非阻塞解析，无输入时零开销。
static void radioSerialCmd() {
  static char buf[48];   // 需容纳 "rawto 192.168.10.13 8099" 等诊断命令（原 24 字节会截断端口末位）
  static int blen = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (blen > 0) {
        buf[blen] = 0;
        String cmd = String(buf);
        cmd.trim();
        if (cmd == "s" || cmd == "stop") { radioStop(); Serial.println("[CMD] stop"); }
        else if (cmd == "n" || cmd == "next") { radioNext(); Serial.println("[CMD] next"); }
        else if (cmd == "p" || cmd == "prev") { radioPrev(); Serial.println("[CMD] prev"); }
        else if (cmd == "t" || cmd == "tune") { radioTune(radioIndex); Serial.println("[CMD] retune"); }
        else if (cmd.length() >= 2 && (cmd[0] == 't' || cmd[0] == 'T')) {
          int idx = cmd.substring(1).toInt();
          radioTune(idx); Serial.printf("[CMD] tune %d\n", idx);
        }
        else if (cmd == "st" || cmd == "status") {
          Serial.printf("[CMD] state=%s idx=%d info=%s retry=%d heap=%lu\n",
                        radioStateText(), radioIndex, radioHlsInfo.c_str(),
                        radioRetry, (unsigned long)ESP.getFreeHeap());
        }
        else if (cmd == "raw") { radioRawProbe(0, 1); }
        else if (cmd == "raw3") { radioRawProbe(0, 3); }
        else if (cmd == "raw1500") { radioRawProbe(1500, 1); }
        else if (cmd == "raw576") { radioRawProbe(576, 1); }
        else if (cmd == "memp") {      // 打印各 heap 区域统计，定位碎片化与常驻占用
          multi_heap_info_t inf;
          Serial.printf("[HEAP] total=%lu free=%lu largest8=%u largestDMA=%u largestInt=%u\n",
                        (unsigned long)ESP.getHeapSize(), (unsigned long)ESP.getFreeHeap(),
                        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
          heap_caps_get_info(&inf, MALLOC_CAP_8BIT);
          Serial.printf("[HEAP] 8bit: free=%lu largest=%u min_free=%lu\n",
                        (unsigned long)inf.total_free_bytes, (unsigned)inf.largest_free_block,
                        (unsigned long)inf.minimum_free_bytes);
          heap_caps_get_info(&inf, MALLOC_CAP_INTERNAL);
          Serial.printf("[HEAP] INTERNAL: total=%lu free=%lu largest=%u\n",
                        (unsigned long)inf.total_allocated_bytes + inf.total_free_bytes,
                        (unsigned long)inf.total_free_bytes, (unsigned)inf.largest_free_block);
        }
        else if (cmd == "rawsock" || cmd.startsWith("sockto ")) {   // 原生 lwIP socket 对照；sockto IP PORT 可测任意目标（如本地PC）
          bool custom = cmd.startsWith("sockto ");
          IPAddress dest(123, 60, 16, 94); int dport = 80;
          if (custom) {
            int sp = cmd.indexOf(' ', 7), sp2 = (sp < 0 ? -1 : cmd.indexOf(' ', sp + 1));
            String ipS = cmd.substring(7, sp < 0 ? cmd.length() : sp);
            String ptS = (sp2 < 0 ? cmd.substring(sp + 1) : cmd.substring(sp + 1, sp2));
            dest.fromString(ipS); dport = ptS.toInt();
          }
          errno = 0;
          int fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
          Serial.printf("[SOCK] target=%s:%d socket=%d errno=%d\n", dest.toString().c_str(), dport, fd, errno);
          if (fd >= 0) {
            // v1.7.30：SO_LINGER 在本 SDK 未编译（ENOPROTOOPT），去掉无效调用；
            //   SO_REUSEADDR 已编译，配合阶梯退避足够防 PCB 耗尽。
            int one = 1; lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
            sa.sin_family = AF_INET; sa.sin_port = htons(dport);
            uint8_t* ab = (uint8_t*)&sa.sin_addr.s_addr;
            ab[0] = dest[0]; ab[1] = dest[1]; ab[2] = dest[2]; ab[3] = dest[3];
            errno = 0;
            unsigned long ct = millis();
            int cr = lwip_connect(fd, (struct sockaddr*)&sa, sizeof(sa));
            Serial.printf("[SOCK] connect=%d errno=%d cost=%lums\n", cr, errno, (unsigned long)(millis() - ct));
            if (cr == 0) {
              const char* req = custom
                ? "GET / HTTP/1.0\r\nHost: diag\r\nConnection: close\r\n\r\n"
                : "GET /live/267/64k.mp3 HTTP/1.0\r\nHost: lhttp.qingting.fm\r\n"
                  "User-Agent: diag\r\nConnection: close\r\n\r\n";
              errno = 0;
              int wr = lwip_write(fd, req, strlen(req));
              Serial.printf("[SOCK] write=%d/%u errno=%d\n", wr, (unsigned)strlen(req), errno);
              struct timeval tv; tv.tv_sec = 3; tv.tv_usec = 0;
              lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
              static char ob[500]; int m = 0; unsigned long rt = millis();
              while (millis() - rt < 3500 && m < (int)sizeof(ob) - 1) {
                int rr = lwip_read(fd, ob + m, sizeof(ob) - 1 - m);
                if (rr > 0) { m += rr; break; }
                if (rr < 0) { Serial.printf("[SOCK] read err errno=%d\n", errno); break; }
                delay(5);
              }
              ob[m] = 0; Serial.printf("[SOCK] recv=%d: %.100s\n", m, ob);
            }
            lwip_close(fd);
          }
        }
        else if (cmd == "rawhome") {   // 对照：同一 IP 请求根路径（非流），判断 TCP 接收本身是否工作
          WiFiClient pc;
          unsigned long ct = millis();
          bool ok = pc.connect(IPAddress(123, 60, 16, 94), 80, 3000);
          Serial.printf("[RAWH] connect=%d cost=%lums\n", (int)ok, (unsigned long)(millis() - ct));
          if (ok) {
            size_t s2 = pc.write("GET / HTTP/1.0\r\nHost: lhttp.qingting.fm\r\nConnection: close\r\n\r\n", 55);
            Serial.printf("[RAWH] sent=%u connected=%d\n", (unsigned)s2, (int)pc.connected());
            static char o2[300]; int m = 0; unsigned long rt2 = millis();
            while (millis() - rt2 < 2500 && m < (int)sizeof(o2) - 1) {
              if (!pc.available()) { delay(2); continue; }
              int ch = pc.read(); if (ch < 0) { delay(2); continue; }
              o2[m++] = (char)ch;
            }
            o2[m] = 0; Serial.printf("[RAWH] recv=%d: %s\n", m, o2);
          }
          pc.stop();
        }
        else if (cmd.startsWith("rawto ")) {  // 连任意 IP:port 发最小 GET；带第3参数=MTU 扫描
          // 用法：rawto 192.168.10.13 8099        （单次，当前 MTU）
          //       rawto 123.60.16.94 80 scan      （依次 1280/1400/1500/576 扫描收流）
          int sp = cmd.indexOf(' ', 6), sp2 = (sp < 0 ? -1 : cmd.indexOf(' ', sp + 1));
          String ipS = cmd.substring(6, sp < 0 ? cmd.length() : sp);
          String ptS = (sp2 < 0 ? cmd.substring(sp + 1) : cmd.substring(sp + 1, sp2));
          String mode = (sp2 < 0 ? "" : cmd.substring(sp2 + 1));
          int pt = ptS.toInt();
          IPAddress tip; bool ipok = tip.fromString(ipS);
          const int mtuList[] = {1280, 1400, 1500, 576};
          int scans = (mode == "scan") ? 4 : 1;
          int origMtu = wifiStaMtu();
          for (int si = 0; si < scans; si++) {
            if (mode == "scan") { wifiWanMtuFixup(mtuList[si]); delay(30); }
            int curMtu = wifiStaMtu();
            Serial.printf("[RAWTO] target=%s:%d ipok=%d mtu=%d\n", ipS.c_str(), pt, (int)ipok, curMtu);
            if (!ipok || pt <= 0) break;
            WiFiClient pc;
            unsigned long ct = millis();
            bool ok = pc.connect(tip, pt, 4000);
            Serial.printf("[RAWTO] connect=%d cost=%lums\n", (int)ok, (unsigned long)(millis() - ct));
            if (ok) {
              pc.setTimeout(2500);
              const char* rq = "GET / HTTP/1.0\r\nHost: diag\r\nConnection: close\r\n\r\n";
              size_t sn = pc.write(rq, strlen(rq));
              static char ob[400]; int m = 0; unsigned long rt = millis();
              while (millis() - rt < 3000 && m < (int)sizeof(ob) - 1) {
                int rr = pc.read((uint8_t*)ob + m, sizeof(ob) - 1 - m);
                if (rr > 0) { m += rr; break; }
                if (!pc.connected()) break;
                delay(3);
              }
              ob[m] = 0;
              Serial.printf("[RAWTO] sent=%u/%u recv=%d: %.120s\n", (unsigned)sn, (unsigned)strlen(rq), m, ob);
            }
            pc.stop();
            delay(100);
          }
          if (mode == "scan") wifiWanMtuFixup(origMtu);
        }
        else if (cmd == "h" || cmd == "help") {
          Serial.println("[CMD] t/tN | s | n | p | st | raw | rawto IP PORT [scan] | sockto IP PORT");
        }
        blen = 0;
      }
    } else if (blen < (int)sizeof(buf) - 1) {
      buf[blen++] = c;
    }
  }
}

// ---------------- 开机自检页 ----------------
void bootScreen(int step, int total, const char* label, const char* sub = "") {
  static int prevStep = -1;
  if (step == 0) {
    ui_bg(C_SKY);
    // 外框：四角亮块用天空蓝阶（白 → 主色）
    tft.drawRoundRect(6, 32, 308, 176, 6, C_LINE);
    tft.drawFastHLine(6, 32, 40, C_SKY_WH);
    tft.drawFastVLine(6, 32, 40, C_SKY_WH);
    tft.drawFastHLine(274, 207, 40, C_SKY_LT);
    tft.drawFastVLine(313, 175, 33, C_SKY_LT);

    tft.setTextDatum(TC_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(C_TEXT);
    tft.drawString("BG8TGT", 160, 52);
    ui_glowHLine(70, 84, 180, ui_dark(C_SKY, 70));
    tft.setTextFont(2);
    tft.setTextColor(C_SKY_LT);
    tft.drawString("MISSION CLOCK", 160, 92);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString(FW_VERSION "  /  ESP32", 160, 114);
    // 装饰刻度
    for (int i = 0; i < 21; i++) {
      int hgt = (i % 5 == 0) ? 6 : 3;
      tft.drawFastVLine(60 + i * 10, 128, hgt, (i % 5 == 0) ? C_SKY_LT : ui_dark(C_SKY, 55));
    }
  }
  if (step == prevStep) return;
  prevStep = step;

  // 分段进度条
  const int segs = 20;
  int done = segs * step / total;
  ui_gradRect(40, 150, 240, 14, 4, ui_rgb(10, 30, 52), ui_rgb(4, 12, 24));
  tft.drawRoundRect(40, 150, 240, 14, 4, C_LINE);
  for (int i = 0; i < segs; i++) {
    int x = 44 + i * 11;
    if (i < done) {
      tft.fillRect(x, 154, 9, 6, C_SKY);
      tft.fillRect(x, 154, 9, 2, C_SKY_WH);
    } else {
      tft.fillRect(x, 154, 9, 6, ui_rgb(14, 36, 58));
    }
  }
  // 百分比
  ui_bgClear(120, 170, 80, 22);
  tft.setTextDatum(TC_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(C_SKY_WH);
  char pb[8];
  sprintf(pb, "%d%%", step * 100 / total);
  tft.drawString(pb, 160, 170);

  // 步骤文字
  ui_bgClear(20, 194, 280, 14);
  tft.setTextFont(1);
  tft.setTextColor(C_SUB);
  tft.drawString(label, 160, 196);
  if (sub && sub[0]) {
    tft.setTextColor(C_SUB);
    tft.drawString(sub, 160, 186);
  }
}

// ---------------- 菜单 ----------------
static void openConfigMenu() {
  ConfigMode mode = clockCtrl.showConfigMenu();
  Serial.printf("[CFG] mode=%d\n", (int)mode);
  clockCtrl.handleConfigAction(mode);
  lastDisplayTime = 0;
}

// 页面历史（最多 6 层），返回键弹栈
static int pageStack[6];
static int pageDepth = 0;

static void setPage(int p) {
  currentPage = p;
  lastDisplayTime = 0;
  if (p == 0) _forceFullRedraw = true;
  else if (p == 1) _forceWeatherRedraw = true;
  else if (p == 2) _forceGPSRedraw = true;
  else if (p == 3) _forceRadarRedraw = true;
  else if (p == 4) _forceRadioRedraw = true;
}

static void gotoPage(int p) {
  if (p != currentPage && pageDepth < 6) pageStack[pageDepth++] = currentPage;
  setPage(p);
}

static void goBack() {
  if (pageDepth > 0) {
    int p = pageStack[--pageDepth];
    if (p != currentPage) { setPage(p); return; }
    if (pageDepth > 0) { setPage(pageStack[--pageDepth]); return; }
  }
  setPage(0);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== BG8TGT Clock " FW_VERSION " ===");
  dlogf("[BOOT] fw=%s reset=%d heap=%lu", FW_VERSION, (int)esp_reset_reason(),
        (unsigned long)ESP.getFreeHeap());  // reset: 1=上电 2=软重启 4=panic(Guru Meditation) 5=中断看门狗 6=任务看门狗 9=欠压
  {
    // 重启原因提示：收音机播放中自动重启时先看这一行，直接定位类别
    int rr = (int)esp_reset_reason();
    if (rr == 4)      dlogf("[BOOT] HINT: last reset=PANIC — 需串口 Guru Meditation 回溯");
    else if (rr == 5 || rr == 6) dlogf("[BOOT] HINT: last reset=WATCHDOG(%d)", rr);
    else if (rr == 9) dlogf("[BOOT] HINT: last reset=BROWNOUT — 供电/功放冲击，与软件无关");
  }
  // ★ worker 卡点标记（RTC 掉电不丢）：上次卡死/复位时的最后一步 + 看门狗订阅结果
  if (radioStepMagic == RADIO_STEP_MAGIC) {
    dlogf("[BOOT] last step=%s wdtAdd=%d", radioLastStep, (int)radioWdtAddErr);
    radioStepMagic = 0;
  } else {
    radioWdtAddErr = -99;                  // 无记录（首次上电）
  }

  ledcAttach(21, 5000, 8);
  ledcWrite(21, 0);
  delay(40);

  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  analogReadResolution(12);
  lastTouchTime = millis();

  bootScreen(0, 6, "", "");
  delay(60);
  ledcWrite(21, 204);
  delay(180);

  bootScreen(1, 6, "INITIALIZING TOUCH", "XPT2046 / SPI2");
  clockCtrl.begin();
  delay(120);

  bootScreen(2, 6, "CONNECTING NETWORK", "WiFi STA");
  WiFi.setSleep(false);            // 关 modem-sleep：避免拉流时吞吐抖动（省电由深睡策略负责）
  bool wifiOk = wifiBootInit();   // 发射功率用默认 19.5dBm（15dBm 上行丢包会导致拉流断续）
  delay(60);

  bootScreen(3, 6, "STARTING GPS", "optional");
  gpsLoad();
  gps_init();
  for (int i = 0; i < 20; i++) { gps_parseNMEA(); delay(50); }
  Serial.printf("[GPS] boot sats=%d fix=%d baud=%u\n", gps_satellites, (int)gps_hasFix, (unsigned)gps_baud);

  bootScreen(4, 6, "LOADING RADIO", "NVS");
  audioLoad();
  radioLoad();
  // v1.7.21：DNS 预解析放在 core0 开机阶段（socket/PBUF 池最干净）。
  //   实机 core1 播放 worker 里 lwIP UDP sendto 直接 ENOMEM(errno=12)、单次 DNS 拖 13.6s，
  //   把 host 解析结果缓存后播放会话无需再做 DNS，根治「连不上流/没声音」。
  if (wifiOk) radioWarmupDns();
  // v1.7.22：移除 radioNetSelfTest() 诊断调用。它开机连做两次 TCP connect/stop（MTU 1280/1500），
  //   每次 stop 后 PCB 进 TIME_WAIT 占用 DMA-capable 的 pbuf/PCB 池；叠加 UDP DNS socket，
  //   把本就紧张的 DMA 区域 largest 连续块从 7412 压到 196B → lwIP 后续 connect 直接 ENOMEM。
  //   该诊断已完成使命（证明 TCP 栈/MTU 本身正常），不再保留在启动路径。
  delay(60);

  bootScreen(5, 6, "SYNC TIME", wifiOk ? "NTP fallback" : "GPS only");
  setenv("TZ", "CST-8", 1);
  tzset();
  if (WiFi.status() == WL_CONNECTED) {
    timeClient.begin();
    timeClient.setUpdateInterval(600000);
  }

  bootScreen(6, 6, "SYSTEM READY", FW_VERSION);
  delay(260);
  lastDisplayTime = 0;
  _forceFullRedraw = true;
}

void loop() {
  radioSerialCmd();     // v1.7.22：串口命令（自动测试通道，非阻塞）
  gps_parseNMEA();
  gps_updateLED();
  radioLoop();

  if (WiFi.status() == WL_CONNECTED) {
    if (!otaServer) otaBegin();
    otaHandle();
  }

  int btn = clockCtrl.checkButtons();

  if (btn == 2) { openConfigMenu(); return; }
  if (btn >= 10 && btn <= 15) {
    int idx = btn - 10;
    clk_dock((int8_t)idx, currentPage);
    delay(50);
    if (idx >= 5) { openConfigMenu(); return; }
    gotoPage(idx);
    return;
  }
  if (btn == 40) { goBack(); return; }
  if (btn == 5) { gotoPage(1); return; }
  if (btn == 6) { gotoPage(0); return; }
  if (btn == 7) { gotoPage(2); return; }
  if (btn == 8) { gotoPage(3); return; }
  if (btn == 9) { gotoPage(4); return; }
  if (btn == 39) {
    int hit = radioPageHit(clockCtrl.lastTapX, clockCtrl.lastTapY);
    if (hit == 1) radioToggle();
    else if (hit == 2) radioNext();
    else if (hit == 3) radioPrev();
    else if (hit == 4) radioVolumeStep(-10);
    else if (hit == 5) radioVolumeStep(10);
    else if (hit == 6) radioScroll(-RL_ROWS);
    else if (hit == 7) radioScroll(RL_ROWS);
    else if (hit >= 10) { radioTune(hit - 10); }
    _forceRadioRedraw = true;
    lastDisplayTime = 0;
    return;
  }

  // ---- 全量状态输出（v1.7.35：每秒→每 5 秒。原每秒 4-5 行 400+ 字符，在 115200
  //   下每秒阻塞 loop 数十毫秒，且产生大量临时 String 加重堆抖动；降频后 UI 更稳。）
  static int prevLogSec = -1;
  static bool ntpDone = false;
  time_t t = time(nullptr);
  struct tm* ti = localtime(&t);
  if (ti->tm_sec % 5 == 0 && ti->tm_sec != prevLogSec) {
    prevLogSec = ti->tm_sec;
    int uh = ti->tm_hour - 8; if (uh < 0) uh += 24;

    // SYS：时间/标题/网络/电池/系统
    bool wifiOn = (WiFi.status() == WL_CONNECTED);
    int mv = (int)(clockCtrl.getBatteryVoltage() * 1000);
    Serial.printf("[SYS] %04d-%02d-%02d BJT:%02d:%02d:%02d UTC:%02d:%02d:%02d src=%s title=%s mode=%d",
                  ti->tm_year + 1900, ti->tm_mon + 1, ti->tm_mday,
                  ti->tm_hour, ti->tm_min, ti->tm_sec, uh, ti->tm_min, ti->tm_sec,
                  gps_timeSynced ? "GPS" : (ntpDone ? "NTP" : "NONE"),
                  clock_title.c_str(), (int)WiFi.getMode());
    Serial.printf(" rssi=%d ip=%s bat=%d%% %dmV chg=%d heap=%lu up=%lus\n",
                  wifiOn ? WiFi.RSSI() : 0,
                  wifiOn ? WiFi.localIP().toString().c_str() : "-",
                  clockCtrl.getBatteryLevel(), mv, (int)clockCtrl.isCharging(),
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)(millis() / 1000));

    // GPS：坐标/状态
    Serial.printf("[GPS] sats=%d fix=%d trk=%d baud=%u sync=%d lat=%.5f lon=%.5f\n",
                  gps_satellites, (int)gps_hasFix, gps_satCount, (unsigned)gps_baud,
                  (int)gps_timeSynced, gps_lat, gps_lon);

    // WX：天气（UTF-8 直出）
    if (_weather.current.valid) {
      Serial.printf("[WX] %s %s temp=%s hum=%s%% wind=%s%s fc=%d\n",
                    _weather.current.city, _weather.current.weather,
                    _weather.current.temperature, _weather.current.humidity,
                    _weather.current.winddirection, _weather.current.windpower,
                    _weather.forecastCount);
    } else {
      Serial.println("[WX] no data");
    }

    // RADIO/AUDIO：收音机与音频通路（beat=worker 心跳，每圈+1；停落不变=worker 卡死）
    //   v1.7.38：dacact=DAC 是否已放行、used=输出环实时水位（字节，32768 满），
    //   用于判断卡顿是「环不够深」还是「网络真断流」。
    Serial.printf("[RADIO] state=%s st=%s kbps=%d vol=%d dac=%d rate=%d underrun=%lu beat=%lu dacact=%d used=%u info=%s title=%s\n",
                  radioStateText(),
                  radioCount > 0 ? radioStations[radioIndex].name.c_str() : "-",
                  radioKbps, radioVolume, (int)audioMode, audioDacRate,
                  (unsigned)audioUnderruns, (unsigned long)radioBeat,
                  (int)dacActive, (unsigned)dacRingUsed(),
                  radioHlsInfo.c_str(), radioTitle.c_str());
  }

  unsigned long now = millis();
  if (now - lastDisplayTime < 120) return;
  lastDisplayTime = now;

  clockCtrl.checkIdle();
  clockCtrl.checkSignalTimeout();

  switch (currentPage) {
    case 1:
      drawWeatherPage(_forceWeatherRedraw);
      _forceWeatherRedraw = false;
      if (WiFi.isConnected() && weatherNeedsUpdate() && !clockCtrl.isPressed()) {
        weatherFetch();
        _forceWeatherRedraw = true;
      }
      return;
    case 2:
      drawGPSPage(_forceGPSRedraw);
      _forceGPSRedraw = false;
      return;
    case 3:
      drawRadarPage(_forceRadarRedraw);
      _forceRadarRedraw = false;
      return;
    case 4:
      drawRadioPage(_forceRadioRedraw);
      _forceRadioRedraw = false;
      return;
    default:
      break;
  }

  // NTP 兜底（ntpDone 声明已提升到每秒日志块）
  if (!gps_timeSynced && !ntpDone && WiFi.isConnected()) {
    timeClient.update();
    unsigned long e = timeClient.getEpochTime();
    if (e > 1700000000UL) {
      struct timeval tv;
      tv.tv_sec = e;
      tv.tv_usec = 0;
      settimeofday(&tv, NULL);
      ntpDone = true;
    }
  }
  static bool prevGpsSynced = false;
  if (gps_timeSynced && !prevGpsSynced) {
    prevGpsSynced = true;
    _forceFullRedraw = true;
    lastDisplayTime = 0;
  }

  drawClockPage(_forceFullRedraw);
  _forceFullRedraw = false;
}
