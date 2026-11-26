#pragma once
// ============================================================================
// ui_widgets.h — 「SKY GRADIENT」设计系统（v1.7.40 全站重绘）
//   · 单一色相：天空蓝。所有结构色（背景/面板/边框/分割/网格/标题/按钮）
//     一律走蓝阶，页面之间只靠「明度阶梯」区分，不再出现绿/紫/粉等杂色。
//   · 渐变是主视觉：背景竖向渐变 + 顶部天光、面板渐变填充、边框上亮下暗、
//     进度条双向渐变、按钮立体渐变、悬浮球径向渐变。
//   · 语义色仅两种例外（且只出现在异常态）：C_WARN 暖橙、C_RED 珊瑚红。
//   · 统一页头(26px) + 页脚(22px)，所有页面共用，保证对齐。
//   · 中文：TFT_eSPI 字体只有 ASCII，中文一律走 cjk_font.h 的 16x16 点阵。
// ============================================================================
#include <Arduino.h>
#include <TFT_eSPI.h>
#include "cjk_font.h"

extern TFT_eSPI tft;

#define SCR_W 320
#define SCR_H 240
#define HDR_H 26
#define FTR_Y 218
#define FTR_H 22

// ---------------- 天空蓝阶（深 → 浅，共 6 级） ----------------
// 页面/控件只从这 6 级里取色，保证任何组合都在同一色相内。
#define C_SKY_XD   ui_rgb(1, 78, 140)      // 最深（雷达底盘、暗槽）
#define C_SKY_DK   ui_rgb(2, 132, 205)     // 深（次强调、深填充）
#define C_SKY_MD   ui_rgb(41, 182, 246)    // 中（次强调）
#define C_SKY      ui_rgb(79, 195, 247)    // 主强调（边框、标题、图标）
#define C_SKY_LT   ui_rgb(129, 212, 250)   // 亮（主数值、激活态）
#define C_SKY_WH   ui_rgb(205, 238, 255)   // 最亮（高光、命中文字）
#define C_AQUA     ui_rgb(0, 226, 255)     // 青蓝（播放中/在线，唯一偏青的一级）

// ---------------- 底层次（全部带蓝调，形成层次而非纯黑） ----------------
#define C_BG_TOP   ui_rgb(11, 34, 62)      // 背景渐变顶
#define C_BG_BOT   ui_rgb(2, 6, 14)        // 背景渐变底
#define C_PANEL_T  ui_rgb(15, 42, 70)      // 面板渐变顶
#define C_PANEL_B  ui_rgb(8, 24, 44)       // 面板渐变底
#define C_PANEL    ui_rgb(11, 33, 57)      // 面板中间调（局部重绘的「清屏色」，与渐变端点差值小）
#define C_PANEL_DK ui_rgb(9, 27, 47)       // 次级面板 / 条目底
#define C_HDR_BG   ui_rgb(6, 18, 34)       // 页头页脚压暗层

// ---------------- 线与文字 ----------------
#define C_LINE     ui_rgb(26, 72, 110)     // 边框 / 分割线
#define C_LINE_LT  ui_rgb(46, 108, 156)    // 亮分割线
#define C_GRID     ui_rgb(12, 42, 68)      // 背景网格
#define C_TEXT     ui_rgb(232, 245, 255)   // 正文（微蓝白，避免纯白刺眼）
#define C_SUB      ui_rgb(128, 172, 208)   // 次要文字（蓝灰）

// ---------------- 语义例外（仅异常态出现） ----------------
#define C_WARN     ui_rgb(255, 176, 84)    // 警告：弱信号 / 无定位 / 低电
#define C_RED      ui_rgb(255, 107, 107)   // 错误 / 删除 / 断电

// ---------------- 旧语义名 → 天空蓝阶（各页面大量引用，一处映射全站换肤） ----------------
#define C_CYAN     C_SKY                   // 原主强调
#define C_TEAL     C_SKY_MD                // 原次强调
#define C_GREEN    C_AQUA                  // 原播放态
#define C_VIOLET   C_SKY_DK                // 原紫色分支
#define C_PINK     C_SKY_LT                // 原粉色分支
#define C_AMBER    C_WARN                  // 原暖色告警
#define C_DIM      ui_rgb(90, 130, 168)

