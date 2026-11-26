#pragma once
// ============================================================================
// touch_input.h — 屏上键盘：WiFi 选择 / 密码输入 / 标题编辑（TECH HUD 版）
//   键盘几何与命中测试保持一致（kw=28 kh=26 gap=2 sy=55）
// ============================================================================
#include <TFT_eSPI.h>
#include <WiFi.h>
#include "wifi_manager.h"
#include "ui_widgets.h"

extern TFT_eSPI tft;
extern bool clockCtrl_waitTouch(int &x, int &y);

class TouchWiFiInput {
private:
  char _buf[64];
  int _bufLen;
  bool _shift;

  void msgScreen(const char* l1, const char* l2, uint16_t c1, uint16_t c2) {
    ui_bg(C_SKY);
    tft.setTextDatum(TC_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(c1);
    tft.drawString(l1, 160, 88);
    tft.setTextFont(2);
    tft.setTextColor(c2);
    tft.drawString(l2, 160, 130);
  }

  void drawKeyboard() {
    // 背景
    tft.fillRect(0, 46, 320, 194, ui_rgb(5, 16, 30));
    const char* rows[] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    int kw = 28, kh = 26, gap = 2, sy = 55;
    for (int r = 0; r < 4; r++) {
      int sx = (320 - (int)strlen(rows[r]) * (kw + gap)) / 2;
      for (int c = 0; c < (int)strlen(rows[r]); c++) {
        int x = sx + c * (kw + gap), y = sy + r * (kh + gap);
        tft.fillRoundRect(x, y, kw, kh, 3, C_PANEL_T);
        tft.drawRoundRect(x, y, kw, kh, 3, C_LINE);
        tft.drawFastHLine(x + 3, y + 1, kw - 6, C_LINE_LT);
        tft.setTextColor(C_TEXT);
        tft.setTextDatum(MC_DATUM);
        tft.setTextFont(2);
        char ch = rows[r][c];
        if (r > 0 && !_shift) ch += 32;
        char b[2] = {ch, 0};
        tft.drawString(b, x + kw / 2, y + kh / 2);
      }
    }
    int fy = sy + 4 * (kh + gap);
    auto key = [&](int x, int w, const char* lab, uint16_t bg, uint16_t fg) {
      tft.fillRoundRect(x, fy, w, kh, 3, bg);
      tft.drawRoundRect(x, fy, w, kh, 3, ui_dark(bg, 130));
      tft.setTextColor(fg);
      tft.setTextDatum(MC_DATUM);
      tft.setTextFont(1);
      tft.drawString(lab, x + w / 2, fy + kh / 2);
    };
    key(5, 40, _shift ? "ABC" : "abc", _shift ? C_AQUA : C_PANEL_DK,
        _shift ? 0x0000 : C_TEXT);
    const char* sym = ".-_@";
    for (int i = 0; i < 4; i++) key(50 + i * 30, 28, (String(sym[i])).c_str(), C_PANEL_DK, C_TEXT);
    key(175, 60, "SPACE", C_PANEL_DK, C_TEXT);
    key(240, 35, "DEL", ui_mix(C_PANEL_DK, C_RED, 60), 0xFFFF);
    key(280, 35, "OK", ui_mix(C_PANEL_DK, C_AQUA, 60), 0xFFFF);
  }

  void drawInputBox(const char* title) {
    tft.fillRect(0, 0, 320, 46, ui_rgb(5, 16, 30));
    tft.drawFastHLine(0, 45, 320, C_SKY);
    tft.fillRect(0, 0, 3, 45, C_SKY_LT);
    tft.setTextColor(C_SUB);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.drawString(title, 10, 6);
    tft.fillRoundRect(8, 20, 304, 20, 4, C_PANEL_DK);
    tft.drawRoundRect(8, 20, 304, 20, 4, C_LINE);
    tft.setTextColor(C_TEXT);
    tft.setTextFont(2);
    String disp = String(_buf);
    if (_bufLen < 60) disp += "|";
    tft.drawString(disp, 14, 22);
  }

  int findKey(int tx, int ty) {
    const char* rows[] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    int kw = 28, kh = 26, gap = 2, sy = 55;
    for (int r = 0; r < 4; r++) {
      int sx = (320 - (int)strlen(rows[r]) * (kw + gap)) / 2;
      for (int c = 0; c < (int)strlen(rows[r]); c++) {
        int x = sx + c * (kw + gap), y = sy + r * (kh + gap);
        if (tx >= x && tx < x + kw && ty >= y && ty < y + kh) {
          char ch = rows[r][c];
          if (r > 0 && !_shift) ch += 32;
          return ch;
        }
      }
    }
    int fy = sy + 4 * (kh + gap);
    if (ty >= fy && ty < fy + kh) {
      if (tx >= 5 && tx < 45) return 1;
      if (tx >= 50 && tx < 78) return '.';
      if (tx >= 80 && tx < 108) return '-';
      if (tx >= 110 && tx < 138) return '_';
      if (tx >= 140 && tx < 168) return '@';
      if (tx >= 175 && tx < 235) return ' ';
      if (tx >= 240 && tx < 275) return 2;
      if (tx >= 280 && tx < 315) return 3;
    }
    return 0;
  }

  String inputText(const char* title) {
    drawInputBox(title);
    drawKeyboard();
    while (true) {
      int kx, ky;
      if (!clockCtrl_waitTouch(kx, ky)) { delay(20); continue; }
      int key = findKey(kx, ky);
      if (key == 0) continue;
      if (key == 1) { _shift = !_shift; drawKeyboard(); }
      else if (key == 2) { if (_bufLen > 0) _buf[--_bufLen] = 0; drawInputBox(title); }
      else if (key == 3) { _buf[_bufLen] = 0; return String(_buf); }
      else { if (_bufLen < 63) _buf[_bufLen++] = key; drawInputBox(title); }
    }
  }

  bool doConnect(const String& ssid, const String& pass) {
    ui_bg(C_SKY_MD);
    tft.setTextDatum(TC_DATUM);
    tft.setTextFont(2);
    tft.setTextColor(C_TEXT);
    String s = ssid;
    if (s.length() > 20) s = s.substring(0, 19) + "~";
    tft.drawString("CONNECTING " + s, 160, 84);

    WiFi.disconnect();
    delay(150);
    WiFi.mode(WIFI_STA);
    delay(50);
    WiFi.begin(ssid.c_str(), pass.c_str());

    for (int i = 0; i < 40; i++) {
      int x = 60 + i * 5;
      tft.fillRect(x, 110, 3, 10, C_SKY_LT);
      if (WiFi.status() == WL_CONNECTED) {
        wifiAdd(ssid, pass);
        tft.setTextColor(C_SKY_LT);
        tft.setTextFont(4);
        tft.drawString("OK", 160, 140);
        tft.setTextFont(2);
        tft.setTextColor(C_TEXT);
        tft.drawString(WiFi.localIP().toString(), 160, 176);
        delay(1200);
        return true;
      }
      delay(250);
    }
    WiFi.disconnect();
    delay(80);
    return false;
  }

public:
  TouchWiFiInput() : _bufLen(0), _shift(false) { _buf[0] = 0; }

  String inputPassword(const char* ssid) {
    _bufLen = 0; _buf[0] = 0; _shift = false;
    return inputText(ssid);
  }

  String inputTitle() {
    _bufLen = clock_title.length();
    if (_bufLen > 63) _bufLen = 63;
    memcpy(_buf, clock_title.c_str(), _bufLen);
    _buf[_bufLen] = 0;
    _shift = false;
    return inputText("CLOCK TITLE");
  }

  bool setupWiFi() {
    while (true) {
      // 扫描
      ui_bg(C_SKY);
      tft.setTextDatum(TC_DATUM);
      tft.setTextFont(2);
      tft.setTextColor(C_SKY);
      tft.drawString("SCANNING WIFI...", 160, 104);
      int n = WiFi.scanNetworks(false, false);
      if (n <= 0) {
        msgScreen("NO WIFI", "TOUCH TO RETRY", C_RED, C_SUB);
        int x, y;
        while (!clockCtrl_waitTouch(x, y)) delay(50);
        continue;
      }

      int scroll = 0, selIdx = -1;
      bool rescan = false, cancelled = false;

      while (true) {
        ui_bg(C_SKY);
        tft.setTextDatum(TL_DATUM);
        tft.setTextFont(2);
        tft.setTextColor(C_TEXT);
        tft.drawString("SELECT WIFI", 10, 6);
        tft.setTextFont(1);
        tft.setTextColor(C_SUB);
        tft.drawString(String(n) + " networks", 200, 8);

        int showCount = min(n - scroll, 6);
        for (int i = 0; i < showCount; i++) {
          int idx = i + scroll;
          int y = 34 + i * 30;
          String ssid = WiFi.SSID(idx);
          if (ssid.length() > 18) ssid = ssid.substring(0, 17) + "..";
          bool saved = false;
          for (int j = 0; j < wifiCount; j++) if (wifiList[j].ssid == WiFi.SSID(idx)) { saved = true; break; }
          bool sel = (selIdx == idx);
          tft.fillRoundRect(5, y, 310, 26, 4, sel ? ui_mix(C_PANEL_T, C_AQUA, 45) : C_PANEL);
          tft.drawRoundRect(5, y, 310, 26, 4, sel ? C_AQUA : C_LINE);
          tft.setTextColor(C_TEXT);
          tft.setTextDatum(TL_DATUM);
          tft.setTextFont(2);
          tft.drawString(ssid, 12, y + 6);
          int rssi = WiFi.RSSI(idx);
          ui_bar(216, y + 9, 44, 7, constrain(2 * (rssi + 100), 0, 100), rssi > -70 ? C_AQUA : C_WARN);
          tft.setTextFont(1);
          tft.setTextColor(saved ? C_AQUA : C_SUB);
          tft.drawString(saved ? "SAVED" : String(rssi), 266, y + 8);
        }

        int btnY = 216;
        ui_btn3d(5, btnY, 60, 20, 4, C_SKY, "SCAN", 1, false, 0x0000);
        if (scroll > 0) ui_btn3d(70, btnY, 50, 20, 4, C_SKY_DK, "UP", 1, false);
        if (scroll + 6 < n) ui_btn3d(125, btnY, 50, 20, 4, C_SKY_DK, "DN", 1, false);
        ui_btn3d(180, btnY, 60, 20, 4, C_RED, "BACK", 1, false);
        if (selIdx >= 0) ui_btn3d(245, btnY, 70, 20, 4, C_AQUA, "CONNECT", 1, false, 0x0000);

        int tx, ty;
        while (!clockCtrl_waitTouch(tx, ty)) delay(20);

        for (int i = 0; i < showCount; i++) {
          int y = 34 + i * 30;
          if (ty >= y && ty < y + 26 && tx >= 5 && tx < 315) selIdx = i + scroll;
        }
        if (ty >= btnY && ty < btnY + 20) {
          if (tx >= 5 && tx < 65) { rescan = true; break; }
          if (tx >= 70 && tx < 120) scroll = max(0, scroll - 6);
          if (tx >= 125 && tx < 175) scroll = min(n - 6, scroll + 6);
          if (tx >= 180 && tx < 240) { cancelled = true; break; }
          if (tx >= 245 && tx < 315 && selIdx >= 0) break;
        }
      }

      if (cancelled) { WiFi.scanDelete(); return false; }
      if (rescan) { WiFi.scanDelete(); continue; }

      String ssid = WiFi.SSID(selIdx);
      WiFi.scanDelete();
      String pass = "";
      for (int j = 0; j < wifiCount; j++) if (wifiList[j].ssid == ssid) { pass = wifiList[j].password; break; }

      bool connected = false;
      while (true) {
        if (pass.length() == 0) {
          pass = inputPassword(ssid.c_str());
          if (pass.length() == 0) { connected = false; break; }
        }
        if (doConnect(ssid, pass)) { connected = true; break; }
        for (int j = 0; j < wifiCount; j++) if (wifiList[j].ssid == ssid) { wifiDelete(j); break; }
        msgScreen("FAILED", "TOUCH TO RETRY", C_RED, C_SUB);
        int x, y;
        while (!clockCtrl_waitTouch(x, y)) delay(50);
        pass = "";
      }
      if (connected) return true;
    }
  }
};

TouchWiFiInput touchWiFiInput;
