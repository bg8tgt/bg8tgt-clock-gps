#pragma once
// ============================================================================
// gps_view.h — GPS 信息页（第 2 页）TECH HUD 版
//   版式：页头(0-26) / 三宫格(30-90) / 经纬度面板(94-150) / 时间面板(154-210)
//   中文标签走 cjk_font.h；数值全部整数定点格式化（不链接浮点 printf）
// ============================================================================
#include <TFT_eSPI.h>
#include "ui_widgets.h"
#include "gps_manager.h"

extern TFT_eSPI tft;

static void gp_label(int x, int y, uint16_t c0, uint16_t c1, uint16_t color) {
  cjk_drawGlyph(x, y, c0, color, 1);
  cjk_drawGlyph(x + 17, y, c1, color, 1);
}

// 度分秒一行：deg°mm'ss.ss"X
static void gps_dms(int x, int y, int w, int deg, int minu, int s100, char dir, uint16_t valColor) {
  tft.fillRect(x, y, w, 20, C_PANEL);
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(valColor);
  char buf[28];
  sprintf(buf, "%d", deg);
  int cx = x;
  tft.drawString(buf, cx, y);
  cx += tft.textWidth(buf);
  tft.drawCircle(cx + 2, y + 3, 2, valColor);
  cx += 7;
  sprintf(buf, "%02d'%02d.%02d\"%c", minu, s100 / 100, s100 % 100, dir);
  tft.drawString(buf, cx, y);
}