// ---------------- 颜色工具 ----------------
static inline uint16_t ui_rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}
static inline uint16_t ui_scale(uint16_t c, uint16_t num, uint16_t den) {
  int r = ((int)((c >> 11) & 0x1F) * num) / den;
  int g = ((int)((c >> 5) & 0x3F) * num) / den;
  int b = ((int)(c & 0x1F) * num) / den;
  if (r > 31) r = 31; if (r < 0) r = 0;
  if (g > 63) g = 63; if (g < 0) g = 0;
  if (b > 31) b = 31; if (b < 0) b = 0;
  return (uint16_t)((r << 11) | (g << 5) | b);
}
static inline uint16_t ui_dark(uint16_t c, uint8_t pct) { return ui_scale(c, pct, 100); }
static inline uint16_t ui_mix(uint16_t a, uint16_t b, uint8_t t) {
  int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  return (uint16_t)(((ar + (br - ar) * t / 255) << 11) |
                    ((ag + (bg - ag) * t / 255) << 5) |
                    (ab + (bb - ab) * t / 255));
}

// ---------------- 几何 ----------------
static int ui_isqrt(int v) { int s = 0; while ((s + 1) * (s + 1) <= v) s++; return s; }
static int ui_edgeInset(int r, int dy) {
  if (dy >= r || r <= 0) return 0;
  int v = r * r - (r - dy) * (r - dy);
  if (v < 0) v = 0;
  return r - ui_isqrt(v);
}

// ---------------- 基础绘制 ----------------
// 竖向渐变矩形（支持圆角），一次 startWrite 批量推送，避免逐行开关事务
static void ui_gradRect(int x, int y, int w, int h, int r, uint16_t top, uint16_t bot, bool gloss = false) {
  if (w <= 0 || h <= 0) return;
  int last = (h > 1) ? h - 1 : 1;
  int half = h / 2;
  tft.startWrite();
  for (int dy = 0; dy < h; dy++) {
    int ins = 0;
    if (dy < r) ins = ui_edgeInset(r, dy);
    else if (last - dy < r) ins = ui_edgeInset(r, last - dy);
    uint16_t c = ui_mix(top, bot, (uint8_t)(dy * 255 / last));
    if (gloss) {
      int gl = (dy < half) ? (half - dy) * 80 / (half + 1) : 0;
      if (gl > 0) c = ui_mix(c, 0xFFFF, (uint8_t)gl);
    }
    tft.drawFastHLine(x + ins, y + dy, w - 2 * ins, c);
  }
  tft.endWrite();
}

static void ui_glowHLine(int x, int y, int w, uint16_t c) {
  tft.drawFastHLine(x, y + 1, w, ui_dark(c, 35));
  tft.drawFastHLine(x, y, w, c);
}

// 竖向渐变的 1px 线（天空蓝渐变边框的左右边）
static void ui_gradVLine(int x, int y, int h, uint16_t top, uint16_t bot) {
  if (h <= 0) return;
  int last = (h > 1) ? h - 1 : 1;
  tft.startWrite();
  for (int dy = 0; dy < h; dy++)
    tft.drawPixel(x, y + dy, ui_mix(top, bot, (uint8_t)(dy * 255 / last)));
  tft.endWrite();
}

// 渐变描边圆角框：整体轮廓用中间色，上边提亮、下边压暗，左右竖向过渡
static void ui_gradRoundRect(int x, int y, int w, int h, int r, uint16_t accent) {
  if (w <= 2 || h <= 2) return;
  if (r > h / 2) r = h / 2;
  if (r > w / 2) r = w / 2;
  uint16_t hi = ui_mix(accent, 0xFFFF, 80);      // 顶部：偏白的天空蓝
  uint16_t lo = ui_dark(accent, 38);             // 底部：深天空蓝
  tft.drawRoundRect(x, y, w, h, r, accent);      // 整体轮廓
  int straight = w - 2 * r;
  if (straight > 0) {
    tft.drawFastHLine(x + r, y, straight, hi);          // 上边提亮
    tft.drawFastHLine(x + r, y + h - 1, straight, lo);  // 下边压暗
  }
  int vseg = h - 2 * r;
  if (vseg > 0) {
    ui_gradVLine(x, y + r, vseg, hi, lo);
    ui_gradVLine(x + w - 1, y + r, vseg, accent, ui_dark(accent, 52));
  }
}

