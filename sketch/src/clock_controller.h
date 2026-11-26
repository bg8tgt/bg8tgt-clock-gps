#pragma once
// ============================================================================
// clock_controller.h — 触摸驱动 / 手势 / 配置菜单 / 电源管理（TECH HUD 版）
//   [T1] 一次 SPI 事务内完成 压力+丢首帧+5 帧坐标，中值滤波
//   [T2] 70/30 双阈值迟滞（按下/释放），轻触可识别且不误触
//   [T3] 8ms 轮询节流；所有等待均有超时（waitPress/waitRelease），无死等
//   [T4] 菜单 3x4 科技风按键，按下即内陷反馈
//   [T5] 主页 6 键悬浮坞直接命中；第 4 页（收音机）点击交给 radio_view 处理
//   [T6] WiFi 重连 20s 一次（原 3s 会在握手完成前重开）
// ============================================================================
#include <WiFi.h>
#include <TFT_eSPI.h>
#include <SPI.h>
#include <esp_sleep.h>
#include "wifi_manager.h"
#include "touch_input.h"
#include "ui_widgets.h"

extern TFT_eSPI tft;
extern TouchWiFiInput touchWiFiInput;

// ---------------- 全局页面状态 ----------------
volatile bool _forceFullRedraw = false;
volatile unsigned long lastTouchTime = 0;
volatile unsigned long wifiDisconnectTime = 0;
volatile bool isDimmed = false;
volatile int currentPage = 0;  // 0=时钟 1=天气 2=GPS 3=雷达 4=收音机
volatile bool _forceWeatherRedraw = false;
volatile bool _forceGPSRedraw = true;
volatile bool _forceRadarRedraw = true;
volatile bool _forceRadioRedraw = true;

enum ConfigMode {
  MODE_CLOCK = 0,
  MODE_WEATHER,
  MODE_GPS,
  MODE_RADAR,
  MODE_RADIO,
  MODE_TOUCH,
  MODE_PHONE,
  MODE_DELETE,
  MODE_TITLE,
  MODE_POWER_OFF,
  MODE_CANCEL
};

#define TP_SPI_HZ 2500000

class ClockController {
private:
  SPIClass tpSPI;
  int8_t _cs;
  int _xMin, _yMin, _xRange, _yRange;
  uint8_t _flags;
  bool _tpInited = false;
  bool _touching = false;
  unsigned long _cfgPageLockUntil = 0;

  int _batPin = 34;
  float _batMin = 3.0;
  float _batMax = 4.05;
  float _batCharge = 4.10;

  inline uint16_t xpt_xfer(uint8_t cmd) {
    digitalWrite(_cs, LOW);
    tpSPI.transfer(cmd);
    uint16_t v = (uint16_t)tpSPI.transfer(0) << 8;
    v |= tpSPI.transfer(0);
    digitalWrite(_cs, HIGH);
    return (v >> 3) & 0x0FFF;
  }

  inline int xpt_pressRaw() {
    tpSPI.beginTransaction(SPISettings(TP_SPI_HZ, MSBFIRST, SPI_MODE0));
    int z = xpt_xfer(0xB0);
    tpSPI.endTransaction();
    return z;
  }

  static int median5(int* v) {
    for (int i = 1; i < 5; i++) {
      int key = v[i], j = i - 1;
      while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
      v[j + 1] = key;
    }
    return v[2];
  }

  void beginTouch() {
    _cs = 33;
    tpSPI.begin(25, 39, 32, -1);
    pinMode(_cs, OUTPUT);
    digitalWrite(_cs, HIGH);
    _xMin = 363; _yMin = 247;
    _xRange = 3343; _yRange = 3397;
    _flags = 2;
    _tpInited = true;
    _touching = false;
  }

public:
  int lastTapX = 0, lastTapY = 0;

  void begin() { beginTouch(); }

  static inline bool zInWindow(int z, int lo) { return z > lo && z < 3900; }

  bool isPressed() {
    if (!_tpInited) return false;
    int z = xpt_pressRaw();
    if (_touching) {
      if (zInWindow(z, 30)) return true;
      _touching = false;
      return false;
    }
    return zInWindow(z, 70);
  }

