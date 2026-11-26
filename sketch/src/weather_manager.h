#pragma once
// ============================================================================
// weather_manager.h — 高德天气（实时 + 4 日预报）+ 天气页 TECH HUD 版
//   数据层沿用原工程（API 与解析）；绘制层重写：
//     · 矢量天气图标（原 24x24 位图实为 48 字节 = 24x16，drawBitmap 传 24x24
//       会越界读取 PROGMEM → 已删除位图，改矢量绘制）
//     · 中文天气文案用 cjk_font.h 点阵，终于能显示"晴/多云/小雨"
//     · 版式：实况面板 + 指标面板 + 4 日预报卡片
// ============================================================================
#include <WiFi.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include "ui_widgets.h"

extern TFT_eSPI tft;

// ★ 高德天气 Key 不入库：优先从本地 weather_secrets.h 读取（已 .gitignore，模板见 weather_secrets.example.h），
//   未提供时为空占位——天气请求会失败，但不影响其他功能。
#if __has_include("weather_secrets.h")
#include "weather_secrets.h"
#endif
#ifndef WEATHER_API_KEY
#define WEATHER_API_KEY ""
#endif
#define WEATHER_CITY "532625"
#define WEATHER_UPDATE_INTERVAL 1800000  // 30 分钟

struct WeatherData {
  char province[16];
  char city[16];
  char weather[16];
  char temperature[8];
  char winddirection[8];
  char windpower[4];
  char humidity[8];
  char reporttime[24];
  bool valid;
};

struct ForecastDay {
  char date[12];
  char dayweather[16];
  char nightweather[16];
  char daytemp[8];
  char nighttemp[8];
  char daywind[8];
  char daypower[4];
};

struct FullWeather {
  WeatherData current;
  ForecastDay forecast[4];
  int forecastCount;
  bool valid;
};

static FullWeather _weather;
static unsigned long _lastWeatherFetch = 0;
static bool _weatherFetching = false;

// ---------------- JSON 提取 ----------------
static String jsonField(const String& json, const char* key, int fromIdx = 0) {
  String search = "\"";
  search += key;
  search += "\":\"";
  int idx = json.indexOf(search, fromIdx);
  if (idx < 0) return "";
  idx += search.length();
  int end = json.indexOf("\"", idx);
  if (end < 0) return "";
  return json.substring(idx, end);
}

static String jsonFieldRaw(const String& json, const char* key, int fromIdx = 0) {
  String search = "\"";
  search += key;
  search += "\":";
  int idx = json.indexOf(search, fromIdx);
  if (idx < 0) return "";
  idx += search.length();
  while (idx < (int)json.length() && (json[idx] == ' ' || json[idx] == '\n' || json[idx] == '\r')) idx++;
  if (idx < (int)json.length() && json[idx] == '"') {
    idx++;
    int end = json.indexOf("\"", idx);
    if (end < 0) return "";
    return json.substring(idx, end);
  }
  int end = idx;
  while (end < (int)json.length() && json[end] != ',' && json[end] != '}' && json[end] != ']') end++;
  return json.substring(idx, end);
}