// 取背景渐变在某个 y 上的实际颜色：局部重绘（清除一块区域）时用它填，
// 才能和整屏渐变无缝衔接，否则会看到一块「补丁色」。
static inline uint16_t ui_bgAt(int y) {
  if (y < 0) y = 0;
  if (y >= SCR_H) y = SCR_H - 1;
  return ui_mix(C_BG_TOP, C_BG_BOT, (uint8_t)(y * 255 / (SCR_H - 1)));
}
// 用背景色填一块区域（保持渐变连续）
static void ui_bgClear(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) return;
  tft.startWrite();
  for (int dy = 0; dy < h; dy++) tft.drawFastHLine(x, y + dy, w, ui_bgAt(y + dy));
  tft.endWrite();
}

// 面板体：渐变填充（顶亮底暗）+ 渐变描边，全站统一质感
static void ui_panel(int x, int y, int w, int h, int r, uint16_t accent) {
  ui_gradRect(x, y, w, h, r, C_PANEL_T, C_PANEL_B);
  ui_gradRoundRect(x, y, w, h, r, accent);
}

// 页面背景：天空蓝竖向渐变 + 32px 网格 + 顶部天光（中亮两侧暗）
static void ui_bg(uint16_t accent) {
  ui_gradRect(0, 0, SCR_W, SCR_H, 0, C_BG_TOP, C_BG_BOT);
  tft.startWrite();
  for (int x = 0; x < SCR_W; x += 32) tft.drawFastVLine(x, 0, SCR_H, C_GRID);
  for (int y = 0; y < SCR_H; y += 32) tft.drawFastHLine(0, y, SCR_W, C_GRID);
  tft.endWrite();
  // 顶部天光：中间最亮，向两侧衰减，叠在渐变底色上形成「天空」感
  tft.startWrite();
  for (int y = 0; y < 10; y++) {
    uint8_t a = (uint8_t)(90 - y * 9);
    for (int x = 0; x < SCR_W; x += 8) {
      int dx = (x + 4) - SCR_W / 2; if (dx < 0) dx = -dx;
      int k = 255 - dx * 255 / (SCR_W / 2 + 1);
      uint16_t c = ui_mix(C_BG_TOP, accent, (uint8_t)((int)a * k / 255));
      tft.fillRect(x, y, 8, 1, c);
    }
  }
  tft.endWrite();
  tft.drawFastHLine(0, 0, SCR_W, ui_mix(accent, 0xFFFF, 150));
  tft.drawFastHLine(0, 1, SCR_W, ui_dark(accent, 70));
  tft.drawFastHLine(0, 2, SCR_W, ui_dark(accent, 30));
}

// ---------------- 页头 / 页脚 ----------------
static void ui_hdr(const char* title, uint16_t accent) {
  // 页头：渐变底 + 左侧 3px 渐变色条 + 底部双线（亮线压暗线）
  ui_gradRect(0, 0, SCR_W, HDR_H, 0, ui_rgb(17, 48, 82), C_HDR_BG);
  ui_gradVLine(0, 0, HDR_H - 1, ui_mix(accent, 0xFFFF, 120), accent);
  ui_gradVLine(1, 0, HDR_H - 1, ui_mix(accent, 0xFFFF, 70), ui_dark(accent, 60));
  ui_gradVLine(2, 0, HDR_H - 1, ui_dark(accent, 70), ui_dark(accent, 35));
  tft.drawFastHLine(0, HDR_H - 2, SCR_W, ui_dark(accent, 55));
  tft.drawFastHLine(0, HDR_H - 1, SCR_W, ui_mix(accent, 0xFFFF, 60));
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(C_TEXT);
  int x = 38;
  const char* p = title;
  while (*p) {
    const char* save = p;
    uint16_t cp = cjk_next(p);
    if (cp < 0x80) {
      char buf[3] = {(char)cp, 0, 0};
      tft.drawString(buf, x, 5);
      x += tft.textWidth(buf);
    } else if (cp) {
      cjk_drawGlyph(x, 5, cp, ui_mix(accent, 0xFFFF, 120), 1);
      x += 17;
    } else {
      p = save + 1;
    }
  }
  // 标题下划线：渐变收尾
  if (x > 40) ui_glowHLine(38, HDR_H - 5, x - 38 + 4, ui_dark(accent, 65));
}