  bool xpt_read(int &x, int &y) {
    if (!_tpInited) return false;
    tpSPI.beginTransaction(SPISettings(TP_SPI_HZ, MSBFIRST, SPI_MODE0));
    int z = xpt_xfer(0xB0);
    if (!zInWindow(z, _touching ? 30 : 70)) {
      tpSPI.endTransaction();
      _touching = false;
      return false;
    }
    xpt_xfer(0xD0);
    int xs[5], ys[5];
    for (int i = 0; i < 5; i++) {
      xs[i] = xpt_xfer(0xD0);
      ys[i] = xpt_xfer(0x90);
    }
    tpSPI.endTransaction();
    _touching = true;

    int rx = median5(xs), ry = median5(ys);
    int cx = (_flags & 4) ? ry : rx;
    int cy = (_flags & 4) ? rx : ry;
    if (_flags & 2) cx = 4095 - cx;
    if (_flags & 1) cy = 4095 - cy;
    int px = (int32_t)(cx - _xMin) * 240 / _xRange;
    int py = (int32_t)(cy - _yMin) * 320 / _yRange;
    x = py;
    y = 239 - px;
    return (x >= 0 && x < 320 && y >= 0 && y < 240);
  }

  bool waitPress(int &x, int &y, unsigned long timeoutMs = 4000) {
    unsigned long t0 = millis();
    while (millis() - t0 < timeoutMs) {
      if (xpt_read(x, y)) return true;
      delay(4);
    }
    return false;
  }

  void waitRelease(unsigned long timeoutMs = 2000) {
    unsigned long t0 = millis();
    while (millis() - t0 < timeoutMs) {
      if (!isPressed()) break;
      delay(4);
    }
    _touching = false;
  }

  bool waitTouch(int &x, int &y) {
    if (!waitPress(x, y)) return false;
    waitRelease();
    return true;
  }

  void lockPage(unsigned long ms) { _cfgPageLockUntil = millis() + ms; }

  int getBatteryLevel() {
    float v = getBatteryVoltage();
    if (v >= _batMax) return 100;
    if (v <= _batMin) return 0;
    return (int)((v - _batMin) / (_batMax - _batMin) * 100);
  }

  float getBatteryVoltage() {
    uint32_t acc = 0;
    for (int i = 0; i < 8; i++) acc += analogRead(_batPin);
    return (acc / 8.0f) * 2.0f * 3.3f / 4095.0f;
  }

  bool isCharging() { return getBatteryVoltage() >= _batCharge; }

  void forceFullRedraw() {
    _forceFullRedraw = true;
    _forceWeatherRedraw = true;
    _forceGPSRedraw = true;
    _forceRadarRedraw = true;
    _forceRadioRedraw = true;
  }

  // ---------------- 菜单 ----------------
  static const int menuCellW = 98, menuCellH = 40, menuGapX = 7, menuGapY = 6;
  static const int menuStartX = 8, menuStartY = 32;

  int menuCellX(int idx) { return menuStartX + (idx % 3) * (menuCellW + menuGapX); }
  int menuCellY(int idx) { return menuStartY + (idx / 3) * (menuCellH + menuGapY); }

  void drawMenuCell(int idx, bool pressed) {
    static const char* labels[11] = {
      "时钟", "天气", "GPS", "雷达", "收音机", "WiFi",
      "热点", "删除", "标题", "电源", "返回"
    };
    static const uint8_t icons[11] = {
      UI_IC_CLOCK, UI_IC_WEATHER, UI_IC_GPS, UI_IC_RADAR, UI_IC_RADIO, UI_IC_WIFI,
      UI_IC_PHONE, UI_IC_TRASH, UI_IC_MENU, UI_IC_POWER, UI_IC_BACK
    };
    // 11 个菜单格：全部落在天空蓝阶上（页面 → 由亮到深递减），
    // 只有「删除」「电源」保留语义色，避免误触。
    static const uint16_t colors[11] = {
      C_SKY_LT, C_SKY, C_SKY_MD, C_SKY_DK, C_AQUA, C_SKY_XD,
      C_SKY_MD, C_RED, C_SKY, C_WARN, ui_rgb(58, 96, 132)
    };
    if (idx >= 11) return;
    int x = menuCellX(idx), y = menuCellY(idx);
    ui_btn3d(x, y, menuCellW, menuCellH, 6, colors[idx], nullptr, 1, pressed);
    ui_icon(icons[idx], x + 22, y + menuCellH / 2 + (pressed ? 2 : 0), 0xFFFF);
    // 中文标签
    int tx = x + 40;
    int ty = y + menuCellH / 2 - 8 + (pressed ? 2 : 0);
    const char* p = labels[idx];
    while (*p) {
      const char* save = p;
      uint16_t cp = cjk_next(p);
      if (cp < 0x80) {
        char b[2] = {(char)cp, 0};
        tft.setTextDatum(TL_DATUM);
        tft.setTextFont(2);
        tft.setTextSize(1);
        tft.setTextColor(0xFFFF);
        tft.drawString(b, tx, ty);
        tx += tft.textWidth(b);
      } else if (cp) {
        cjk_drawGlyph(tx, ty, cp, 0xFFFF, 1);
        tx += 17;
      } else {
        p = save + 1;
      }
    }
  }