void drawGPSPage(bool forceRedraw) {
  static bool layoutDrawn = false;
  static int prevSats = -1, prevAlt = -9999, prevHd10 = -1, prevQ = -1;
  static int prevLon = -1, prevLat = -1, prevSec = -1, prevFix = -1, prevSync = -1;

  if (forceRedraw) {
    layoutDrawn = false;
    prevSats = -1; prevAlt = -9999; prevHd10 = -1; prevQ = -1;
    prevLon = prevLat = prevSec = -1; prevFix = -1; prevSync = -1;
  }

  if (!layoutDrawn) {
    layoutDrawn = true;
    ui_bg(C_SKY_MD);
    ui_hdr("卫星定位", C_SKY_MD);
    ui_backChip();

    // 三宫格
    ui_frame(4, 30, 96, 60, "SAT", C_SKY_LT);
    ui_frame(104, 30, 108, 60, "HDOP", C_SKY);
    ui_frame(216, 30, 100, 60, "ALT", C_SKY_DK);

    ui_frame(4, 94, 312, 56, "POSITION", C_SKY);
    ui_frame(4, 154, 312, 56, "TIME", C_SKY_LT);

    // 静态标签
    gp_label(14, 52, 0x536B, 0x661F, C_SUB);              // 卫星
    gp_label(114, 52, 0x7CBE, 0x5EA6, C_SUB);             // 精度
    gp_label(226, 52, 0x6D77, 0x62D4, C_SUB);             // 海拔
    gp_label(14, 104, 0x7ECF, 0x5EA6, C_SUB);             // 经度
    gp_label(14, 128, 0x7EAC, 0x5EA6, C_SUB);             // 纬度
    gp_label(14, 164, 0x65F6, 0x95F4, C_SUB);             // 时间
    gp_label(14, 188, 0x540C, 0x6B65, C_SUB);             // 同步

    ui_footer(2, "tap = clock");
  }

  // ---- SAT ----
  if (gps_satellites != prevSats || (int)gps_hasFix != prevFix) {
    prevSats = gps_satellites; prevFix = (int)gps_hasFix;
    tft.fillRect(8, 60, 88, 24, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(gps_hasFix ? C_AQUA : (gps_satellites > 0 ? C_WARN : C_RED));
    char b[8]; sprintf(b, "%02d", gps_satellites);
    tft.drawString(b, 10, 58);
    ui_chip(52, 64, gps_hasFix ? "FIX" : "NOFIX", gps_hasFix ? C_AQUA : C_RED,
            gps_hasFix ? ui_mix(C_PANEL, C_AQUA, 70) : ui_mix(C_PANEL, C_RED, 70));
  }

  // ---- HDOP ----
  int hd10 = gps_hdopValid ? (int)(gps_hdop * 10.0f + 0.5f) : -1;
  if (hd10 != prevHd10) {
    prevHd10 = hd10;
    tft.fillRect(108, 60, 100, 24, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(hd10 < 0 ? C_SUB : (hd10 <= 20 ? C_AQUA : C_WARN));
    char b[10];
    if (hd10 < 0) strcpy(b, "--"); else sprintf(b, "%d.%d", hd10 / 10, hd10 % 10);
    tft.drawString(b, 110, 58);
    // 精度条：HDOP 1.0 => 100%，3.0 => 0%
    int pct = hd10 < 0 ? 0 : (hd10 <= 10 ? 100 : (hd10 >= 30 ? 0 : (30 - hd10) * 5));
    ui_bar(140, 66, 62, 8, pct, pct > 60 ? C_AQUA : C_WARN);
  }

  // ---- 海拔 ----
  int alt = gps_altitudeValid ? (int)(gps_altitude + 0.5f) : -9999;
  if (alt != prevAlt) {
    prevAlt = alt;
    tft.fillRect(220, 58, 92, 26, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(alt == -9999 ? C_SUB : C_TEXT);
    char b[12];
    if (alt == -9999) strcpy(b, "--"); else sprintf(b, "%d", alt);
    tft.drawString(b, 222, 58);
    if (alt != -9999) {
      tft.setTextFont(1);
      tft.setTextColor(C_SUB);
      tft.setTextDatum(TL_DATUM);
      tft.drawString("m", 288, 70);
    }
  }

  // ---- 经纬度 ----
  {
    int lonKey = gps_lonValid ? (int)((gps_lon < 0 ? -gps_lon : gps_lon) * 100000.0) : -1;
    if (lonKey != prevLon) {
      prevLon = lonKey;
      if (gps_lonValid) {
        double v = gps_lon < 0 ? -gps_lon : gps_lon;
        int deg = (int)v;
        double mm = (v - deg) * 60.0;
        int minu = (int)mm;
        int s100 = (int)((mm - minu) * 6000.0 + 0.5);
        if (s100 > 5999) s100 = 5999;
        gps_dms(60, 104, 250, deg, minu, s100, gps_lon >= 0 ? 'E' : 'W', C_SKY_LT);
      } else {
        tft.fillRect(60, 104, 250, 20, C_PANEL);
        tft.setTextFont(2); tft.setTextColor(C_SUB);
        tft.setTextDatum(TL_DATUM);
        tft.drawString("--", 60, 104);
      }
    }
    int latKey = gps_latValid ? (int)((gps_lat < 0 ? -gps_lat : gps_lat) * 100000.0) : -1;
    if (latKey != prevLat) {
      prevLat = latKey;
      if (gps_latValid) {
        double v = gps_lat < 0 ? -gps_lat : gps_lat;
        int deg = (int)v;
        double mm = (v - deg) * 60.0;
        int minu = (int)mm;
        int s100 = (int)((mm - minu) * 6000.0 + 0.5);
        if (s100 > 5999) s100 = 5999;
        gps_dms(60, 128, 250, deg, minu, s100, gps_lat >= 0 ? 'N' : 'S', C_SKY_LT);
      } else {
        tft.fillRect(60, 128, 250, 20, C_PANEL);
        tft.setTextFont(2); tft.setTextColor(C_SUB);
        tft.setTextDatum(TL_DATUM);
        tft.drawString("--", 60, 128);
      }
    }
  }

  // ---- 时间 ----
  struct tm* ti = nullptr;
  time_t t = time(nullptr);
  ti = localtime(&t);
  if (ti->tm_sec != prevSec) {
    prevSec = ti->tm_sec;
    int uh = ti->tm_hour - 8; if (uh < 0) uh += 24;
    tft.fillRect(58, 158, 254, 22, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(2);
    tft.setTextColor(C_SKY);
    char b[40];
    sprintf(b, "BJT %02d:%02d:%02d   UTC %02d:%02d:%02d",
            ti->tm_hour, ti->tm_min, ti->tm_sec, uh, ti->tm_min, ti->tm_sec);
    tft.drawString(b, 60, 160);
  }
  if ((int)gps_timeSynced != prevSync) {
    prevSync = (int)gps_timeSynced;
    tft.fillRect(58, 182, 120, 20, C_PANEL);
    ui_chip(60, 186, gps_timeSynced ? "GPS SYNCED" : "WAITING",
            gps_timeSynced ? C_AQUA : C_WARN,
            gps_timeSynced ? ui_mix(C_PANEL, C_AQUA, 70) : ui_mix(C_PANEL, C_WARN, 70));
  }
  // 时间源 2：当前波特率
  tft.fillRect(190, 182, 120, 18, C_PANEL);
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(1);
  tft.setTextColor(C_SUB);
  char bb[24];
  sprintf(bb, "%u baud", (unsigned)gps_baud);
  tft.drawString(bb, 194, 186);
}