static void ui_dots(int cx, int y, uint8_t count, uint8_t active) {
  int gap = 13;
  int x0 = cx - (count - 1) * gap / 2;
  for (uint8_t i = 0; i < count; i++) {
    if (i == active) {
      tft.fillCircle(x0 + i * gap, y, 3, C_AQUA);
      tft.drawCircle(x0 + i * gap, y, 5, ui_dark(C_AQUA, 50));
      tft.drawCircle(x0 + i * gap, y, 6, ui_dark(C_AQUA, 25));
    } else {
      tft.drawCircle(x0 + i * gap, y, 3, C_LINE);
    }
  }
}

static void ui_footer(uint8_t page, const char* hint) {
  ui_gradRect(0, FTR_Y, SCR_W, FTR_H, 0, ui_rgb(8, 26, 44), ui_rgb(2, 8, 16));
  tft.drawFastHLine(0, FTR_Y, SCR_W, C_LINE);
  tft.drawFastHLine(0, FTR_Y + 1, SCR_W, ui_dark(C_SKY, 30));
  ui_dots(160, FTR_Y + 11, 5, page);
  if (hint) {
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString(hint, 6, FTR_Y + 8);
  }
}

// ---------------- 面板 ----------------
static void ui_frame(int x, int y, int w, int h, const char* title, uint16_t accent) {
  // 渐变填充 + 渐变描边（原来纯色填充，现在整块面板自带上下明暗过渡）
  ui_panel(x, y, w, h, 4, accent);
  // 左上 / 右上角标亮块，强化 HUD 感
  tft.drawFastHLine(x, y, 8, ui_mix(accent, 0xFFFF, 100));
  tft.drawFastVLine(x, y, 8, ui_mix(accent, 0xFFFF, 100));
  tft.drawFastHLine(x + w - 8, y, 8, ui_mix(accent, 0xFFFF, 60));
  tft.drawFastVLine(x + w - 1, y, 8, ui_dark(accent, 60));
  if (title) {
    // 标题放右上角：左侧留给内容（中文标签从 x+10 开始，不会打架）
    tft.setTextDatum(TR_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(ui_mix(accent, 0xFFFF, 160));
    tft.drawString(title, x + w - 8, y + 4);
    int tw = tft.textWidth(title);
    tft.fillRect(x + w - 8 - tw, y + 12, tw, 1, ui_dark(accent, 80));
  }
}

// ---------------- 进度条 / 芯片 ----------------
static void ui_bar(int x, int y, int w, int h, int pct, uint16_t color) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  tft.drawRect(x, y, w, h, C_LINE);
  int fill = (w - 2) * pct / 100;
  if (fill > 0) {
    // 填充：竖向渐变（上亮下暗）+ 顶线高光，横向从深到亮形成发光条
    tft.startWrite();
    for (int dy = 1; dy < h - 1; dy++) {
      uint16_t c = ui_mix(ui_mix(color, 0xFFFF, (uint8_t)(dy == 1 ? 70 : 0)), ui_dark(color, 42),
                          (uint8_t)((dy - 1) * 255 / (h > 2 ? h - 2 : 1)));
      tft.drawFastHLine(x + 1, y + dy, fill, c);
    }
    tft.endWrite();
    tft.drawFastHLine(x + 1, y + 1, fill, ui_mix(color, 0xFFFF, 90));
    tft.drawFastVLine(x + fill, y + 1, h - 2, ui_mix(color, 0xFFFF, 40));
  }
}

static void ui_chip(int x, int y, const char* label, uint16_t fg, uint16_t bg) {
  tft.setTextFont(1);
  int w = tft.textWidth(label) + 9;
  // 芯片底：淡色渐变 + 同色描边，替代原来死板的纯色块
  ui_gradRect(x, y, w, 13, 3, ui_mix(bg, fg, 40), ui_mix(bg, fg, 8));
  tft.drawRoundRect(x, y, w, 13, 3, ui_dark(fg, 75));
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(fg);
  tft.drawString(label, x + 4, y + 3);
}

// ---------------- 图标（矢量） ----------------
enum {
  UI_IC_CLOCK = 0, UI_IC_WEATHER, UI_IC_GPS, UI_IC_RADAR, UI_IC_MENU,
  UI_IC_BACK, UI_IC_POWER, UI_IC_TRASH, UI_IC_WIFI, UI_IC_PHONE,
  UI_IC_RADIO, UI_IC_HOME
};

