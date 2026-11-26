#pragma once
// ============================================================================
// radio_view.h — 网络收音机页 v3（24 台 + HLS 标识 + 翻页）
//   版式：页头 / 播放器(30-94) / 流信息(30-94 右) / 电台表(98-164, 3 行/页)
//         控制条(168-212) / 页脚
//   命中码：1=播放 2=下一台 3=上一台 4=音量- 5=音量+ 6=列表上翻 7=列表下翻
//           10+i = 选择第 i 台
// ============================================================================
#include <TFT_eSPI.h>
#include "ui_widgets.h"
#include "radio_manager.h"

extern TFT_eSPI tft;

#define RL_Y0    114
#define RL_ROWH  16
#define RL_ROWS  3

static const int rl_upX = 268, rl_dnX = 292, rl_btnY = 100, rl_btnW = 20, rl_btnH = 12;

int radioPageHit(int x, int y) {
  if (y >= 172 && y <= 208) {
    if (x >= 4 && x < 60) return 3;
    if (x >= 64 && x < 184) return 1;
    if (x >= 188 && x < 244) return 2;
    if (x >= 248 && x < 282) return 4;
    if (x >= 286 && x < 316) return 5;
  }
  if (y >= rl_btnY && y < rl_btnY + rl_btnH) {
    if (x >= rl_upX && x < rl_upX + rl_btnW) return 6;
    if (x >= rl_dnX && x < rl_dnX + rl_btnW + 2) return 7;
  }
  if (y >= RL_Y0 && y < RL_Y0 + RL_ROWH * RL_ROWS) {
    int page = radioIndex / RL_ROWS;
    int row = (y - RL_Y0) / RL_ROWH;
    int idx = page * RL_ROWS + row;
    if (idx >= 0 && idx < radioCount) return 10 + idx;
  }
  return 0;
}

static const char* radioKindTag(uint8_t k) {
  if (k == RS_HLS) return "HLS";
  if (k == RS_PCM) return "PCM";
  return "MP3";
}

static uint16_t radioKindColor(uint8_t k) {
  if (k == RS_HLS) return C_SKY_LT;
  if (k == RS_PCM) return C_AQUA;
  return C_SKY;
}

// 分组色带：中央最亮 → 云南青蓝 → 省台中蓝 → 地方深蓝 → 网络蓝灰
static uint16_t radioGroupColor(uint8_t g) {
  switch (g) {
    case 0: return C_SKY_WH;
    case 1: return C_AQUA;
    case 2: return C_SKY_MD;
    case 4: return ui_rgb(96, 148, 186);
    default: return C_SKY_DK;
  }
}

// 列表头右侧：当前页所属分组名（翻页后需重绘，故独立成函数）
static void radio_drawGroupTag(void) {
  int idx = (radioIndex / RL_ROWS) * RL_ROWS;
  if (idx >= radioCount) idx = 0;
  uint8_t g = radioGroupOfName(radioStations[idx].name);
  uint16_t gc = radioGroupColor(g);
  tft.fillRect(118, 99, 62, 12, C_PANEL);
  tft.fillRect(118, 99, 2, 12, gc);
  int gx = 123;
  const char* q = radioGroupLabel(g);
  while (*q) {
    uint16_t cp = cjk_next(q);
    if (cp) { cjk_drawGlyph(gx, 99, cp, gc, 1); gx += 17; }
  }
}