// ---------------- 抓取 ----------------
void weatherFetch() {
  if (!WiFi.isConnected()) return;
  if (_weatherFetching) return;
  _weatherFetching = true;

  HTTPClient http;
  String url = "https://restapi.amap.com/v3/weather/weatherInfo?city="
               + String(WEATHER_CITY) + "&key=" + String(WEATHER_API_KEY) + "&extensions=all&output=JSON";

  Serial.println("[天气] fetch...");
  http.setTimeout(6000);
  http.begin(url);
  int code = http.GET();

  if (code == 200) {
    String resp = http.getString();
    String status = jsonField(resp, "status");
    if (status == "1") {
      int castsIdx = resp.indexOf("\"casts\":[");
      if (castsIdx > 0) {
        String fcCity = jsonField(resp, "city");
        String fcProvince = jsonField(resp, "province");
        String fcReport = jsonField(resp, "reporttime");
        strncpy(_weather.current.city, fcCity.c_str(), 15); _weather.current.city[15] = 0;
        strncpy(_weather.current.province, fcProvince.c_str(), 15); _weather.current.province[15] = 0;
        strncpy(_weather.current.reporttime, fcReport.c_str(), 23); _weather.current.reporttime[23] = 0;

        int searchFrom = castsIdx + 9;
        _weather.forecastCount = 0;
        for (int i = 0; i < 4 && searchFrom > 0; i++) {
          int objStart = resp.indexOf("{", searchFrom);
          if (objStart < 0) break;
          int objEnd = resp.indexOf("}", objStart);
          if (objEnd < 0) break;
          String obj = resp.substring(objStart, objEnd + 1);

          String date = jsonFieldRaw(obj, "date");
          String dayw = jsonFieldRaw(obj, "dayweather");
          String nightw = jsonFieldRaw(obj, "nightweather");
          String dayt = jsonFieldRaw(obj, "daytemp");
          String nightt = jsonFieldRaw(obj, "nighttemp");
          String daywind = jsonFieldRaw(obj, "daywind");
          String daypower = jsonFieldRaw(obj, "daypower");

          strncpy(_weather.forecast[i].date, date.c_str(), 11); _weather.forecast[i].date[11] = 0;
          strncpy(_weather.forecast[i].dayweather, dayw.c_str(), 15); _weather.forecast[i].dayweather[15] = 0;
          strncpy(_weather.forecast[i].nightweather, nightw.c_str(), 15); _weather.forecast[i].nightweather[15] = 0;
          strncpy(_weather.forecast[i].daytemp, dayt.c_str(), 7); _weather.forecast[i].daytemp[7] = 0;
          strncpy(_weather.forecast[i].nighttemp, nightt.c_str(), 7); _weather.forecast[i].nighttemp[7] = 0;
          strncpy(_weather.forecast[i].daywind, daywind.c_str(), 7); _weather.forecast[i].daywind[7] = 0;
          strncpy(_weather.forecast[i].daypower, daypower.c_str(), 3); _weather.forecast[i].daypower[3] = 0;

          if (i == 0) {
            strncpy(_weather.current.weather, dayw.c_str(), 15); _weather.current.weather[15] = 0;
            strncpy(_weather.current.temperature, dayt.c_str(), 7); _weather.current.temperature[7] = 0;
            strncpy(_weather.current.winddirection, daywind.c_str(), 7); _weather.current.winddirection[7] = 0;
            strncpy(_weather.current.windpower, daypower.c_str(), 3); _weather.current.windpower[3] = 0;
            strncpy(_weather.current.humidity, "-", 7);
            _weather.current.valid = true;
          }
          _weather.forecastCount++;
          searchFrom = objEnd + 1;
        }
        _weather.valid = true;
        Serial.printf("[天气] OK %s %s\n", _weather.current.weather, _weather.current.temperature);
      }

      // 实时接口补湿度
      String url2 = "https://restapi.amap.com/v3/weather/weatherInfo?city="
                    + String(WEATHER_CITY) + "&key=" + String(WEATHER_API_KEY) + "&extensions=base&output=JSON";
      http.begin(url2);
      int code2 = http.GET();
      if (code2 == 200) {
        String resp2 = http.getString();
        String hum = jsonField(resp2, "humidity");
        String temp = jsonField(resp2, "temperature");
        if (hum.length() > 0) { strncpy(_weather.current.humidity, hum.c_str(), 7); _weather.current.humidity[7] = 0; }
        if (temp.length() > 0 && !_weather.current.valid) {
          strncpy(_weather.current.temperature, temp.c_str(), 7); _weather.current.temperature[7] = 0;
          strncpy(_weather.current.weather, jsonField(resp2, "weather").c_str(), 15); _weather.current.weather[15] = 0;
          strncpy(_weather.current.winddirection, jsonField(resp2, "winddirection").c_str(), 7); _weather.current.winddirection[7] = 0;
          strncpy(_weather.current.windpower, jsonField(resp2, "windpower").c_str(), 3); _weather.current.windpower[3] = 0;
          _weather.current.valid = true;
          _weather.valid = true;
        }
      }
    } else {
      Serial.printf("[天气] status=%s\n", status.c_str());
    }
  } else {
    Serial.printf("[天气] HTTP %d\n", code);
  }

  http.end();
  _lastWeatherFetch = millis();
  _weatherFetching = false;
}