static void ui_icon(uint8_t id, int cx, int cy, uint16_t c) {
  switch (id) {
    case UI_IC_CLOCK:
      tft.drawCircle(cx, cy, 7, c); tft.drawLine(cx, cy, cx, cy - 5, c);
      tft.drawLine(cx, cy, cx + 4, cy + 2, c); tft.drawPixel(cx, cy, c);
      break;
    case UI_IC_WEATHER:
      tft.drawCircle(cx - 3, cy - 2, 3, c); tft.drawCircle(cx + 2, cy - 1, 4, c);
      tft.drawFastHLine(cx - 7, cy + 3, 14, c); tft.drawFastHLine(cx - 5, cy + 5, 11, c);
      break;
    case UI_IC_GPS:
      tft.drawCircle(cx, cy - 3, 5, c); tft.drawPixel(cx, cy - 3, c);
      tft.drawLine(cx - 3, cy, cx, cy + 8, c); tft.drawLine(cx + 3, cy, cx, cy + 8, c);
      break;
    case UI_IC_RADAR:
      tft.drawCircle(cx, cy, 7, c); tft.drawCircle(cx, cy, 3, c);
      tft.drawLine(cx, cy, cx + 6, cy - 4, c); tft.drawPixel(cx + 5, cy - 3, c);
      break;
    case UI_IC_MENU:
      tft.drawCircle(cx, cy, 2, c); tft.drawCircle(cx, cy, 6, c);
      tft.drawFastVLine(cx, cy - 8, 2, c); tft.drawFastVLine(cx, cy + 7, 2, c);
      tft.drawFastHLine(cx - 8, cy, 2, c); tft.drawFastHLine(cx + 7, cy, 2, c);
      break;
    case UI_IC_BACK:
      tft.drawLine(cx + 5, cy - 6, cx - 3, cy, c); tft.drawLine(cx - 3, cy, cx + 5, cy + 6, c);
      break;
    case UI_IC_POWER:
      tft.drawCircle(cx, cy, 6, c); tft.drawFastVLine(cx, cy - 7, 7, c);
      break;
    case UI_IC_TRASH:
      tft.drawRect(cx - 5, cy - 3, 10, 11, c); tft.drawFastHLine(cx - 7, cy - 5, 15, c);
      break;
    case UI_IC_WIFI:
      for (int i = 0; i < 3; i++) tft.drawRect(cx - 7 + i * 3, cy + 3 - i * 5, 3, 3 + i * 5, c);
      break;
    case UI_IC_PHONE:
      tft.drawRoundRect(cx - 4, cy - 7, 9, 14, 2, c); tft.drawFastHLine(cx - 2, cy + 4, 5, c);
      break;
    case UI_IC_RADIO:
      tft.drawRect(cx - 7, cy - 4, 14, 9, c);
      tft.drawCircle(cx + 2, cy, 2, c);
      tft.drawFastVLine(cx - 5, cy - 2, 4, c);
      tft.drawLine(cx - 8, cy + 5, cx + 2, cy - 8, c);
      break;
    case UI_IC_HOME:
      tft.drawLine(cx - 7, cy, cx, cy - 6, c);
      tft.drawLine(cx, cy - 6, cx + 7, cy, c);
      tft.drawRect(cx - 5, cy, 10, 7, c);
      break;
  }
}

// ---------------- 控件 ----------------
static void ui_btn3d(int x, int y, int w, int h, int r, uint16_t base,
                     const char* label, uint8_t font, bool pressed,
                     uint16_t fg = C_TEXT, uint8_t size = 1) {
  if (!pressed) {
    // 投影 → 渐变面 → 顶部高光 → 底部暗边，四层叠出厚度
    tft.fillRoundRect(x + 1, y + 3, w, h, r, ui_rgb(2, 8, 16));
    ui_gradRect(x, y, w, h, r, ui_mix(base, 0xFFFF, 42), ui_dark(base, 34), true);
    tft.drawRoundRect(x, y, w, h, r, ui_mix(base, 0xFFFF, 95));
    tft.drawFastHLine(x + r, y + 1, w - 2 * r, ui_mix(base, 0xFFFF, 150));
    tft.drawFastHLine(x + r, y + h - 2, w - 2 * r, ui_dark(base, 55));
  } else {
    ui_gradRect(x, y + 2, w, h, r, ui_dark(base, 28), ui_mix(base, 0xFFFF, 25), false);
    tft.drawRoundRect(x, y + 2, w, h, r, ui_dark(base, 22));
    tft.drawFastHLine(x + r, y + 2, w - 2 * r, ui_dark(base, 15));
  }
  if (label) {
    bool cjk = false;
    for (const char* p = label; *p; p++) if ((uint8_t)*p >= 0x80) { cjk = true; break; }
    if (cjk) {
      int tw = cjk_width(label, 1);
      int tx = x + (w - tw) / 2;
      int ty = y + h / 2 - 8 + (pressed ? 3 : 1);
      while (*label) {
        const char* save = label;
        uint16_t cp = cjk_next(label);
        if (cp < 0x80) { tx += 8; }
        else if (cp) { cjk_drawGlyph(tx, ty, cp, fg, 1); tx += 17; }
        else { label = save + 1; }
      }
    } else {
      tft.setTextDatum(MC_DATUM);
      tft.setTextFont(font);
      tft.setTextSize(size);
      tft.setTextColor(fg);
      tft.drawString(label, x + w / 2, y + h / 2 + (pressed ? 3 : 1));
    }
  }
}