static void radio_drawList(void) {
  int page = radioIndex / RL_ROWS;
  tft.fillRect(6, RL_Y0 - 2, 308, RL_ROWH * RL_ROWS + 4, C_PANEL);
  for (int i = 0; i < RL_ROWS; i++) {
    int idx = page * RL_ROWS + i;
    if (idx >= radioCount) break;
    int y = RL_Y0 + i * RL_ROWH;
    bool act = (idx == radioIndex);
    uint8_t g = radioGroupOfName(radioStations[idx].name);
    uint16_t gc = radioGroupColor(g);
    if (act) {
      // 选中行：蓝调渐变底 + 青蓝描边（原来是绿色块，与全站天空蓝不协调）
      ui_gradRect(7, y, 306, RL_ROWH - 1, 3, ui_mix(C_PANEL_T, gc, 60), ui_mix(C_PANEL_B, gc, 30));
      tft.drawRoundRect(7, y, 306, RL_ROWH - 1, 3, ui_mix(gc, 0xFFFF, 40));
    }
    // 分组色带（左边缘 2px 竖条）
    tft.fillRect(8, y + 2, 2, RL_ROWH - 5, gc);
    // 序号
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(act ? gc : C_SUB);
    char nb[4]; sprintf(nb, "%02d", idx + 1);
    tft.drawString(nb, 12, y + 4);
    // 名称（中文用已有字模，缺字自动跳过）
    int tx = 34;
    const char* p = radioStations[idx].name.c_str();
    while (*p && tx < 150) {
      const char* save = p;
      uint16_t cp = cjk_next(p);
      if (cp < 0x80) {
        char b[2] = {(char)cp, 0};
        tft.setTextFont(2);
        int w = tft.textWidth(b);
        if (tx + w > 152) break;          // 防止半个字压到右侧类型徽标
        tft.setTextColor(act ? C_SKY_WH : C_TEXT);
        tft.drawString(b, tx, y + 1);
        tx += w;
      } else if (cp) {
        if (tx + 17 > 152) break;
        cjk_drawGlyph(tx, y + 1, cp, act ? C_SKY_WH : C_TEXT, 1);
        tx += 17;
      } else { p = save + 1; }
    }
    // 类型徽标
    uint16_t kc = radioKindColor(radioKind[idx]);
    ui_chip(232, y + 2, radioKindTag(radioKind[idx]), kc, C_PANEL_DK);
  }
  radio_drawGroupTag();
}