  ConfigMode showConfigMenu() {
    ui_bg(C_SKY);
    ui_hdr("设置", C_SKY);
    ui_backChip();
    tft.setTextDatum(TR_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("SYSTEM MENU", 314, 3);

    for (int i = 0; i < 11; i++) drawMenuCell(i, false);

    // 底部 OTA 地址
    tft.fillRect(0, 214, 320, 22, C_HDR_BG);
    tft.drawFastHLine(0, 214, 320, C_LINE);
    tft.setTextDatum(TC_DATUM);
    tft.setTextFont(1);
    bool wifiOK = (WiFi.status() == WL_CONNECTED);
    if (wifiOK) {
      tft.setTextColor(C_SKY_LT);
      tft.drawString("OTA  http://" + WiFi.localIP().toString() + "/update", 160, 220);
    } else {
      tft.setTextColor(C_SUB);
      tft.drawString("OTA: WiFi not connected", 160, 220);
    }

    while (true) {
      int x, y;
      if (!waitPress(x, y)) continue;
      int hit = -1;
      for (int i = 0; i < 11; i++) {
        int bx = menuCellX(i), by = menuCellY(i);
        if (x >= bx && x < bx + menuCellW && y >= by && y < by + menuCellH) { hit = i; break; }
      }
      if (hit < 0) { waitRelease(400); continue; }
      drawMenuCell(hit, true);
      waitRelease(1500);
      drawMenuCell(hit, false);
      Serial.printf("[MENU] %d\n", hit);
      return (ConfigMode)hit;
    }
  }

  // ---------------- 删除已存 WiFi ----------------
  void showDeleteWiFi() {
    ui_bg(C_RED);
    ui_hdr("删除网络", C_RED);
    for (int i = 0; i < wifiCount; i++) {
      int by = 34 + i * 44;
      tft.fillRoundRect(10, by, 300, 38, 6, C_PANEL_DK);
      ui_gradRoundRect(10, by, 300, 38, 6, C_SKY);
      tft.setTextDatum(ML_DATUM);
      tft.setTextFont(2);
      tft.setTextColor(C_TEXT);
      String ssid = wifiList[i].ssid;
      if (ssid.length() > 20) ssid = ssid.substring(0, 19) + "~";
      tft.drawString(ssid, 22, by + 19);
      ui_btn3d(262, by + 4, 40, 30, 6, C_RED, nullptr, 1, false);
      ui_icon(UI_IC_TRASH, 282, by + 19, 0xFFFF);
    }
    ui_btn3d(40, 176, 240, 36, 8, C_SUB, "返回", 2, false);
    ui_footer(0, nullptr);

    while (true) {
      int x, y;
      if (!waitPress(x, y)) continue;
      int hit = -1;
      for (int i = 0; i < wifiCount; i++) {
        int by = 34 + i * 44;
        if (x >= 262 && x < 302 && y >= by + 4 && y < by + 34) { hit = i; break; }
      }
      bool back = (x >= 40 && x < 280 && y >= 176 && y < 212);
      waitRelease(1500);
      if (hit >= 0) { wifiDelete(hit); showDeleteWiFi(); return; }
      if (back) return;
    }
  }

  // ---------------- 菜单动作 ----------------
  bool handleConfigAction(ConfigMode mode) {
    waitRelease(1500);
    delay(60);

    switch (mode) {
      case MODE_CLOCK:   currentPage = 0; _forceFullRedraw = true; break;
      case MODE_WEATHER: currentPage = 1; _forceWeatherRedraw = true; break;
      case MODE_GPS:     currentPage = 2; _forceGPSRedraw = true; break;
      case MODE_RADAR:   currentPage = 3; _forceRadarRedraw = true; break;
      case MODE_RADIO:   currentPage = 4; _forceRadioRedraw = true; break;
      case MODE_CANCEL:  currentPage = 0; _forceFullRedraw = true; break;

      case MODE_TOUCH:
        if (touchWiFiInput.setupWiFi()) forceFullRedraw();
        currentPage = 0; _forceFullRedraw = true;
        break;

      case MODE_PHONE: {
        otaStop();
        startAPMode();
        delay(80);
        ui_bg(C_SKY_MD);
        ui_hdr("热点配网", C_SKY_MD);
        ui_frame(4, 30, 312, 120, "AP MODE", C_SKY_MD);
        tft.setTextDatum(TL_DATUM);
        tft.setTextFont(2);
        tft.setTextColor(C_TEXT);
        tft.drawString("SSID: " AP_SSID, 14, 44);
        tft.drawString("PASS: " AP_PASS, 14, 68);
        tft.setTextColor(C_SKY_WH);
        tft.drawString("http://192.168.4.1", 14, 94);
        tft.setTextColor(C_SUB);
        tft.setTextFont(1);
        tft.drawString("OTA: 192.168.4.1/update", 14, 120);
        ui_btn3d(60, 164, 200, 40, 8, C_SUB, "点此退出并返回", 2, false);

        while (true) {
          if (handleAPWebServer()) {
            Serial.println("[AP] connected");
            stopAPMode();
            currentPage = 0;
            _forceFullRedraw = true;
            return true;
          }
          int tx, ty;
          if (xpt_read(tx, ty)) {
            waitRelease(1200);
            stopAPMode();
            currentPage = 0;
            _forceFullRedraw = true;
            return false;
          }
          delay(8);
        }
      }

      case MODE_DELETE: showDeleteWiFi(); currentPage = 0; _forceFullRedraw = true; break;

      case MODE_TITLE: {
        String t = touchWiFiInput.inputTitle();
        if (t.length() > 0) {
          title_save(t);
          ui_bg(C_AQUA);
          tft.setTextDatum(TC_DATUM);
          tft.setTextFont(4);
          tft.setTextColor(C_AQUA);
          tft.drawString("SAVED", 160, 90);
          tft.setTextFont(2);
          tft.setTextColor(C_TEXT);
          tft.drawString(t, 160, 126);
          delay(1000);
        }
        currentPage = 0; _forceFullRedraw = true;
        break;
      }

      case MODE_POWER_OFF:
        ui_bg(C_RED);
        tft.setTextDatum(TC_DATUM);
        tft.setTextFont(4);
        tft.setTextColor(C_RED);
        tft.drawString("POWER OFF", 160, 90);
        tft.setTextFont(2);
        tft.setTextColor(C_SUB);
        tft.drawString("deep sleep 30min", 160, 126);
        delay(900);
        tft.fillScreen(TFT_BLACK);
        esp_sleep_enable_timer_wakeup(30ULL * 60ULL * 1000000ULL);
        esp_deep_sleep_start();
        return false;
    }
    lockPage(500);
    return false;
  }

  // ---------------- 手势 ----------------
  // 0=无 2=菜单 5=天气 6=时钟 7=GPS 8=雷达 9=收音机
  // 10..15 = 悬浮坞第 0..5 键（时钟/天气/GPS/雷达/收音机/菜单）
  // 39 = 收音机页点击（坐标写入 lastTapX/Y）
  int checkButtons() {
    static unsigned long lastSample = 0;
    static bool inTap = false;
    static unsigned long tapStartMs = 0;
    static int tapX = 0, tapY = 0;
    static unsigned long lastTapTime = 0;
    static int lastTapX = 0, lastTapY = 0;
    static unsigned long pageLockUntil = 0;
    static unsigned long pendingSingleMs = 0;

    if (millis() - lastSample < 8) return 0;
    lastSample = millis();

    if (millis() < pageLockUntil || millis() < _cfgPageLockUntil) { inTap = false; return 0; }

    if (pendingSingleMs && millis() - pendingSingleMs > 260) {
      pendingSingleMs = 0;
      pageLockUntil = millis() + 400;
      return 6;
    }

    int tx, ty;
    bool pressed = xpt_read(tx, ty);
    if (pressed) {
      lastTouchTime = millis();
      if (isDimmed) {
        ledcWrite(21, 204);
        isDimmed = false;
        forceFullRedraw();
        lastTouchTime = millis();
      }
      if (!inTap) { inTap = true; tapStartMs = millis(); tapX = tx; tapY = ty; }
      else { tapX = (tapX * 3 + tx) / 4; tapY = (tapY * 3 + ty) / 4; }
      return 0;
    }
    if (!inTap) return 0;
    unsigned long dur = millis() - tapStartMs;
    inTap = false;
    if (dur < 35) return 0;

    unsigned long now = millis();
    bool dbl = (now - lastTapTime < 330) && abs(tapX - lastTapX) < 45 && abs(tapY - lastTapY) < 45;
    if (dbl) {
      lastTapTime = 0; pendingSingleMs = 0;
      pageLockUntil = millis() + 500;
      if (currentPage == 0) return (tapY < 118) ? 2 : 5;
      if (currentPage == 2) return 8;
      if (currentPage == 3) return 7;
      if (currentPage == 4) return 9;
      return 6;
    }

    if (currentPage == 0) {
      int d = ui_dockHit(tapX, tapY);
      if (d >= 0) { pageLockUntil = millis() + 450; return 10 + d; }
      if (dur > 650) { pageLockUntil = millis() + 500; return 2; }
      lastTapTime = now; lastTapX = tapX; lastTapY = tapY;
      return 0;
    }
    // 非主页：页头左上返回键 → 上一页
    if (currentPage != 0 && ui_backHit(tapX, tapY)) {
      pageLockUntil = millis() + 350;
      return 40;
    }
    if (currentPage == 4) {
      this->lastTapX = tapX; this->lastTapY = tapY;
      pageLockUntil = millis() + 250;
      return 39;
    }
    if (currentPage == 3) { pageLockUntil = millis() + 400; return 7; }
    if (currentPage == 1) { pageLockUntil = millis() + 400; return 6; }
    if (currentPage == 2) { pendingSingleMs = now; lastTapTime = now; lastTapX = tapX; lastTapY = tapY; return 0; }
    lastTapTime = now; lastTapX = tapX; lastTapY = tapY;
    return 0;
  }

  // ---------------- 电源 ----------------
  void checkIdle() {
    if (isDimmed) return;
    if (millis() - lastTouchTime > 300000) {
      ledcWrite(21, 12);
      isDimmed = true;
    }
  }

  void checkSignalTimeout() {
    bool hasWiFi = WiFi.isConnected();
    bool hasGPS = gps_hasFix && (millis() - gps_lastFixTime < 10000);

    if (hasWiFi || hasGPS) {
      wifiDisconnectTime = 0;
      if (!hasWiFi && wifiCount > 0) {
        static unsigned long lastRetry = 0;
        static int retryIdx = 0;
        if (millis() - lastRetry > 20000) {
          lastRetry = millis();
          Serial.printf("[WiFi] retry %s\n", wifiList[retryIdx].ssid.c_str());
          WiFi.mode(WIFI_STA);
          WiFi.begin(wifiList[retryIdx].ssid.c_str(), wifiList[retryIdx].password.c_str());
          retryIdx = (retryIdx + 1) % wifiCount;
        }
      }
      return;
    }

    if (wifiDisconnectTime == 0) wifiDisconnectTime = millis();
    if (millis() - wifiDisconnectTime > 900000) {
      tft.fillScreen(TFT_BLACK);
      tft.setTextColor(C_RED);
      tft.setTextDatum(TC_DATUM);
      tft.setTextFont(4);
      tft.drawString("NO SIGNAL", 160, 96);
      tft.setTextFont(2);
      tft.setTextColor(C_SUB);
      tft.drawString("power off in 3s", 160, 136);
      delay(2500);
      tft.fillScreen(TFT_BLACK);
      esp_sleep_enable_timer_wakeup(30ULL * 60ULL * 1000000ULL);
      esp_deep_sleep_start();
    }
  }
};

ClockController clockCtrl;

// ---------- 触摸驱动桥接（供 touch_input.h 使用） ----------
bool clockCtrl_waitTouch(int &x, int &y) { return clockCtrl.waitTouch(x, y); }