bool weatherNeedsUpdate() {
  if (!_weather.valid) return true;
  if (millis() - _lastWeatherFetch > WEATHER_UPDATE_INTERVAL) return true;
  return false;
}

// ---------------- 视图 ----------------
// 0=sun 1=cloud 2=rain
static int weatherKind(const char* w) {
  if (strstr(w, "晴")) return 0;
  if (strstr(w, "云") || strstr(w, "阴")) return 1;
  if (strstr(w, "雨") || strstr(w, "雪") || strstr(w, "雷")) return 2;
  return 0;
}

// 天气图标配色：不用暖色，改用「亮度」表达天气强度（晴最亮 → 多云次之 → 雨最暗）
static uint16_t weatherColor(int kind) {
  if (kind == 0) return C_SKY_WH;
  if (kind == 1) return C_SKY_LT;
  return C_SKY_MD;
}

static void weather_drawIcon(int kind, int cx, int cy, int r, uint16_t c) {
  if (kind == 0) {
    tft.fillCircle(cx, cy, r - 2, c);
    for (int i = 0; i < 8; i++) {
      float a = i * 0.7854f;
      int x1 = cx + (int)((r + 1) * cos(a));
      int y1 = cy + (int)((r + 1) * sin(a));
      int x2 = cx + (int)((r + 4) * cos(a));
      int y2 = cy + (int)((r + 4) * sin(a));
      tft.drawLine(x1, y1, x2, y2, c);
    }
  } else if (kind == 1) {
    tft.fillCircle(cx - r / 2, cy + 1, r / 2 + 1, c);
    tft.fillCircle(cx + r / 3, cy - 1, r / 2 + 2, c);
    tft.fillRect(cx - r / 2, cy + 1, r + r / 3, r / 2 + 1, c);
  } else {
    tft.fillCircle(cx - r / 2, cy - 2, r / 2 + 1, c);
    tft.fillCircle(cx + r / 3, cy - 4, r / 2 + 2, c);
    tft.fillRect(cx - r / 2, cy - 2, r + r / 3, r / 2, c);
    for (int i = 0; i < 3; i++) {
      int x = cx - r / 2 + i * (r / 2);
      tft.drawLine(x, cy + r / 2 + 1, x - 2, cy + r / 2 + 5, c);
    }
  }
}

// 中文文案：逐字点阵，未收录字符跳过
static void weather_cjk(int x, int y, const char* s, uint16_t color) {
  int cx = x;
  const char* p = s;
  while (*p && cx < 300) {
    const char* save = p;
    uint16_t cp = cjk_next(p);
    if (cp < 0x80) { cx += 6; continue; }
    if (!cp) { p = save + 1; continue; }
    cjk_drawGlyph(cx, y, cp, color, 1);
    cx += 17;
  }
}