static void ui_fab(int cx, int cy, int r, uint16_t base, bool pressed, bool active, uint8_t icon) {
  if (!pressed) {
    tft.fillCircle(cx, cy + 2, r + 1, ui_rgb(2, 8, 16));
    tft.drawCircle(cx, cy, r + 2, ui_rgb(10, 34, 58));
  }
  // 径向渐变：顶部偏白 → 底部深蓝，模拟球面受光
  uint16_t top = pressed ? ui_dark(base, 42) : ui_mix(base, 0xFFFF, 85);
  uint16_t bot = pressed ? ui_mix(base, 0xFFFF, 18) : ui_dark(base, 30);
  int span = (2 * r) > 1 ? (2 * r) : 1;
  tft.startWrite();
  for (int dy = -r; dy <= r; dy++) {
    int half = ui_isqrt(r * r - dy * dy);
    uint16_t c = ui_mix(top, bot, (uint8_t)((dy + r) * 255 / span));
    tft.drawFastHLine(cx - half, cy + dy, half * 2 + 1, c);
  }
  tft.endWrite();
  tft.drawCircle(cx, cy, r, ui_mix(base, 0xFFFF, 60));
  if (active) {
    tft.drawCircle(cx, cy, r + 2, C_AQUA);
    tft.drawCircle(cx, cy, r + 3, ui_dark(C_AQUA, 45));
  }
  ui_icon(icon, cx, cy + (pressed ? 1 : 0), 0xFFFF);
}

// ---------------- 页头返回键（除主页外每页都有） ----------------
#define UI_BACK_X 4
#define UI_BACK_Y 4
#define UI_BACK_W 27
#define UI_BACK_H 18

static void ui_backChip() {
  ui_gradRect(UI_BACK_X, UI_BACK_Y, UI_BACK_W, UI_BACK_H, 4, ui_rgb(24, 62, 98), ui_rgb(10, 30, 52));
  tft.drawRoundRect(UI_BACK_X, UI_BACK_Y, UI_BACK_W, UI_BACK_H, 4, ui_mix(C_SKY, 0xFFFF, 60));
  int cx = UI_BACK_X + 9, cy = UI_BACK_Y + UI_BACK_H / 2;
  tft.drawLine(cx + 4, cy - 4, cx - 2, cy, C_SKY_WH);
  tft.drawLine(cx - 2, cy, cx + 4, cy + 4, C_SKY_WH);
  tft.fillTriangle(UI_BACK_X + 15, cy - 3, UI_BACK_X + 15, cy + 3, UI_BACK_X + 20, cy, C_SKY_LT);
}

static bool ui_backHit(int x, int y) {
  return (x >= UI_BACK_X - 3 && x < UI_BACK_X + UI_BACK_W + 3 &&
          y >= UI_BACK_Y - 3 && y < UI_BACK_Y + UI_BACK_H + 3);
}

// ---------------- 底部悬浮坞（6 个 FAB） ----------------
#define UI_DOCK_CY   201
#define UI_DOCK_R    15
static const int ui_dockX[6] = {40, 88, 136, 184, 232, 280};

static int ui_dockHit(int x, int y) {
  for (int i = 0; i < 6; i++) {
    int dx = x - ui_dockX[i], dy = y - UI_DOCK_CY;
    if (dx * dx + dy * dy <= (UI_DOCK_R + 7) * (UI_DOCK_R + 7)) return i;
  }
  return -1;
}
