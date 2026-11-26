#pragma once
// ============================================================================
// radar_view.h — 卫星天空视图（第 3 页）TECH HUD 版
//   极坐标雷达（仰角→半径，方位角→角度）+ 右侧卫星列表 + 页脚统计
// ============================================================================
#include <TFT_eSPI.h>
#include "ui_widgets.h"
#include "gps_manager.h"

extern TFT_eSPI tft;

// SNR → 颜色：强台青蓝、中台亮天蓝、弱台警告橙、极弱红（只有异常才跳出蓝色系）
static inline uint16_t radar_snrColor(int snr) {
  if (snr >= 30) return C_AQUA;
  if (snr >= 20) return C_SKY_LT;
  if (snr >= 10) return C_WARN;
  return C_RED;
}

static void radar_drawBase(int cx, int cy, int r) {
  // 底盘
  tft.fillCircle(cx, cy, r + 4, ui_rgb(9, 30, 52));
  tft.drawCircle(cx, cy, r + 4, C_LINE);
  // 距离环
  tft.drawCircle(cx, cy, r, C_SKY_XD);
  tft.drawCircle(cx, cy, r * 2 / 3, ui_dark(C_SKY_DK, 75));
  tft.drawCircle(cx, cy, r / 3, ui_dark(C_SKY_MD, 55));
  // 十字 + 45° 斜线
  tft.drawFastVLine(cx, cy - r, 2 * r, ui_rgb(22, 62, 96));
  tft.drawFastHLine(cx - r, cy, 2 * r, ui_rgb(22, 62, 96));
  int d = r * 71 / 100;
  tft.drawLine(cx - d, cy - d, cx + d, cy + d, ui_rgb(18, 50, 80));
  tft.drawLine(cx - d, cy + d, cx + d, cy - d, ui_rgb(18, 50, 80));
  // 中心
  tft.fillCircle(cx, cy, 3, C_SKY_LT);
  tft.drawCircle(cx, cy, 5, ui_dark(C_SKY, 60));
  // 方位标
  const char* card[4] = {"N", "E", "S", "W"};
  int px[4] = {cx, cx + r + 11, cx, cx - r - 11};
  int py[4] = {cy - r - 11, cy, cy + r + 11, cy};
  for (int i = 0; i < 4; i++) {
    tft.fillCircle(px[i], py[i], 7, C_PANEL_DK);
    tft.drawCircle(px[i], py[i], 7, ui_dark(C_SKY, 70));
    tft.setTextDatum(CC_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString(card[i], px[i], py[i]);
  }
  // 仰角刻度
  tft.setTextFont(1);
  tft.setTextDatum(CC_DATUM);
  tft.setTextColor(ui_rgb(118, 162, 200));
  tft.drawString("30", cx + r * 2 / 3 - 12, cy - 9);
  tft.drawString("60", cx + r / 3 + 10, cy - 8);
}

void drawRadarPage(bool forceRedraw) {
  static bool layoutDrawn = false;
  static unsigned long lastMs = 0;
  static int prevTracked = -1, prevUsed = -1, prevTotal = -1, prevFix = -1;

  const int cx = 98, cy = 116, r = 74;

  if (forceRedraw) {
    layoutDrawn = false;
    prevTracked = prevUsed = prevTotal = -1; prevFix = -1;
  }
  if (millis() - lastMs < 1000 && layoutDrawn) return;
  lastMs = millis();

  if (!layoutDrawn) {
    layoutDrawn = true;
    ui_bg(C_SKY_DK);
    ui_hdr("卫星雷达", C_SKY_DK);
    ui_backChip();
    tft.setTextDatum(TR_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("SKY PLOT", 314, 3);
    radar_drawBase(cx, cy, r);

    // 右侧列表框
    ui_frame(186, 30, 130, 176, "TRACKED", C_SKY_DK);
    tft.setTextFont(1);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(C_SUB);
    tft.drawString("ID", 192, 46);
    tft.drawString("EL/AZ", 216, 46);
    tft.drawString("SNR", 288, 46);
    tft.drawFastHLine(190, 56, 122, C_LINE);
    ui_footer(3, "tap = gps");
  }

  // 动态：清盘后重画
  tft.fillCircle(cx, cy, r + 3, ui_rgb(9, 30, 52));
  radar_drawBase(cx, cy, r);

  // 排序（按 SNR 降序）
  static SatInfo sorted[MAX_SATS];
  int ns = gps_satCount;
  if (ns > MAX_SATS) ns = MAX_SATS;
  for (int i = 0; i < ns; i++) sorted[i] = gps_sats[i];
  for (int i = 0; i < ns - 1; i++)
    for (int j = i + 1; j < ns; j++)
      if (sorted[j].snr > sorted[i].snr) { SatInfo t = sorted[i]; sorted[i] = sorted[j]; sorted[j] = t; }

  // 雷达点
  for (int i = 0; i < ns && i < 20; i++) {
    if (sorted[i].elevation < 0) continue;
    float az = (sorted[i].azimuth - 90) * PI / 180.0f;
    float rr = r * (1.0f - sorted[i].elevation / 90.0f);
    int sx = cx + (int)(rr * cos(az));
    int sy = cy + (int)(rr * sin(az));
    uint16_t c = radar_snrColor(sorted[i].snr);
    int sz = (sorted[i].snr >= 30) ? 4 : (sorted[i].snr >= 20 ? 3 : 2);
    tft.drawCircle(sx, sy, sz + 3, ui_dark(c, 45));
    tft.fillCircle(sx, sy, sz, c);
    tft.drawPixel(sx, sy, 0xFFFF);
    if (sorted[i].snr >= 22) {
      char pb[8];
      sprintf(pb, "%s%d", sorted[i].constellation == 'B' ? "C" : "", sorted[i].prn);
      tft.setTextFont(1);
      tft.setTextDatum(BC_DATUM);
      tft.setTextColor(c);
      tft.drawString(pb, sx, sy - sz - 2);
    }
  }

  // 列表
  tft.fillRect(190, 58, 122, 144, C_PANEL);
  int rowH = 15;
  for (int i = 0; i < ns && i < 10; i++) {
    int y = 58 + i * rowH;
    if (i % 2 == 0) tft.fillRect(190, y, 122, rowH, C_PANEL_DK);
    uint16_t c = radar_snrColor(sorted[i].snr);
    // 星座徽标
    char cons = sorted[i].constellation;
    // 星座徽标：只换明度（北斗最亮 → GPS 青 → 伽利略中蓝 → 其他深蓝）
    uint16_t badge = (cons == 'B') ? C_SKY_LT : (cons == 'G' ? C_AQUA : (cons == 'L' ? C_SKY_MD : C_SKY_DK));
    tft.fillCircle(196, y + 7, 5, ui_dark(badge, 45));
    tft.drawCircle(196, y + 7, 5, badge);
    tft.setTextDatum(CC_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_TEXT);
    char cb[2] = {(char)(cons), 0};
    tft.drawString(cb, 196, y + 7);
    // PRN
    tft.setTextDatum(TL_DATUM);
    char pb[8]; sprintf(pb, "%d", sorted[i].prn);
    tft.setTextColor(C_TEXT);
    tft.drawString(pb, 206, y + 4);
    // 仰角/方位
    char ab[12]; sprintf(ab, "%d/%d", sorted[i].elevation, sorted[i].azimuth);
    tft.setTextColor(C_SUB);
    tft.drawString(ab, 224, y + 4);
    // SNR 条
    int barW = 26;
    tft.drawRect(262, y + 5, barW, 6, C_LINE);
    int fill = barW * sorted[i].snr / 50;
    if (fill > barW) fill = barW;
    if (fill > 0) tft.fillRect(263, y + 6, fill, 4, c);
    char sb[6]; sprintf(sb, "%d", sorted[i].snr);
    tft.setTextColor(c);
    tft.drawString(sb, 292, y + 4);
  }

  // 页脚统计
  int tracked = 0, used = 0, bds = 0;
  for (int i = 0; i < ns; i++) {
    if (gps_sats[i].snr > 0) tracked++;
    if (gps_sats[i].snr >= 20) used++;
    if (gps_sats[i].constellation == 'B') bds++;
  }
  int fixKey = (int)gps_hasFix;
  if (tracked != prevTracked || used != prevUsed || ns != prevTotal || fixKey != prevFix) {
    prevTracked = tracked; prevUsed = used; prevTotal = ns; prevFix = fixKey;
    tft.fillRect(0, FTR_Y, SCR_W, FTR_H, C_HDR_BG);
    tft.drawFastHLine(0, FTR_Y, SCR_W, C_LINE);
    ui_chip(6, FTR_Y + 5, gps_hasFix ? "FIXED" : "NO FIX",
            gps_hasFix ? C_AQUA : C_RED, gps_hasFix ? ui_mix(C_PANEL, C_AQUA, 70) : ui_mix(C_PANEL, C_RED, 70));
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    char b[56];
    sprintf(b, "S:%02d  TRK:%02d  USE:%02d  BDS:%02d", ns, tracked, used, bds);
    tft.drawString(b, 64, FTR_Y + 8);
    ui_dots(280, FTR_Y + 11, 5, 3);
  }
}
