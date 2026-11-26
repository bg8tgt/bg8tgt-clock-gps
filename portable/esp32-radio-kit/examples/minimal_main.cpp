// ============================================================================
// minimal_main.cpp — 最小可跑骨架（无屏幕，纯串口控制）
// ----------------------------------------------------------------------------
// 目标：30 分钟内让一块新板子出声，用来先验证「网络 → 解码 → 音频输出」整条链。
// 出问题时不涉及 UI/触摸，一眼能判断是硬件、网络还是解码。
//
// 用法：
//   1) 改下面 SSID / PASS
//   2) 按你的板子改 radio_manager.h 里的 audioDacPin / audioAmpPin
//      · ESP32-WROOM-32E: DAC = GPIO26, 功放使能 = GPIO4
//      · ESP32-S3:        DAC = GPIO17 或 GPIO18（★ 没有 25/26）
//   3) 编译烧录，串口 115200
//
// 串口命令：
//   t0 / t12      播放第 N 台
//   t+ / t-       下一个 / 上一个
//   p             播放 / 暂停
//   v+ / v-       音量 ±5
//   st            打印状态（kbps / used / underrun）
//   i             列出电台表
//
// 判定标准：
//   kbps=0 且 used=0            → 网络层没通（DNS / 状态码 / socket）
//   kbps>0 但 used=0            → 解码器没工作（begin 失败 / 格式不支持）
//   used>0 但没声音             → 音频输出层（功放使能 / DAC 引脚 / 采样率）
//   underrun 持续涨             → 输出环太小，或 worker 被抢占
// ============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <lwip/sockets.h>
#include "lwip/dns.h"

#include "radio_manager.h"          // 内部会 include radio_decoder.h

// ---------------------------------------------------------------------------
// 在这里填你自己的 WiFi
// ---------------------------------------------------------------------------
static const char* WIFI_SSID = "YOUR_SSID";
static const char* WIFI_PASS = "YOUR_PASSWORD";

// 开机默认播放的台号（0 = 表里第一个，默认是「中国之声」）
static const int  BOOT_STATION = 0;

// ============================================================================
// 状态打印（这三个数字是排障的全部依据）
// ============================================================================
static void printStatus() {
  Serial.printf("[CHK] state=%s idx=%d/%d\n",
                radioStateText(), radioIndex + 1, radioCount);
  Serial.printf("[CHK] kbps=%d used=%d/%d underrun=%u vol=%d\n",
                radioKbps, (int)dacRingUsed(), (int)DAC_RING,
                (unsigned)audioUnderruns, radioVolume);
  Serial.printf("[CHK] heap=%u largest=%u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

static void listStations() {
  Serial.printf("---- %d stations ----\n", radioCount);
  for (int i = 0; i < radioCount; i++) {
    Serial.printf("%3d  %s  %s\n", i, radioStations[i].name.c_str(),
                  radioStations[i].url.c_str());
  }
}

// ============================================================================
// 串口命令（不用按屏幕也能全流程测试，便于脚本化）
// ============================================================================
static void handleSerial() {
  static char line[64];
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\n') {
      if (!n) continue;
      line[n] = 0;
      n = 0;
      String cmd(line);
      cmd.trim();

      if (cmd == "st") {
        printStatus();
      } else if (cmd == "i") {
        listStations();
      } else if (cmd == "p") {
        radioToggle();
      } else if (cmd == "t+") {
        radioNext();
        Serial.printf("[CMD] -> %s\n", radioStations[radioIndex].name.c_str());
      } else if (cmd == "t-") {
        radioPrev();
        Serial.printf("[CMD] -> %s\n", radioStations[radioIndex].name.c_str());
      } else if (cmd == "v+") {
        radioVolumeStep(+5);
      } else if (cmd == "v-") {
        radioVolumeStep(-5);
      } else if (cmd.startsWith("t") && cmd.length() > 1) {
        int idx = cmd.substring(1).toInt();
        if (radioTune(idx)) Serial.printf("[CMD] tune %d ok\n", idx);
        else                Serial.printf("[CMD] tune %d FAILED\n", idx);
      } else {
        Serial.printf("[CMD] unknown [%s]\n", cmd.c_str());
      }
    } else if (n < sizeof(line) - 1) {
      line[n++] = c;
    }
  }
}

// ============================================================================
// setup：只做初始化 + 建任务，绝不写死循环
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("[BOOT] esp32-radio minimal");

  // ---- WiFi ----
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);              // ★ 关键：省电模式会让延迟飙到 300ms+，直接导致卡顿
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  Serial.print("[NET] connecting");
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(300);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[NET] WiFi FAILED — 检查 SSID/密码，20s 后重启");
    delay(20000);
    ESP.restart();
  }
  WiFi.setSleep(false);              // 连接后再设一次（部分核心会重置）
  Serial.printf("[NET] ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());

  // ---- 收音机 ----
  radioLoad();                       // 读 NVS 或载入默认 130 台表
  radioWarmupDns();                  // 预热 DNS，减少首次连接失败率
  radioWorkerStart();                // 分配环 + 预热解码器 + 建 worker 任务（立即返回）
  Serial.printf("[RADIO] %d stations, boot tune %d\n", radioCount, BOOT_STATION);

  radioTune(BOOT_STATION);
}

// ============================================================================
// loop：单次迭代必须 < 30ms，禁止 delay(1000) / while(1)
// ============================================================================
static unsigned long lastChk = 0;

void loop() {
  handleSerial();
  radioLoop();                       // 码率统计 / ERROR 自愈 / 状态推进

  if (millis() - lastChk >= 5000) {  // 每 5 秒一次状态（降频，避免刷屏影响串口）
    lastChk = millis();
    printStatus();
  }

  delay(5);
}