void drawWeatherPage(bool forceRedraw) {
  static bool prevValid = false;
  static int prevTemp = -999;
  static unsigned long lastMs = 0;

  if (forceRedraw || prevValid != _weather.valid) {
    prevValid = _weather.valid;
    if (millis() - lastMs < 300 && !forceRedraw) return;
    lastMs = millis();

    ui_bg(C_SKY);
    ui_hdr("天气", C_SKY);
    ui_backChip();
    tft.setTextDatum(TR_DATUM);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString("AMAP", 314, 3);

    if (!_weather.valid || !_weather.current.valid) {
      ui_frame(4, 30, 312, 170, "LIVE", C_SKY);
      tft.setTextDatum(TC_DATUM);
      tft.setTextFont(4);
      tft.setTextColor(C_TEXT);
      tft.drawString("PULLING...", 160, 100);
      tft.setTextFont(2);
      tft.setTextColor(C_SUB);
      tft.drawString(WiFi.isConnected() ? "contacting api" : "no wifi", 160, 140);
      ui_footer(1, "tap = clock");
      return;
    }

    // 实况面板
    ui_frame(4, 30, 190, 84, "NOW", C_SKY_LT);
    weather_drawIcon(weatherKind(_weather.current.weather), 42, 66, 18,
                     weatherColor(weatherKind(_weather.current.weather)));

    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(4);
    tft.setTextColor(C_SKY_WH);
    char tb[12];
    snprintf(tb, sizeof(tb), "%s", _weather.current.temperature);
    tft.drawString(tb, 78, 46);
    tft.setTextFont(2);
    tft.setTextColor(C_SUB);
    tft.drawString("C", 78 + tft.textWidth(tb) * 1, 74);

    weather_cjk(150, 50, _weather.current.weather, C_SKY_LT);

    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    tft.drawString(_weather.current.city, 12, 96);

    // 指标面板
    ui_frame(200, 30, 116, 84, "METRIC", C_SKY_DK);
    tft.setTextFont(1);
    tft.setTextColor(C_SUB);
    cjk_drawGlyph(208, 46, 0x6E7F, C_SUB, 1);      // 湿
    cjk_drawGlyph(225, 46, 0x5EA6, C_SUB, 1);      // 度
    tft.setTextColor(C_SKY_LT);
    String hum = String(_weather.current.humidity) + "%";
    tft.drawString(hum, 250, 49);

    tft.setTextColor(C_SUB);
    cjk_drawGlyph(208, 68, 0x98CE, C_SUB, 1);      // 风
    tft.setTextColor(C_TEXT);
    String wind = String(_weather.current.winddirection) + String(_weather.current.windpower) + "J";
    tft.drawString(wind, 226, 71);

    tft.setTextColor(C_SUB);
    tft.drawString("UPD", 208, 92);
    String rt = String(_weather.current.reporttime);
    int sp = rt.indexOf(' ');
    if (sp > 0) rt = rt.substring(sp + 1);
    tft.setTextColor(C_SUB);
    tft.drawString(rt, 232, 92);

    // 预报面板
    ui_frame(4, 120, 312, 88, "FORECAST", C_SKY_MD);
    int n = _weather.forecastCount;
    if (n <= 0) n = 1;
    int cardW = (300 - (n - 1) * 4) / n;
    if (cardW > 74) cardW = 74;
    int startX = 10 + (300 - (n * cardW + (n - 1) * 4)) / 2;
    for (int i = 0; i < n && i < 4; i++) {
      int cx = startX + i * (cardW + 4);
      bool today = (i == 0);
      // 今日卡片：蓝调渐变底 + 近白描边；其余卡片：弱一档
      if (today) ui_gradRect(cx, 136, cardW, 64, 4, ui_mix(C_PANEL_T, C_SKY, 45), ui_mix(C_PANEL_B, C_SKY, 15));
      else       ui_gradRect(cx, 136, cardW, 64, 4, C_PANEL_T, C_PANEL_B);
      ui_gradRoundRect(cx, 136, cardW, 64, 4, today ? C_SKY_WH : C_SKY_DK);

      tft.setTextDatum(TC_DATUM);
      tft.setTextFont(1);
      tft.setTextColor(today ? C_SKY_WH : C_SUB);
      String dt = String(_weather.forecast[i].date);
      int dash = dt.lastIndexOf('-');
      if (dash > 0) dt = dt.substring(dash + 1);
      tft.drawString(today ? "TODAY" : dt, cx + cardW / 2, 140);

      weather_drawIcon(weatherKind(_weather.forecast[i].dayweather),
                       cx + cardW / 2, 158, 10,
                       weatherColor(weatherKind(_weather.forecast[i].dayweather)));

      tft.setTextFont(2);
      tft.setTextColor(C_SKY_WH);
      tft.drawString(String(_weather.forecast[i].daytemp) + "C", cx + cardW / 2, 170);
      tft.setTextColor(C_SKY_DK);
      tft.drawString(String(_weather.forecast[i].nighttemp) + "C", cx + cardW / 2, 186);
    }
    ui_footer(1, "tap = clock");
  }
  prevTemp = 0;
}