void drawRadioPage(bool forceRedraw) {
  static bool layoutDrawn = false;
  static int pState = -1, pIdx = -1, pVol = -1, pKbps = -1, pPage = -1;
  // v1.7.31 资源/UI 优化：原 pInfo 只记录一个来源，却同时与 radioTitle、radioHlsInfo
  // 比较，条件恒真 → STREAM 面板每 120ms 全量重绘（SPI + String 临时对象）。
  // 改为定长 char 快照 + strcmp；BUF / B/s / 音量拆成独立小区域按需刷新。
  static char pTitle[72] = {0}, pHls[40] = {0};
  static int pStreamState = -1, pBuf = -1, pVolBar = -1;
  static unsigned long pBps = 0;

  if (forceRedraw) {
    layoutDrawn = false;
    pState = -1; pIdx = -1; pVol = -1; pKbps = -1; pPage = -1;
    pTitle[0] = 0; pHls[0] = 0;
    pStreamState = -1; pBuf = -1; pVolBar = -1; pBps = 0;
  }

  if (!layoutDrawn) {
    layoutDrawn = true;
    ui_bg(C_AQUA);
    ui_hdr("网络收音机", C_AQUA);
    ui_backChip();
    tft.setTextDatum(TR_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("NET RADIO", 314, 3);

    ui_frame(4, 30, 190, 64, "NOW", C_AQUA);
    ui_frame(200, 30, 116, 64, "STREAM", C_SKY);
    ui_frame(4, 98, 312, 66, nullptr, C_SKY_MD);
    // 列表头：标题 + 翻页键
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(ui_mix(C_SKY_MD, 0xFFFF, 120));
    tft.drawString("STATIONS", 10, 101);
    char cb[16]; sprintf(cb, "%d/%d", radioIndex + 1, radioCount);
    tft.setTextColor(C_SUB);
    tft.drawString(cb, 70, 101);
    // 当前页所属分组名（中央台 / 云南台 / 省台 / 地方台 / 网络台）
    radio_drawGroupTag();
    ui_btn3d(rl_upX, rl_btnY, rl_btnW, rl_btnH, 3, C_SKY_DK, "^", 1, false);
    ui_btn3d(rl_dnX, rl_btnY, rl_btnW, rl_btnH, 3, C_SKY_DK, "v", 1, false);

    ui_btn3d(4, 172, 56, 36, 6, C_SKY_DK, "<<", 2, false);
    ui_btn3d(64, 172, 120, 36, 8, C_AQUA, nullptr, 2, false);
    ui_btn3d(188, 172, 56, 36, 6, C_SKY_DK, ">>", 2, false);
    ui_btn3d(248, 172, 34, 36, 6, C_SKY, "-", 2, false);
    ui_btn3d(286, 172, 30, 36, 6, C_SKY, "+", 2, false);

    ui_footer(4, "tap = clock");
    radio_drawList();
  }

  int page = radioIndex / RL_ROWS;
  if (radioState != pState || radioIndex != pIdx || radioVolume != pVol || page != pPage) {
    pState = radioState; pIdx = radioIndex; pVol = radioVolume; pPage = page;

    tft.fillRect(8, 42, 182, 48, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(2);
    tft.setTextColor(C_TEXT);
    String nm = radioStations[radioIndex].name;
    tft.drawString(nm, 13, 42);

    bool playing = (radioState == RADIO_PLAYING || radioState == RADIO_PCM_LINK);
    bool linked = (radioState == RADIO_HLS);
    bool err = (radioState == RADIO_ERROR);
    uint16_t sc = err ? C_RED : (playing ? C_AQUA : (linked || radioState == RADIO_NODEC ? C_SKY_LT : C_SUB));
    ui_chip(13, 62, radioStateText(), sc,
            err ? ui_mix(C_PANEL, C_RED, 60) : (playing ? ui_mix(C_PANEL, C_AQUA, 60) : C_PANEL_DK));
    ui_chip(150, 62, radioKindTag(radioKind[radioIndex]), radioKindColor(radioKind[radioIndex]), C_PANEL_DK);

    bool on = (radioState == RADIO_PLAYING || radioState == RADIO_PCM_LINK || radioState == RADIO_NODEC || radioState == RADIO_HLS);
    ui_btn3d(64, 172, 120, 36, 8, on ? C_RED : C_AQUA, on ? "STOP" : "PLAY", 2, false, 0xFFFF);
    radio_drawList();
  }

  // --- 曲名 / 码率：仅在文本或码率真正变化时刷新 ---
  // 注意：pState 已被上方 NOW 区域占用，这里必须用独立快照，否则状态比较失效。
  bool titleChanged = strcmp(pTitle, radioTitle.c_str()) != 0;
  bool hlsChanged   = strcmp(pHls, radioHlsInfo.c_str()) != 0;
  if (pStreamState != radioState || pKbps != radioKbps || titleChanged || hlsChanged) {
    pStreamState = radioState; pKbps = radioKbps;
    strncpy(pTitle, radioTitle.c_str(), sizeof(pTitle) - 1); pTitle[sizeof(pTitle) - 1] = 0;
    strncpy(pHls, radioHlsInfo.c_str(), sizeof(pHls) - 1);   pHls[sizeof(pHls) - 1] = 0;

    tft.fillRect(13, 78, 178, 12, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(radioState == RADIO_ERROR ? C_RED : C_SUB);
    String t;
    if (radioState == RADIO_HLS)         t = radioHlsInfo;
    else if (radioState == RADIO_NODEC)  t = "ffmpeg -> tcp/" + String(RADIO_PCM_PORT);
    else if (radioHlsInfo.length() && radioTitle.length() == 0) t = radioHlsInfo;  // 播放中无曲名→编码信息
    else if (radioTitle.length())        t = radioTitle;
    else                                 t = "VOL " + String(radioVolume) + "%";
    if (t.length() > 28) t = t.substring(0, 27) + "~";
    tft.drawString(t, 13, 79);

    tft.fillRect(204, 42, 108, 18, C_PANEL);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("KBPS", 208, 44);
    tft.setTextFont(2);
    tft.setTextColor(C_SKY_LT);
    char b[12]; sprintf(b, "%d", radioKbps);
    tft.drawString(b, 250, 42);
  }

  // --- BUF 条：仅缓冲百分比变化时刷新 ---
  if (pBuf != radioBufPct) {
    pBuf = radioBufPct;
    tft.fillRect(204, 61, 108, 14, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("BUF", 208, 62);
    ui_bar(230, 64, 80, 7, radioBufPct, C_SKY);
  }

  // --- 实时码率：仅 B/s 变化时刷新 ---
  if (pBps != radioBps) {
    pBps = radioBps;
    tft.fillRect(208, 76, 64, 14, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    char c[24]; sprintf(c, "%u B/s", (unsigned)radioBps);
    tft.drawString(c, 208, 79);
  }

  // --- 音量条：仅音量变化时刷新 ---
  if (pVolBar != radioVolume) {
    pVolBar = radioVolume;
    tft.fillRect(278, 76, 34, 14, C_PANEL);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("V", 280, 79);
    ui_bar(290, 80, 20, 6, radioVolume, C_AQUA);
  }
}
