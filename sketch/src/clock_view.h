#pragma once
// ============================================================================
// clock_view.h — 主页（第 0 页）SKY GRADIENT 版
//   版式：页头(0-26) / 日期条(30) / BJT 七段(50-92) / UTC 七段(98-140)
//         状态条(146-176) / 6 键悬浮坞(186-216) / 页面点(228)
//   配色：全站天空蓝主色 → 本页用最亮一级 C_SKY_LT 作为 accent；
//         BJT 行取主色、UTC 行取中蓝，同色系不同明度区分两地时间。
//   刷新：只重绘变化项；状态条/日期按值变化，数字按时分秒分别重绘。
// ============================================================================
#include <TFT_eSPI.h>
#include <time.h>
#include "ui_widgets.h"
#include "gps_manager.h"
#include "wifi_manager.h"

extern TFT_eSPI tft;

// 七段字形表
static const uint8_t clk_segTbl[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

static const int clk_dx[6] = {58, 90, 132, 164, 202, 234};
#define CLK_DW 28
#define CLK_DH 42
#define CLK_DT 5
#define CLK_Y1 50
#define CLK_Y2 98

static const unsigned char* const clk_wdCp[7] = {0};

// 七段一位
static void clk_digit(int x, int y, uint8_t d, uint16_t on, uint16_t off) {
  uint8_t seg = (d < 10) ? clk_segTbl[d] : 0;
  const int w = CLK_DW, h = CLK_DH, t = CLK_DT;
  tft.fillRect(x + t, y, w - 2 * t, t, (seg & 0x01) ? on : off);
  tft.fillRect(x + w - t, y + t, t, h / 2 - t, (seg & 0x02) ? on : off);
  tft.fillRect(x + w - t, y + h / 2 + t / 2, t, h / 2 - t, (seg & 0x04) ? on : off);
  tft.fillRect(x + t, y + h - t, w - 2 * t, t, (seg & 0x08) ? on : off);
  tft.fillRect(x, y + h / 2 + t / 2, t, h / 2 - t, (seg & 0x10) ? on : off);
  tft.fillRect(x, y + t, t, h / 2 - t, (seg & 0x20) ? on : off);
  tft.fillRect(x + t, y + h / 2 - t / 2, w - 2 * t, t, (seg & 0x40) ? on : off);
}

static void clk_colon(int x, int y, uint16_t c) {
  tft.fillRect(x, y + 11, 4, 4, c);
  tft.fillRect(x, y + 27, 4, 4, c);
}

static void clk_row(int y, int hh, int mm, int ss, uint16_t on, bool rh, bool rm, bool rs) {
  const uint16_t off = C_HDR_BG;
  if (rh) {
    clk_digit(clk_dx[0], y, hh / 10, on, off);
    clk_digit(clk_dx[1], y, hh % 10, on, off);
    clk_colon(clk_dx[1] + CLK_DW + 4, y, on);
  }
  if (rm) {
    clk_digit(clk_dx[2], y, mm / 10, on, off);
    clk_digit(clk_dx[3], y, mm % 10, on, off);
    clk_colon(clk_dx[3] + CLK_DW + 4, y, on);
  }
  if (rs) {
    clk_digit(clk_dx[4], y, ss / 10, on, off);
    clk_digit(clk_dx[5], y, ss % 10, on, off);
  }
}

// 页头右侧状态：卫星 / WiFi / 电池
static void clk_status(bool wifiOK, int sat, bool fix, int bat, bool chg) {
  // 清右侧区域：按页头渐变的同一色阶填，避免出现「补丁块」
  ui_gradRect(150, 0, 170, HDR_H - 1, 0, ui_rgb(17, 48, 82), C_HDR_BG);

  uint16_t sc = fix ? C_AQUA : (sat > 0 ? C_WARN : C_RED);
  ui_icon(UI_IC_GPS, 150, 12, sc);
  tft.setTextFont(1);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(sc);
  char b[6]; sprintf(b, "%d", sat);
  tft.drawString(b, 160, 9);

  ui_icon(UI_IC_WIFI, 184, 12, wifiOK ? C_AQUA : C_RED);

  // 电池：百分比文字在左，电池图形在右
  int bx = 260, by = 8, bw = 38, bh = 9;
  uint16_t bc = chg ? C_AQUA : (bat >= 60 ? C_SKY_LT : (bat >= 30 ? C_WARN : C_RED));
  tft.drawRect(bx, by, bw, bh, C_LINE);
  tft.fillRect(bx + bw, by + 2, 2, bh - 4, C_LINE);
  int fw = (bw - 2) * (bat < 0 ? 0 : bat) / 100;
  if (fw > 0) tft.fillRect(bx + 1, by + 1, fw, bh - 2, bc);
  char pb[6]; sprintf(pb, "%d%%", bat);
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(C_SUB);
  tft.drawString(pb, bx - 6, 8);
}

// 日期条：YYYY-MM-DD 周X + 时间源
static void clk_date(int yr, int mo, int d, int wd, bool gpsSync, bool wifiOK) {
  tft.fillRect(0, 28, SCR_W, 18, ui_bgAt(28));          // 与整屏渐变同色，无缝
  tft.drawFastHLine(0, 28, SCR_W, ui_dark(C_SKY, 28));
  tft.drawFastHLine(0, 45, SCR_W, ui_dark(C_SKY, 18));
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(C_SKY_LT);
  char ds[16];
  sprintf(ds, "%04d-%02d-%02d", yr, mo, d);
  tft.drawString(ds, 8, 30);
  int x = 8 + tft.textWidth(ds) + 8;
  cjk_drawGlyph(x, 30, 0x5468, C_SUB, 1);            // 周
  x += 17;
  static const uint16_t wdCp[7] = {0x65E5, 0x4E00, 0x4E8C, 0x4E09, 0x56DB, 0x4E94, 0x516D};
  cjk_drawGlyph(x, 30, wdCp[wd % 7], C_SKY_MD, 1);

  tft.setTextDatum(TR_DATUM);
  tft.setTextFont(1);
  if (gpsSync)      { tft.setTextColor(C_AQUA);  tft.drawString("GPS SYNC", 314, 33); }
  else if (wifiOK)  { tft.setTextColor(C_SUB);   tft.drawString("NTP", 314, 33); }
  else              { tft.setTextColor(C_RED);   tft.drawString("NO TIME SRC", 314, 33); }
}

// 状态条：卫星/HDOP/海拔/时间源
static void clk_info(int sat, bool fix, float hdop, bool hdopOk, float alt, bool altOk,
                     bool gpsSync, int batt, bool chg) {
  ui_panel(4, 146, 312, 30, 4, C_SKY);
  tft.drawFastVLine(108, 150, 22, C_LINE);
  tft.drawFastVLine(212, 150, 22, C_LINE);
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(1);

  // 卫星
  tft.setTextColor(C_SUB);
  cjk_drawGlyph(10, 152, 0x536B, C_SUB, 1);          // 卫
  cjk_drawGlyph(27, 152, 0x661F, C_SUB, 1);          // 星
  tft.setTextColor(fix ? C_AQUA : C_WARN);
  char s1[12]; sprintf(s1, "%02d %s", sat, fix ? "FIX" : "---");
  tft.setTextDatum(TL_DATUM);
  tft.drawString(s1, 50, 158);

  // 精度
  tft.setTextColor(C_SUB);
  cjk_drawGlyph(116, 152, 0x7CBE, C_SUB, 1);         // 精
  cjk_drawGlyph(133, 152, 0x5EA6, C_SUB, 1);         // 度
  char s2[10];
  if (hdopOk) sprintf(s2, "%.1f", (double)hdop); else strcpy(s2, "--");
  // 用整数避免浮点 printf
  if (hdopOk) { int h10 = (int)(hdop * 10 + 0.5f); sprintf(s2, "%d.%d", h10 / 10, h10 % 10); }
  tft.setTextColor(hdopOk && hdop < 2.0f ? C_AQUA : C_WARN);
  tft.drawString(s2, 158, 158);

  // 海拔
  tft.setTextColor(C_SUB);
  cjk_drawGlyph(220, 152, 0x6D77, C_SUB, 1);         // 海
  cjk_drawGlyph(237, 152, 0x62D4, C_SUB, 1);         // 拔
  char s3[10];
  if (altOk) sprintf(s3, "%dm", (int)(alt + 0.5f)); else strcpy(s3, "--");
  tft.setTextColor(C_TEXT);
  tft.drawString(s3, 262, 158);
}

static void clk_dock(int8_t pressedIdx, int activePage) {
  // 悬浮坞 6 键：全部落在天空蓝阶上，只靠明度区分，避免彩虹果冻感
  static const uint16_t colors[6] = {C_SKY_LT, C_SKY, C_SKY_MD, C_SKY_DK, C_AQUA, ui_rgb(70, 120, 160)};
  static const uint8_t icons[6] = {UI_IC_CLOCK, UI_IC_WEATHER, UI_IC_GPS,
                                   UI_IC_RADAR, UI_IC_RADIO, UI_IC_MENU};
  ui_gradRect(14, 183, 292, 36, 18, ui_rgb(16, 44, 72), ui_rgb(7, 22, 40));
  ui_gradRoundRect(14, 183, 292, 36, 18, C_SKY);
  for (int i = 0; i < 6; i++) {
    ui_fab(ui_dockX[i], UI_DOCK_CY, UI_DOCK_R, colors[i], pressedIdx == i,
           (i < 5 && i == activePage), icons[i]);
  }
}

void drawClockPage(bool forceRedraw) {
  static int prevD = -1, prevMo = -1, phh = -1, pmm = -1, pss = -1, pUhh = -1, pUm = -1, pUs = -1;
  static int pSat = -1, pBat = -2, pFix = -1, pWifi = -1, pChg = -1, pSync = -1;
  static bool dockDrawn = false;

  time_t now = time(nullptr);
  struct tm* ti = localtime(&now);
  int h = ti->tm_hour, m = ti->tm_min, s = ti->tm_sec;
  int yr = ti->tm_year + 1900, mo = ti->tm_mon + 1, d = ti->tm_mday, wd = ti->tm_wday;
  int uh = h - 8; if (uh < 0) uh += 24;

  bool wifiOK = (WiFi.status() == WL_CONNECTED);
  int bat = clockCtrl.getBatteryLevel();
  bool chg = clockCtrl.isCharging();

  if (forceRedraw) {
    prevD = prevMo = phh = pmm = pss = pUhh = pUm = pUs = -1;
    pSat = -1; pBat = -2; pFix = -1; pWifi = -1; pChg = -1; pSync = -1;
    dockDrawn = false;
    ui_bg(C_SKY_LT);
    ui_hdr("BG8TGT", C_SKY_LT);
    // 信标柱：三段渐隐，主色由亮到深
    tft.fillRect(10, 7, 3, 13, C_SKY_WH);
    tft.fillRect(15, 11, 3, 9, C_SKY);
    tft.fillRect(20, 15, 3, 5, C_SKY_DK);
    // BJT / UTC 行标
    tft.setTextFont(1);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(C_SKY_LT);
    tft.drawString("BJT", 10, CLK_Y1 + 4);
    tft.setTextColor(C_SKY_MD);
    tft.drawString("UTC", 10, CLK_Y2 + 4);
    ui_glowHLine(58, CLK_Y1 + CLK_DH + 3, 204, ui_dark(C_SKY_LT, 70));
    ui_glowHLine(58, CLK_Y2 + CLK_DH + 3, 204, ui_dark(C_SKY_MD, 60));
  }

  if (d != prevD || mo != prevMo) {
    prevD = d; prevMo = mo;
    clk_date(yr, mo, d, wd, gps_timeSynced, wifiOK);
  }

  if (pSat != gps_satellites || pFix != (int)gps_hasFix || pWifi != (int)wifiOK ||
      pBat != bat || pChg != (int)chg) {
    pSat = gps_satellites; pFix = (int)gps_hasFix; pWifi = (int)wifiOK; pBat = bat; pChg = (int)chg;
    clk_status(wifiOK, gps_satellites, gps_hasFix, bat, chg);
    clk_info(gps_satellites, gps_hasFix, gps_hdop, gps_hdopValid,
             gps_altitude, gps_altitudeValid, gps_timeSynced, bat, chg);
    pSync = (int)gps_timeSynced;
  }
  if (pSync != (int)gps_timeSynced) {
    pSync = (int)gps_timeSynced;
    clk_date(yr, mo, d, wd, gps_timeSynced, wifiOK);
  }

  if (h != phh || forceRedraw) { phh = h; clk_row(CLK_Y1, h, m, s, C_SKY, true, false, false); }
  if (m != pmm || forceRedraw) { pmm = m; clk_row(CLK_Y1, h, m, s, C_SKY, false, true, false); }
  if (s != pss || forceRedraw) { pss = s; clk_row(CLK_Y1, h, m, s, C_SKY, false, false, true); }
  if (uh != pUhh || forceRedraw) { pUhh = uh; clk_row(CLK_Y2, uh, m, s, C_SKY_MD, true, false, false); }
  if (m != pUm || forceRedraw) { pUm = m; clk_row(CLK_Y2, uh, m, s, C_SKY_MD, false, true, false); }
  if (s != pUs || forceRedraw) { pUs = s; clk_row(CLK_Y2, uh, m, s, C_SKY_MD, false, false, true); }

  if (!dockDrawn) {
    dockDrawn = true;
    clk_dock(-1, currentPage);
    ui_dots(160, 230, 5, 0);
  }
}
