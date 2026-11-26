#pragma once
// ============================================================================
// web_radio.h — 通用 ESP32 网络收音机（HTTP 拉流 + MP3/AAC 解码 + I2S 出声）
// ----------------------------------------------------------------------------
// 适用：ESP32 / ESP32-S2 / ESP32-S3 / ESP32-C3 / ESP32-C6，有无 PSRAM 均可。
//       平台差异全部收敛到 radio_config.h（核数/PSRAM/采样率/缓冲/引脚）。
//       输出设备通过 radio_sink.h 的 RadioSink 接口注入，不绑定任何 codec。
// 已在 ESP32-S3 + ES8311 上完成 16 轮实机调优；移植到其他 ESP32 时，
//       卡顿相关参数已按「无 PSRAM / 单核」重新计算，见 docs/01-stutter-playbook.md。
// 链路：HTTP(S) 拉流（兼容 ICY 状态行 / chunked / 重定向）→ 环形缓冲预缓冲 →
//       esp_audio_simple_dec（MP3/AAC）解码 → 立体声并声道 + 线性插值重采样到
//       16k 单声道 → ES8311 输出。
// 电台：内置直连 MP3 源 + radio-browser.info（countrycode=CN）动态补充。
// 互斥：语音引擎说话/聆听时 SetVoiceBusy(true)，收音机自动静音让出 ES8311。
// 控制：网页 /radio、板载 A/B 键、LCD 收音机页、语音 MCP 工具共用本模块 API。
// ============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_err.h>

#include "radio_config.h"
#include "radio_sink.h"

// ★ esp_audio_codec 的包含路径在不同工程里不一样（ai_vox 组件树 / managed_components /
//   components）。这里用 __has_include 自适应，避免移植时手工改 include。
#if __has_include("components/espressif/esp_audio_codec/esp_audio_simple_dec.h")
#include "components/espressif/esp_audio_codec/esp_audio_simple_dec.h"
#include "components/espressif/esp_audio_codec/esp_mp3_dec.h"
#include "components/espressif/esp_audio_codec/esp_aac_dec.h"
#elif __has_include("esp_audio_codec/esp_audio_simple_dec.h")
#include "esp_audio_codec/esp_audio_simple_dec.h"
#include "esp_audio_codec/esp_mp3_dec.h"
#include "esp_audio_codec/esp_aac_dec.h"
#elif __has_include("esp_audio_simple_dec.h")
#include "esp_audio_simple_dec.h"
#include "esp_mp3_dec.h"
#include "esp_aac_dec.h"
#else
#error "找不到 esp_audio_simple_dec.h：请把 esp_audio_codec 组件加入 include 路径"
#endif

namespace web_radio {

// ---------------- 状态与数据结构 ----------------
enum class State : uint8_t {
  kIdle = 0,
  kScanning,     // 正在探测电台可用性
  kBuffering,    // 正在连接/预缓冲
  kPlaying,      // 正在播放
  kError,
};

struct Station {
  String name;
  String url;
  bool ok = false;      // 探测结果（是否可直连出声）
  int probes = 0;       // 探测次数
};

struct UiData {
  State state = State::kIdle;
  int index = -1;         // 当前选台索引
  int count = 0;          // 可用电台数
  int volume = 70;        // 软件音量 0~100
  int kbps = 0;           // 实时码率
  String title;           // ICY StreamTitle
  String station_name;    // 当前电台名
  bool voice_busy = false;
};

// 内置电台表：130 个「直连 HTTP MP3 流」，2026-11-22 逐个实测 200 / audio/mpeg。
// ★ 全量节目单：从公开蜻蜓直播映射表取 251 个频道 ID，逐个实测 lhttp 直连，
//   确认 123 个可用；再补回 6 个旧内置实测源 + 1 个 Radio Paradise。
// ★ 为什么不用官方 m3u8：ngcdn/sk.cri.cn 等返回的是 10 秒 .ts 的 HLS 分片列表，
//   本固件的 esp_audio_simple_dec 只吃连续 MP3/AAC 字节流，没有 HLS 客户端和 TS 解复用；
//   HTTPS 源在本板因内部 SRAM 连续块不足无法建立 TLS（OTA/WS 已因此改明文）。
//   央广/CRI 官方 m3u8 源一律不可用，改用蜻蜓 FM 的同名/同类频道直连 MP3 替代。
// 完整清单（含 ID、名称、直连地址）见导出的 qingting_stations.md / stations.csv。
static const char* kBuiltinUrls[] = {
    "http://lhttp.qingting.fm/live/267/64k.mp3",     // 267 上海经典947
    "http://lhttp.qingting.fm/live/270/64k.mp3",     // 270 上海新闻广播
    "http://lhttp.qingting.fm/live/274/64k.mp3",     // 274 上海动感101
    "http://lhttp.qingting.fm/live/275/64k.mp3",     // 275 东广新闻台 FM90.9
    "http://lhttp.qingting.fm/live/332/64k.mp3",     // 332 北京音乐广播 FM97.4
    "http://lhttp.qingting.fm/live/333/64k.mp3",     // 333 北京文艺广播 FM87.6
    "http://lhttp.qingting.fm/live/336/64k.mp3",     // 336 北京交通广播 FM103.9
    "http://lhttp.qingting.fm/live/339/64k.mp3",     // 339 北京新闻广播 FM100.6
    "http://lhttp.qingting.fm/live/468/64k.mp3",     // 468 广东南方生活广播 FM93.6
    "http://lhttp.qingting.fm/live/469/64k.mp3",     // 469 广东城市之声SunFM爱车 FM103.6
    "http://lhttp.qingting.fm/live/470/64k.mp3",     // 470 广东优悦广播(南粤) FM105.7
    "http://lhttp.qingting.fm/live/471/64k.mp3",     // 471 广东文体广播 FM107.7
    "http://lhttp.qingting.fm/live/647/64k.mp3",     // 647 重庆音乐广播 FM88.1
    "http://lhttp.qingting.fm/live/1099/64k.mp3",    // 1099 沉阳都市广播 FM92.1
    "http://lhttp.qingting.fm/live/1101/64k.mp3",    // 1101 沉阳音乐广播 路上好朋友 FM98.6
    "http://lhttp.qingting.fm/live/1115/64k.mp3",    // 1115 四川民族广播 AM954
    "http://lhttp.qingting.fm/live/1140/64k.mp3",    // 1140 寧波交通广播 FM93.9
    "http://lhttp.qingting.fm/live/1158/64k.mp3",    // 1158 温州绿色之声 FM93.8
    "http://lhttp.qingting.fm/live/1185/64k.mp3",    // 1185 太原音乐广播 FM102.6
    "http://lhttp.qingting.fm/live/1211/64k.mp3",    // 1211 郑州汽车广播 FM91.2
    "http://lhttp.qingting.fm/live/1220/64k.mp3",    // 1220 郑州新闻广播 FM98.6
    "http://lhttp.qingting.fm/live/1221/64k.mp3",    // 1221 郑州车道931
    "http://lhttp.qingting.fm/live/1222/64k.mp3",    // 1222 郑州私家车 FM91.8
    "http://lhttp.qingting.fm/live/1223/64k.mp3",    // 1223 郑州经典广播 FM107.9
    "http://lhttp.qingting.fm/live/1254/64k.mp3",    // 1254 广东新闻频道 FM91.4
    "http://lhttp.qingting.fm/live/1259/64k.mp3",    // 1259 广东珠江经济台 FM97.4
    "http://lhttp.qingting.fm/live/1260/64k.mp3",    // 1260 广东音乐之声 FM99.3
    "http://lhttp.qingting.fm/live/1262/64k.mp3",    // 1262 广东羊城交通广播 FM105.2
    "http://lhttp.qingting.fm/live/1263/64k.mp3",    // 1263 广州花都广播 FM100.5
    "http://lhttp.qingting.fm/live/1271/64k.mp3",    // 1271 深圳飞扬音乐971
    "http://lhttp.qingting.fm/live/1272/64k.mp3",    // 1272 深圳快乐1062(交通广播)
    "http://lhttp.qingting.fm/live/1273/64k.mp3",    // 1273 深圳私家车广播 FM94.2
    "http://lhttp.qingting.fm/live/1274/64k.mp3",    // 1274 珠海电台先锋951
    "http://lhttp.qingting.fm/live/1275/64k.mp3",    // 1275 珠海电台交通音乐875
    "http://lhttp.qingting.fm/live/1286/64k.mp3",    // 1286 鹤山电台104.7
    "http://lhttp.qingting.fm/live/1291/64k.mp3",    // 1291 楚天交通广播 FM92.7
    "http://lhttp.qingting.fm/live/1297/64k.mp3",    // 1297 武汉经典音乐广播
    "http://lhttp.qingting.fm/live/1307/64k.mp3",    // 1307 襄阳交通广播 FM89.0
    "http://lhttp.qingting.fm/live/1308/64k.mp3",    // 1308 襄阳交通广播 FM89.0
    "http://lhttp.qingting.fm/live/1498/64k.mp3",    // 1498 重庆新闻广播 FM96.8
    "http://lhttp.qingting.fm/live/1500/64k.mp3",    // 1500 重庆交通广播 FM95.5
    "http://lhttp.qingting.fm/live/1502/64k.mp3",    // 1502 重庆都市广播 FM93.8
    "http://lhttp.qingting.fm/live/1601/64k.mp3",    // 1601 陕西交通广播 FM91.6
    "http://lhttp.qingting.fm/live/1602/64k.mp3",    // 1602 陕西农村广播 AM900
    "http://lhttp.qingting.fm/live/1610/64k.mp3",    // 1610 西安新闻广播 FM95.0
    "http://lhttp.qingting.fm/live/1611/64k.mp3",    // 1611 西安交通广播 FM104.3
    "http://lhttp.qingting.fm/live/1612/64k.mp3",    // 1612 西安音乐广播 FM93.1
    "http://lhttp.qingting.fm/live/1644/64k.mp3",    // 1644 河北新闻广播 FM104.3
    "http://lhttp.qingting.fm/live/1645/64k.mp3",    // 1645 河北故事广播 FM107.9
    "http://lhttp.qingting.fm/live/1646/64k.mp3",    // 1646 河北交通广播 FM99.2
    "http://lhttp.qingting.fm/live/1649/64k.mp3",    // 1649 河北音乐广播 FM102.4
    "http://lhttp.qingting.fm/live/1650/64k.mp3",    // 1650 河北农民广播 AM558
    "http://lhttp.qingting.fm/live/1651/64k.mp3",    // 1651 河北旅游广播 AM603
    "http://lhttp.qingting.fm/live/1665/64k.mp3",    // 1665 山东音乐广播 FM99.1
    "http://lhttp.qingting.fm/live/1668/64k.mp3",    // 1668 济南经济广播 FM90.9
    "http://lhttp.qingting.fm/live/1670/64k.mp3",    // 1670 济南私家车广播 FM93.6
    "http://lhttp.qingting.fm/live/1671/64k.mp3",    // 1671 济南音乐广播88.7
    "http://lhttp.qingting.fm/live/1672/64k.mp3",    // 1672 济南故事广播 FM104.3
    "http://lhttp.qingting.fm/live/1673/64k.mp3",    // 1673 青岛新闻广播 FM107.6
    "http://lhttp.qingting.fm/live/1676/64k.mp3",    // 1676 青岛交通广播 FM89.7
    "http://lhttp.qingting.fm/live/1731/64k.mp3",    // 1731 福建新闻广播 FM103.6
    "http://lhttp.qingting.fm/live/1733/64k.mp3",    // 1733 福建交通广播 FM100.7
    "http://lhttp.qingting.fm/live/1736/64k.mp3",    // 1736 福建私家车广播 FM98.7
    "http://lhttp.qingting.fm/live/1753/64k.mp3",    // 1753 广西新闻910 FM91.0
    "http://lhttp.qingting.fm/live/1754/64k.mp3",    // 1754 广西女主播电台 FM97.0
    "http://lhttp.qingting.fm/live/1756/64k.mp3",    // 1756 广西私家车930 FM93.0
    "http://lhttp.qingting.fm/live/1757/64k.mp3",    // 1757 广西北部湾之声(广西对外广播) FM96.4
    "http://lhttp.qingting.fm/live/1840/64k.mp3",    // 1840 寧夏交通广播 FM98.4
    "http://lhttp.qingting.fm/live/1861/64k.mp3",    // 1861 海南新闻广播 FM88.6
    "http://lhttp.qingting.fm/live/1862/64k.mp3",    // 1862 海南国际旅游之声 FM103.8
    "http://lhttp.qingting.fm/live/1902/64k.mp3",    // 1902 新疆新闻广播 FM96.1
    "http://lhttp.qingting.fm/live/1903/64k.mp3",    // 1903 新疆蒙古语广播
    "http://lhttp.qingting.fm/live/1909/64k.mp3",    // 1909 新疆私家车广播 FM92.9
    "http://lhttp.qingting.fm/live/1910/64k.mp3",    // 1910 新疆交通广播 FM94.9
    "http://lhttp.qingting.fm/live/1926/64k.mp3",    // 1926 云南新闻广播 FM105.8
    "http://lhttp.qingting.fm/live/1927/64k.mp3",    // 1927 云南经济广播 私家车 FM88.7
    "http://lhttp.qingting.fm/live/1928/64k.mp3",    // 1928 云南交通广播 FM91.8
    "http://lhttp.qingting.fm/live/1929/64k.mp3",    // 1929 云南音乐广播 FM97
    "http://lhttp.qingting.fm/live/1933/64k.mp3",    // 1933 云南民族广播 SW7210
    "http://lhttp.qingting.fm/live/1934/64k.mp3",    // 1934 昆明阳光广播
    "http://lhttp.qingting.fm/live/1936/64k.mp3",    // 1936 昆明汽车广播 FM95.4
    "http://lhttp.qingting.fm/live/1937/64k.mp3",    // 1937 昆明资讯频率
    "http://lhttp.qingting.fm/live/1951/64k.mp3",    // 1951 安徽小说评书
    "http://lhttp.qingting.fm/live/2777/64k.mp3",    // 2777 无锡新闻广播 FM93.7
    "http://lhttp.qingting.fm/live/2780/64k.mp3",    // 2780 无锡交通广播 FM106.9
    "http://lhttp.qingting.fm/live/2796/64k.mp3",    // 2796 常州交通广播 FM90
    "http://lhttp.qingting.fm/live/2810/64k.mp3",    // 2810 湖州综合广播 湖州之声 FM05
    "http://lhttp.qingting.fm/live/2811/64k.mp3",    // 2811 湖州交通文艺广播 FM98.5
    "http://lhttp.qingting.fm/live/2812/64k.mp3",    // 2812 湖州经济广播 FM103.5
    "http://lhttp.qingting.fm/live/4018/64k.mp3",    // 4018 太原私家车Radio FM104.4
    "http://lhttp.qingting.fm/live/4054/64k.mp3",    // 4054 江苏交通广播 FM101.1
    "http://lhttp.qingting.fm/live/4237/64k.mp3",    // 4237 长沙城市之声 FM101.7
    "http://lhttp.qingting.fm/live/4518/64k.mp3",    // 4518 浙江之声 FM88
    "http://lhttp.qingting.fm/live/4519/64k.mp3",    // 4519 浙江财富广播 FM95
    "http://lhttp.qingting.fm/live/4522/64k.mp3",    // 4522 浙江交通之声 FM93
    "http://lhttp.qingting.fm/live/4524/64k.mp3",    // 4524 浙江女主播电台 FM104.5
    "http://lhttp.qingting.fm/live/4594/64k.mp3",    // 4594 潮州交通音乐广播 FM91.4
    "http://lhttp.qingting.fm/live/4595/64k.mp3",    // 4595 潮州戏曲广播 FM103.1
    "http://lhttp.qingting.fm/live/4596/64k.mp3",    // 4596 潮州新闻综合广播 FM94.0
    "http://lhttp.qingting.fm/live/4804/64k.mp3",    // 4804 怀集音乐之声
    "http://lhttp.qingting.fm/live/4847/64k.mp3",    // 4847 广东股市广播 FM95.3
    "http://lhttp.qingting.fm/live/4848/64k.mp3",    // 4848 广州新闻电台 FM96.2
    "http://lhttp.qingting.fm/live/4865/64k.mp3",    // 4865 潍坊音乐优生活 FM90.8
    "http://lhttp.qingting.fm/live/4866/64k.mp3",    // 4866 浙江动听(音乐调频) FM96.8
    "http://lhttp.qingting.fm/live/4867/64k.mp3",    // 4867 河北生活广播 FM88.8
    "http://lhttp.qingting.fm/live/4868/64k.mp3",    // 4868 河北私家车广播 FM90.7
    "http://lhttp.qingting.fm/live/4873/64k.mp3",    // 4873 陕西音乐广播 FM98.8
    "http://lhttp.qingting.fm/live/4875/64k.mp3",    // 4875 广西音乐台 FM95.0
    "http://lhttp.qingting.fm/live/4877/64k.mp3",    // 4877 长沙新闻广播 FM105.0
    "http://lhttp.qingting.fm/live/4878/64k.mp3",    // 4878 海南音乐广播 FM94.5
    "http://lhttp.qingting.fm/live/4900/64k.mp3",    // 4900 太原交通广播 FM107
    "http://lhttp.qingting.fm/live/4906/64k.mp3",    // 4906 四川新闻综合广播 FM98.1
    "http://lhttp.qingting.fm/live/4911/64k.mp3",    // 4911 海南交通广播 FM100
    "http://lhttp.qingting.fm/live/4921/64k.mp3",    // 4921 郑州活力944
    "http://lhttp.qingting.fm/live/4937/64k.mp3",    // 4937 金鹰955电台
    "http://lhttp.qingting.fm/live/4944/64k.mp3",    // 4944 江苏新闻广播 FM93.7
    "http://lhttp.qingting.fm/live/4955/64k.mp3",    // 4955 广州交通电台 FM106.1
    "http://lhttp.qingting.fm/live/4956/64k.mp3",    // 4956 青岛故事广播 FM95.2
    "http://lhttp.qingting.fm/live/4973/64k.mp3",    // 4973 龙广交通广播 FM99.8
    "http://lhttp.qingting.fm/live/4974/64k.mp3",    // 4974 龙广新闻广播 FM94.6
    "http://lhttp.qingting.fm/live/4976/64k.mp3",    // 4976 龙广青苹果之声 FM104.6
    "http://lhttp.qingting.fm/live/5009/64k.mp3",    // 5009 青海交通音乐广播 FM97.2
    "http://lhttp.qingting.fm/live/5016/64k.mp3",    // 5016 惠州新闻综合广播 FM100
    "http://lhttp.qingting.fm/live/5045/64k.mp3",    // 5045 黔西南金州之声 FM107.9
    "http://lhttp.qingting.fm/live/5055/64k.mp3",    // 5055 江苏新闻综合广播 AM702
    "http://lhttp.qingting.fm/live/5057/64k.mp3",    // 5057 襄阳音乐广播
    "http://lhttp.qingting.fm/live/15318317/64k.mp3", // 15318317 中国之声
    "http://lhttp.qingting.fm/live/20500149/64k.mp3", // 20500149 两广之声音乐台
    "http://lhttp.qingting.fm/live/20500172/64k.mp3", // 20500172 国际新闻广播
    "http://stream.radioparadise.com/mp3-128",       // rp RadioPara
};
static const char* kBuiltinNames[] = {
    "上海经典947", "上海新闻广播", "上海动感101", "东广新闻台 FM90.9", "北京音乐广播 FM97.4",
    "北京文艺广播 FM87.6", "北京交通广播 FM103.9", "北京新闻广播 FM100.6", "广东南方生活广播 FM93.6", "广东城市之声SunFM爱车 FM103.6",
    "广东优悦广播(南粤) FM105.7", "广东文体广播 FM107.7", "重庆音乐广播 FM88.1", "沉阳都市广播 FM92.1", "沉阳音乐广播 路上好朋友 FM98.6",
    "四川民族广播 AM954", "寧波交通广播 FM93.9", "温州绿色之声 FM93.8", "太原音乐广播 FM102.6", "郑州汽车广播 FM91.2",
    "郑州新闻广播 FM98.6", "郑州车道931", "郑州私家车 FM91.8", "郑州经典广播 FM107.9", "广东新闻频道 FM91.4",
    "广东珠江经济台 FM97.4", "广东音乐之声 FM99.3", "广东羊城交通广播 FM105.2", "广州花都广播 FM100.5", "深圳飞扬音乐971",
    "深圳快乐1062(交通广播)", "深圳私家车广播 FM94.2", "珠海电台先锋951", "珠海电台交通音乐875", "鹤山电台104.7",
    "楚天交通广播 FM92.7", "武汉经典音乐广播", "襄阳交通广播 FM89.0", "襄阳交通广播 FM89.0", "重庆新闻广播 FM96.8",
    "重庆交通广播 FM95.5", "重庆都市广播 FM93.8", "陕西交通广播 FM91.6", "陕西农村广播 AM900", "西安新闻广播 FM95.0",
    "西安交通广播 FM104.3", "西安音乐广播 FM93.1", "河北新闻广播 FM104.3", "河北故事广播 FM107.9", "河北交通广播 FM99.2",
    "河北音乐广播 FM102.4", "河北农民广播 AM558", "河北旅游广播 AM603", "山东音乐广播 FM99.1", "济南经济广播 FM90.9",
    "济南私家车广播 FM93.6", "济南音乐广播88.7", "济南故事广播 FM104.3", "青岛新闻广播 FM107.6", "青岛交通广播 FM89.7",
    "福建新闻广播 FM103.6", "福建交通广播 FM100.7", "福建私家车广播 FM98.7", "广西新闻910 FM91.0", "广西女主播电台 FM97.0",
    "广西私家车930 FM93.0", "广西北部湾之声(广西对外广播) FM96.4", "寧夏交通广播 FM98.4", "海南新闻广播 FM88.6", "海南国际旅游之声 FM103.8",
    "新疆新闻广播 FM96.1", "新疆蒙古语广播", "新疆私家车广播 FM92.9", "新疆交通广播 FM94.9", "云南新闻广播 FM105.8",
    "云南经济广播 私家车 FM88.7", "云南交通广播 FM91.8", "云南音乐广播 FM97", "云南民族广播 SW7210", "昆明阳光广播",
    "昆明汽车广播 FM95.4", "昆明资讯频率", "安徽小说评书", "无锡新闻广播 FM93.7", "无锡交通广播 FM106.9",
    "常州交通广播 FM90", "湖州综合广播 湖州之声 FM05", "湖州交通文艺广播 FM98.5", "湖州经济广播 FM103.5", "太原私家车Radio FM104.4",
    "江苏交通广播 FM101.1", "长沙城市之声 FM101.7", "浙江之声 FM88", "浙江财富广播 FM95", "浙江交通之声 FM93",
    "浙江女主播电台 FM104.5", "潮州交通音乐广播 FM91.4", "潮州戏曲广播 FM103.1", "潮州新闻综合广播 FM94.0", "怀集音乐之声",
    "广东股市广播 FM95.3", "广州新闻电台 FM96.2", "潍坊音乐优生活 FM90.8", "浙江动听(音乐调频) FM96.8", "河北生活广播 FM88.8",
    "河北私家车广播 FM90.7", "陕西音乐广播 FM98.8", "广西音乐台 FM95.0", "长沙新闻广播 FM105.0", "海南音乐广播 FM94.5",
    "太原交通广播 FM107", "四川新闻综合广播 FM98.1", "海南交通广播 FM100", "郑州活力944", "金鹰955电台",
    "江苏新闻广播 FM93.7", "广州交通电台 FM106.1", "青岛故事广播 FM95.2", "龙广交通广播 FM99.8", "龙广新闻广播 FM94.6",
    "龙广青苹果之声 FM104.6", "青海交通音乐广播 FM97.2", "惠州新闻综合广播 FM100", "黔西南金州之声 FM107.9", "江苏新闻综合广播 AM702",
    "襄阳音乐广播", "中国之声", "两广之声音乐台", "国际新闻广播", "RadioPara",
};
constexpr int kBuiltinStationCount = sizeof(kBuiltinUrls) / sizeof(kBuiltinUrls[0]);
constexpr int kMaxStations = 160;   // ★ 130 个实测内置台 + 扩充余量（静态表约 5KB .bss，放内部 RAM）

// ---------------- 公开 API ----------------
void Init(radio_sink::RadioSink* output_device);       // 自带 I2sSink 或包装已有设备
void Loop();                                           // loop() 中调用（扫描/码率/状态维护）
void StartScan();                                      // 探测电台可用性（异步任务）
void PlaySelected(int index = -1);                     // 播放指定台（-1=当前）
void Stop();
void Next();
void Prev();
void Toggle();
void SetVoiceBusy(bool busy);                          // 语音占用时静音让出 ES8311
bool VoiceBusy();
void SetVolume(int vol);                               // 软件音量 0~100
State GetState();
UiData Snapshot();
int AvailableCount();
bool IsScanned();
const char* StateText(State s);

// 供网页列出电台
int StationCount();
Station StationAt(int i);

namespace detail {

// ---------------- 内部状态 ----------------
static radio_sink::RadioSink* sOutput = nullptr;   // 任意实现，见 radio_sink.h
// ★ 解码/输出缓冲：Init() 里一次性分配，全进程复用（见 DoPlay 注释）。
static uint8_t* sDecIn = nullptr;    // 4096B, PSRAM
static uint8_t* sDecOut = nullptr;   // 16384B, PSRAM
static int16_t* sPcmOut = nullptr;   // 8192B, 内部 RAM（I2S 实时路径）
static Station sStations[kMaxStations];
static int sStationCount = 0;
static int sIndex = -1;
static volatile State sState = State::kIdle;
static volatile bool sVoiceBusy = false;
static volatile bool sPlayRun = false;
static volatile bool sStopReq = false;
static TaskHandle_t sTask = nullptr;
static String sTitle = "";
static String sStationName = "";
static int sVolume = 70;
static int sKbps = 0;
static unsigned long sBpsAt = 0;
static volatile unsigned long sBytes = 0;   // volatile: Loop() 每秒清零与 DoPlay 累加并发
static Preferences sPrefs;
static bool sScanned = false;
// ★ 不再使用全局 WiFiClient：ProbeStation(扫描任务) 与播放任务(现为常驻 RadioWorker + DoPlay) 曾共用同一对象，
//   某个台连接失败后残留的半开连接会让后续所有 connect() 失败，表现为「一台出错，全部台报错」。
//   改为每个任务内各自持有局部 client，生命周期随任务结束自动关闭，彻底隔离。
static volatile uint32_t sGen = 0;   // 播放代际：旧一趟播放退出时不得改写新代际的状态
static volatile unsigned long sStateSinceMs = 0;   // 进入 kError/kBuffering 的时刻
// 自动跳过坏台计数：当前台连接/解码失败时最多自动连跳 3 次，避免死循环。
static volatile int sAutoRetry = 0;
// ★ 常驻播放任务控制块（详见 RadioWorker 的注释）：
//   sWantIndex = -1 表示空闲，>=0 表示请求播放该台号；
//   sTask 是常驻任务句柄，整个固件生命周期只创建一次，永不删除。
//   旧的「每次切台都 xTaskCreate + 任务自杀」模型会让内部 RAM 碎片化，
//   连切几次后 xTaskCreate 永久返回 -1，切台彻底哑掉。
static volatile int sWantIndex = -1;
static volatile unsigned long sWorkerTryMs = 0;    // 创建常驻任务的重试节流
// ★ 诊断：primed 之后 ring 见底且没有可解码数据的次数。
//   这是「卡顿」的客观量化指标，比听感描述更容易定位。
static volatile unsigned long sUnderrun = 0;
// ★ 网络字节 ring 512KB（参考 ESP32-audioI2S 的大缓冲思路）：
//   解码+输出在同一任务串行，用大预缓冲吸收 TCP 突发与短时空档，避免 underrun 卡顿。
//   放 PSRAM（8MB 空闲充足），不占内部 RAM（mbedTLS/任务栈需要连续内部 RAM）。
//   实测：96KB 时网络抖动偶有卡顿，加大后更稳。
static int sRingSize = 0;      // ★ 运行时由 radio_cfg::MakePlan() 决定：有 PSRAM 512KB / 无 PSRAM 48KB
static size_t sPrimeBytes = 0;  // ★ 预缓冲字节数，同样运行时决定（不能写死 24KB）

static uint8_t* sRing = nullptr;
static volatile int sRingHead = 0;
static volatile int sRingTail = 0;
static volatile int sRingLen = 0;

static inline const char* kNvs() { return "movecar_radio"; }

static void SavePrefs() {
  sPrefs.begin(kNvs(), false);
  sPrefs.putInt("vol", sVolume);
  sPrefs.putInt("idx", sIndex);
  sPrefs.end();
}

static void LoadStations() {
  sStationCount = 0;
  for (int i = 0; i < kBuiltinStationCount && sStationCount < kMaxStations; i++) {
    sStations[sStationCount].name = kBuiltinNames[i];
    sStations[sStationCount].url = kBuiltinUrls[i];
    sStations[sStationCount].ok = true;  // 内置源默认视为可用，扫描后更新
    sStations[sStationCount].probes = 0;
    sStationCount++;
  }
}

// 追加 radio-browser 动态源（轻量同步 HTTP JSON 解析，最多 extra 个）
static void AppendRadioBrowser(int extra) {
  HTTPClient http;
  http.begin("http://de1.api.radio-browser.info/json/stations/search?countrycode=CN&hidebroken=true&order=clickcount&reverse=true&limit=40");
  http.setTimeout(4000);
  int code = http.GET();
  if (code != 200) { http.end(); return; }
  String body = http.getString();
  http.end();
  // 逐个提取 "url_resolved":"..." 与 "name":"..."（简易解析，避免引入 JSON 库）
  int added = 0;
  int pos = 0;
  while (added < extra && sStationCount < kMaxStations) {
    int u = body.indexOf("\"url_resolved\":\"", pos);
    if (u < 0) break;
    u += 16;
    int ue = body.indexOf('"', u);
    if (ue < 0) break;
    String url = body.substring(u, ue);
    pos = ue + 1;
    if (!url.startsWith("http") || url.length() > 180) continue;
    // 去重
    bool dup = false;
    for (int i = 0; i < sStationCount; i++) if (sStations[i].url == url) { dup = true; break; }
    if (dup) continue;
    // 取对应 name（向前找最近的 "name"）
    String name = "网络台" + String(sStationCount + 1);
    int n = body.lastIndexOf("\"name\":\"", u);
    if (n >= 0) {
      n += 8;
      int ne = body.indexOf('"', n);
      if (ne > n && ne - n <= 40) name = body.substring(n, ne);
    }
    sStations[sStationCount].name = name;
    sStations[sStationCount].url = url;
    sStations[sStationCount].ok = true;
    sStations[sStationCount].probes = 0;
    sStationCount++;
    added++;
  }
}

// 探测单个电台是否能建立连接（只读状态行，不下载音频）
static bool ProbeStation(Station& st) {
  const String& url = st.url;
  bool https = url.startsWith("https");
  int sc = url.indexOf("://");
  String rest = (sc > 0) ? url.substring(sc + 3) : url;
  int slash = rest.indexOf('/');
  String host = (slash < 0) ? rest : rest.substring(0, slash);
  String path = (slash < 0) ? "/" : rest.substring(slash);
  int port = https ? 443 : 80;
  int colon = host.indexOf(':');
  if (colon > 0) { port = host.substring(colon + 1).toInt(); host = host.substring(0, colon); }

  // 每次探测用全新连接，不与其他任务共享 socket 状态
  WiFiClient client;
  WiFiClientSecure secure;
  bool ok = false;
  if (https) {
    secure.setInsecure();
    ok = secure.connect(host.c_str(), port, 3500);
    if (ok) {
      secure.print("GET " + path + " HTTP/1.0\r\nHost: " + host +
                          "\r\nUser-Agent: movecar-radio/1.0\r\nConnection: close\r\n\r\n");
      unsigned long t0 = millis();
      while (millis() - t0 < 1500 && secure.available() == 0) delay(10);
      ok = secure.available() > 0;
    }
    secure.stop();
  } else {
    ok = client.connect(host.c_str(), port, 3500);
    if (ok) {
      client.print("GET " + path + " HTTP/1.0\r\nHost: " + host +
                    "\r\nUser-Agent: movecar-radio/1.0\r\nConnection: close\r\n\r\n");
      unsigned long t0 = millis();
      while (millis() - t0 < 1500 && client.available() == 0) delay(10);
      ok = client.available() > 0;
    }
    client.stop();
  }
  return ok;
}

static void ScanTask(void*) {
  sState = State::kScanning;
  // 动态补充（在线时）
  // ★ 已有 130 个实测可用内置源，不再追加 radio-browser 动态台（多为 HTTPS，本板无法建 TLS）
  if (WiFi.status() == WL_CONNECTED) AppendRadioBrowser(0);
  // 逐个探测（最多前 20 个，避免过久）
  int limit = (sStationCount > 20) ? 20 : sStationCount;
  for (int i = 0; i < limit && sState == State::kScanning; i++) {
    // Built-in stations were verified; a transient probe timeout must not
    // mark them all broken (that made every station show ERROR).
    if (ProbeStation(sStations[i])) sStations[i].ok = true;
    sStations[i].probes++;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  sScanned = true;
  if (sState == State::kScanning) sState = State::kIdle;
  vTaskDelete(nullptr);
}

// ★ 性能优化：整块 memcpy + 段回绕，替代逐字节搬运。
//   旧实现每个字节都要做一次 %sRingSize 取模和多次 volatile 读改写，
//   128kbps 下约 16000 次/秒；块拷贝后降到每轮网络数据 1 次。
//   语义完全等价：只有 DoPlay 访问 ring，块末统一更新 head/tail/len 无并发可见性问题。
static int RingPush(const uint8_t* d, int n) {
  if (!sRing) return 0;
  const int freeSpace = sRingSize - sRingLen;
  if (n > freeSpace) n = freeSpace;
  if (n <= 0) return 0;
  int first = sRingSize - sRingHead;
  if (first > n) first = n;
  memcpy(sRing + sRingHead, d, first);
  if (n > first) memcpy(sRing, d + first, n - first);
  sRingHead = (sRingHead + n) % sRingSize;
  sRingLen += n;
  return n;
}
static int RingPop(uint8_t* d, int n) {
  if (!sRing) return 0;
  if (n > sRingLen) n = sRingLen;
  if (n <= 0) return 0;
  int first = sRingSize - sRingTail;
  if (first > n) first = n;
  memcpy(d, sRing + sRingTail, first);
  if (n > first) memcpy(d + first, sRing, n - first);
  sRingTail = (sRingTail + n) % sRingSize;
  sRingLen -= n;
  return n;
}

// ★★ 解码/重采样重写（2026-11-22 第三轮：解决卡顿+音质）★★
// 旧实现两大致命问题：
//  1) 全程 double 运算——ESP32-S3 硬件 FPU 只有单精度，double 是编译器软件模拟，
//     48000→16000 每输出采样 24 次 double 乘加 + floor() + 64位除法，慢到跟不上
//     I2S 恒定消费，ring 被抽干 → 断续卡顿。这是卡顿主因。
//  2) 单任务串行：网络突发 + 解码突发直接写 I2S，无抖动缓冲。
// 新实现：
//  - 相位用 Q16.16 定点累加（整数移位/加法，无浮点除法/floor）
//  - 系数表 float、乘加用 float（走硬件单精度 FPU，比 double 快一个数量级）
//  - 32 抽头 Blackman 窗 sinc，抗混叠更好，音质更干净
//  - 网络 ring 加大到 96KB 吸收突发；单任务直写保持已验证的稳定性
static float* sResTbl = nullptr;  // [kPhases][kTaps]，PSRAM，整模块复用

struct Resampler {
  static constexpr int kTaps = 32;              // sinc 抽头数（偶数）；32 抽头过渡带更陡，音质更好
  static constexpr int kHalf = kTaps / 2;       // 16
  static constexpr int kPhases = 256;           // 相位量化 1/256 采样（Q16 小数取高 8 位）
  static constexpr int kPhaseBits = 8;
  static constexpr int kPhaseMask = kPhases - 1;
  int16_t hist[kTaps] = {};                     // 最近输入样本，hist[kTaps-1] 最新
  // ★ 根因修复：相位/计数必须用 64 位。
  // uint32 的 Q16.16 在 48kHz 下仅 1.365 秒就溢出（44100 下 1.486 秒），
  // 溢出后整数位置 ip 从 65535 跳回 0，而全局输入计数 gi 仍在增长，
  // 导致 hidx 越界、所有抽头失效、输出恒 0 —— 即"切台响一下就永久静音"。
  uint64_t posQ = 0;                            // 下一输出点全局位置，Q16.16
  uint32_t stepQ = 1u << 16;                    // 步进 Q16.16 = inRate/RADIO_OUT_RATE
  uint64_t inCount = 0;                         // 累计输入样本数（帧间连续，避免坐标系错位）
  int hp = 0;                                   // hist 环形写入位置（kTaps 为 2 的幂，用位与回绕）
  bool bypass = true;

  // Blackman 窗 sinc，单精度。x 为抽头到输出点偏移；公共增益靠逐相位归一化消掉
  static float Kern(float x, float fc) {
    float ax = x < 0 ? -x : x;
    if (ax >= static_cast<float>(kHalf)) return 0.0f;
    const float kPi = 3.14159265359f;
    float c = fc * 2.0f;
    float v = (ax < 1e-6f) ? c : (sinf(kPi * c * x) / (kPi * x));
    float w = 0.42f + 0.5f * cosf(kPi * x / kHalf) + 0.08f * cosf(2.0f * kPi * x / kHalf);
    return v * w;
  }

  void reset(uint32_t inRate) {
    for (int i = 0; i < kTaps; i++) hist[i] = 0;
    hp = 0;
    posQ = 0;
    inCount = 0;
    bypass = (inRate == 0 || inRate == (uint32_t)RADIO_OUT_RATE);
    if (bypass) { stepQ = 1u << 16; return; }
    // 定点步进：inRate/RADIO_OUT_RATE 用 Q16.16 表示，避免浮点除法
    stepQ = static_cast<uint32_t>((static_cast<uint64_t>(inRate) << 16) / (uint64_t)RADIO_OUT_RATE);

    if (!sResTbl) {
      sResTbl = static_cast<float*>(heap_caps_malloc(kPhases * kTaps * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      // ★ 无 PSRAM 的板子必须能回退：32 抽头 × 256 相位 × 4B = 32KB，内部 RAM 放得下
      if (!sResTbl) sResTbl = static_cast<float*>(heap_caps_malloc(kPhases * kTaps * sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!sResTbl) { bypass = true; stepQ = 1u << 16; return; }  // 极端情况降级：宁可变速也不崩

    // 抗混叠截止 = 输出奈奎斯特（RADIO_OUT_RATE/2），折算到输入采样率。
    // ★ 不能写死 8000：输出 44.1k 时会把 8k 以上全切掉，声音发闷。
    float fc = (static_cast<float>(RADIO_OUT_RATE) * 0.5f) / static_cast<float>(inRate);
    if (fc > 0.5f) fc = 0.5f;
    for (int p = 0; p < kPhases; p++) {
      float frac = static_cast<float>(p) / kPhases;
      float sum = 0.0f;
      for (int k = 0; k < kTaps; k++) {
        float x = frac + kHalf - 1 - k;
        float w = Kern(x, fc);
        sResTbl[p * kTaps + k] = w;
        sum += w;
      }
      if (sum > 1e-9f) {
        float inv = 1.0f / sum;
        for (int k = 0; k < kTaps; k++) sResTbl[p * kTaps + k] *= inv;
      }
    }
  }

  size_t run(const int16_t* in, size_t n, int16_t* out, size_t cap) {
    if (bypass) {
      size_t k = (n < cap) ? n : cap;
      memcpy(out, in, k * sizeof(int16_t));
      return k;
    }
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
      // ★ 性能优化：环形 hist，写入位置前进一格即可。
      //   旧实现每输入一个样本要搬移 kTaps-1=31 个 int16（48kHz 下约 149 万次/秒），
      //   是单任务直写模型里最大的固定 CPU 开销，直接造成 I2S 喂数抖动。
      hist[hp] = in[i];
      hp = (hp + 1) & (kTaps - 1);           // 写入后 hp-1 即最新样本位置

      // posQ 是全局 Q16.16 坐标；gi 是当前输入样本全局索引（同样帧间连续）
      // 两者都用 64 位：32 位会在 48kHz 下 1.365 秒溢出，溢出后坐标错位致永久静音
      const int64_t gi = static_cast<int64_t>(inCount);
      // 延迟半个窗输出：posQ 整数部分 + kHalf <= gi+1 时右侧已有足够样本
      while (o < cap && (static_cast<int64_t>(posQ >> 16) + kHalf) <= gi + 1) {
        const int64_t ip = static_cast<int64_t>(posQ >> 16);        // 输出点整数输入索引
        const int ph = static_cast<int>(((posQ & 0xFFFFu) << kPhaseBits) >> 16) & kPhaseMask;
        const float* c = &sResTbl[ph * kTaps];
        const int64_t base = ip - kHalf + 1;
        float acc = 0.0f;
        for (int k = 0; k < kTaps; k++) {
          const int64_t hidx = gi - (base + k);                     // 该抽头距当前样本的历史距离
          if (hidx >= 0 && hidx < kTaps) {
            // 距最新样本 hidx 个位置；用 unsigned 位与处理负索引，结果与旧线性数组完全等价
            const unsigned hi = static_cast<unsigned>(hp - 1 - static_cast<int>(hidx)) & (kTaps - 1);
            acc += static_cast<float>(hist[hi]) * c[k];
          }
        }
        int32_t v = static_cast<int32_t>(acc);
        out[o++] = static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
        posQ += stepQ;
      }
      inCount++;
    }
    return o;
  }
};

static void ParseMeta(const char* buf, int len) {
  String m(buf);
  m = m.substring(0, len);
  int a = m.indexOf("StreamTitle='");
  if (a < 0) return;
  a += 13;
  int b = m.indexOf('\'', a);
  if (b <= a || b - a > 80) return;
  sTitle = m.substring(a, b);
}

// 播一趟：连接 → HTTP 头/ICY → 解码 → 重采样 → ES8311。
// 返回值是本趟结束后的目标状态，由常驻任务 RadioWorker() 在代际匹配时写回全局。
// ★ 这里不再自己写 sState、不再 vTaskDelete：任务常驻，栈只分配一次。
static State DoPlay(int idx, uint32_t myGen) {
  // ★ 每次播放用全新的局部连接对象，失败台的残留状态不会传染给下一个台
  WiFiClient client;
  WiFiClientSecure secure;
  if (idx < 0 || idx >= sStationCount) {
    printf("[Radio] bad index %d (count=%d)\n", idx, sStationCount);
    return State::kError;
  }
  const String url = sStations[idx].url;
  sStationName = sStations[idx].name;
  sTitle = "";
  // ★ 只有当前代际的任务能写状态：旧任务若在切台后才走到这里，
  //   无条件写 kBuffering 会把新任务的失败状态覆盖掉。
  if (sGen == myGen) sState = State::kBuffering;
  printf("[Radio] PLAY start idx=%d url=%s gen=%lu\n", idx, url.c_str(), (unsigned long)myGen);

  // ★ 大缓冲放 PSRAM：内部 RAM 仅 512KB，mbedTLS(HTTPS/WSS) 需几十 KB 连续内部 RAM。
  //   这些是"网络→解码"的中转缓冲，不直接喂 I2S DMA，放 PSRAM 安全；
  //   pcmOut 仍放内部 RAM（Write→I2S 实时路径）。
  // ★ 三块缓冲改为 Init() 一次性分配、全进程复用。
  //   原先每个播放任务各自 malloc/free，实机切台 2~3 次后内部 RAM 的 8KB
  //   连续块就分配不到（日志 "[Radio] alloc failed" 连刷），新任务刚起步就失败，
  //   表现为「换台不重新连接、一直错误」。状态机保证同一时刻只有一个播放任务
  //   存活（sPlayRun），因此复用不会冲突。
  uint8_t* decIn = sDecIn;
  uint8_t* decOut = sDecOut;
  int16_t* pcmOut = sPcmOut;
  if (!decIn || !decOut || !pcmOut) {
    printf("[Radio] FATAL: shared buffers not allocated\n");
    return State::kError;
  }

  bool https = url.startsWith("https");
  int sc = url.indexOf("://");
  String rest = (sc > 0) ? url.substring(sc + 3) : url;
  int slash = rest.indexOf('/');
  String host = (slash < 0) ? rest : rest.substring(0, slash);
  String path = (slash < 0) ? "/" : rest.substring(slash);
  int port = https ? 443 : 80;
  int colon = host.indexOf(':');
  if (colon > 0) { port = host.substring(colon + 1).toInt(); host = host.substring(0, colon); }

  Client* stream = nullptr;
  printf("[Radio] host=%s port=%d path=%s https=%d\n", host.c_str(), port, path.c_str(), https ? 1 : 0);
  if (https) {
    secure.setInsecure();
    if (!secure.connect(host.c_str(), port, 4000)) {
      printf("[Radio] TLS connect FAILED %s:%d\n", host.c_str(), port);
      /* buffers are process-wide, never freed here */
      return State::kError;
    }
    printf("[Radio] TLS connected\n");
    secure.print("GET " + path + " HTTP/1.0\r\nHost: " + host +
                        "\r\nUser-Agent: movecar-radio/1.0\r\nConnection: close\r\n\r\n");
    stream = &secure;
  } else {
    if (!client.connect(host.c_str(), port, 4000)) {
      printf("[Radio] TCP connect FAILED %s:%d\n", host.c_str(), port);
      /* buffers are process-wide, never freed here */
      return State::kError;
    }
    printf("[Radio] TCP connected\n");
    // ★ 不请求 ICY metadata：chunked 传输 + ICY metadata 叠加时，metadata 段会与
    //   chunk 边界错位导致解析失败（实测 qingting.fm 必现）。纯 chunked MP3 更稳，
    //   代价仅是没有 StreamTitle 显示（播放出声优先）。
    client.print("GET " + path + " HTTP/1.0\r\nHost: " + host +
                  "\r\nUser-Agent: movecar-radio/1.0\r\nConnection: close\r\n\r\n");
    stream = &client;
  }
  stream->setTimeout(3000);

  // 解析响应头（ICY 200 / HTTP 200；ICY/元数据间隔；chunked）
  int metaInt = 0;
  bool chunked = false;
  String line;
  String statusLine;
  unsigned long t0 = millis();
  while (millis() - t0 < 3000) {
    if (!stream->available()) { delay(5); continue; }
    char c = (char)stream->read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (line.length() == 0) break;
      if (statusLine.length() == 0) statusLine = line;
      String low = line; low.toLowerCase();
      if (low.startsWith("icy-metaint:")) metaInt = line.substring(12).toInt();
      if (low.indexOf("chunked") >= 0) chunked = true;
      line = ""; continue;
    }
    if (line.length() < 128) line += c;
  }
  printf("[Radio] status=[%s] metaInt=%d chunked=%d\n", statusLine.c_str(), metaInt, chunked ? 1 : 0);
  // 非 200（含 3xx 重定向 / 4xx / 5xx）直接判失败，避免把错误页当成音频喂给解码器
  if (!statusLine.startsWith("ICY 200") && statusLine.indexOf(" 200") < 0) {
    printf("[Radio] HTTP non-200, abort\n");
    stream->stop(); /* buffers are process-wide, never freed here */
    return State::kError;
  }

  // ★ 关键修复：esp_audio_simple_dec_open() 依赖全局解码器注册表。
  //   原工程 PlayMp3() 每次播放前都会 esp_mp3_dec_register()，本模块此前遗漏此步，
  //   导致 open 必然失败、播放任务从未真正进入 kPlaying。
  //   该函数是幂等的（已注册也返回 OK），与 ai_vox 提示音共存安全。
  // 解码器注册表是全局静态的，每次播放都重复注册会不断蚕食内部 RAM。
  // 只在首次播放时注册一次（函数内 static 跨任务保留）。
  static bool sMp3Registered = false;
  if (!sMp3Registered) {
    esp_audio_err_t reg = esp_mp3_dec_register();
    printf("[Radio] mp3 register once=%d\n", (int)reg);
    sMp3Registered = true;
  }
  esp_audio_simple_dec_cfg_t cfg = {};
  cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
  esp_audio_simple_dec_handle_t dec = nullptr;
  esp_audio_err_t er = esp_audio_simple_dec_open(&cfg, &dec);
  printf("[Radio] mp3 open=%d h=%p\n", (int)er, (void*)dec);
  if (er != ESP_AUDIO_ERR_OK || !dec) {
    // 尝试 AAC（同样先注册）
    esp_aac_dec_register();
    cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    er = esp_audio_simple_dec_open(&cfg, &dec);
    printf("[Radio] aac open=%d h=%p\n", (int)er, (void*)dec);
  }
  if (er != ESP_AUDIO_ERR_OK || !dec) {
    printf("[Radio] decoder open failed %d\n", (int)er);
    stream->stop(); /* buffers are process-wide, never freed here */
    return State::kError;
  }

  Resampler rs; rs.reset(RADIO_OUT_RATE);   // 首帧拿到真实采样率后会再次 reset
  bool rateSet = false;
  // ★ 根因修复：info/rateSet/channel 必须在循环外持久保存。
  // 旧代码把 info 声明在每帧的 if 块内，get_info 只在第一帧调用一次，
  // 之后每帧 info 都是全新零值 → channel=0 → 立体声并声道分支不再执行 →
  // 48kHz 立体声被当单声道喂给重采样器，同样时长数据被拉长2倍播放 = 慢放、口齿不清。
  esp_audio_simple_dec_info_t decInfo = {};
  int decChannel = 1;
  bool devOpen = false;
  int audioLeft = metaInt;
  int metaLen = 0, metaBufLen = 0;
  char metaBuf[256];
  int pending = 0;          // decIn 中未消费字节
  int noConsume = 0;
  // ★ 输出累积缓冲：I2S DMA 描述符是 dma_desc_num=2 × dma_frame_num=480（约 60ms），
  //   而解码一轮只产出约 170 samples（10.6ms）。攒满 480 samples（30ms）再写一次，
  //   让 DMA 始终拿到整块数据，消除「轻微卡顿」的半空 underrun。
  static constexpr int kOutChunk = RADIO_OUT_CHUNK;   // 30ms，随 RADIO_OUT_RATE 自动变
  int16_t outAcc[kOutChunk];
  int accLen = 0;
  sRingHead = sRingTail = sRingLen = 0;
  // ★ 同上：解码器打开只代表本任务活着，代际失配时不得改写全局状态。
  if (sGen == myGen) {
    sState = State::kPlaying;
    sAutoRetry = 0;  // audio started: reset auto-skip counter
  }
  printf("[Radio] >>> PLAYING %s (metaInt=%d)\n", sStationName.c_str(), metaInt);

  // ★ 统一数据管线：chunked 层先解出"纯流字节"，再逐个喂给 ICY 状态机剥离 metadata，
  //   最终纯音频写入 ring。WiFiClient 本身不解 chunked，必须我们自己解。
  //   chunked 状态：-1=读块长度行, >=0=块数据剩余字节；块数据后跳过 2 字节 CRLF。
  int chunkRemain = -1;
  int chunkSkipCRLF = 0;
  String chunkSizeLine = "";
  bool chunkExt = false;  // 块长度行的 ";扩展" 部分，忽略到行尾
  // ★ 性能优化：网络解析出的纯音频字节先攒在栈上，一轮结束再批量入 ring。
  //   chunked/ICY 状态机仍逐字节跑，但不再每字节触发一次 RingPush。
  uint8_t pure[1024];                // 与下面 buf[1024] 等长，got<=1024 故不会越界
  int pureLen = 0;
  // ★ 开播预缓冲：攒够 24KB 再开始解码输出。旧的 8KB 只够约 1 秒，
  //   TCP 首包或服务器突发抖动就会 underrun；24KB 约 3 秒，吸收力更强。
  //   3 秒超时强制开始，防止极慢源永久静音。
  bool primed = false;
  unsigned long primeStart = millis();
  const int kPrimeBytes = (int)sPrimeBytes;   // ★ 运行时规划：有 PSRAM 20KB / 无 PSRAM 按 ring 45% 封顶

  // ICY metadata 状态机：每 metaInt 个音频字节后跟 1 字节 metadata 长度(×16)
  auto feedIcy = [&](uint8_t b) {
    if (metaInt <= 0) { pure[pureLen++] = b; return; }
    if (audioLeft > 0) { audioLeft--; pure[pureLen++] = b; return; }
    if (metaLen == 0) {
      metaLen = b * 16; metaBufLen = 0;
      if (metaLen == 0) audioLeft = metaInt;
    } else {
      if (metaBufLen < 255) metaBuf[metaBufLen++] = (char)b;
      metaLen--;
      if (metaLen == 0) { ParseMeta(metaBuf, metaBufLen); audioLeft = metaInt; }
    }
  };

  // ★ 代际参与循环条件：PlaySelected() 递增 sGen 后旧任务下一轮立即自行退出，
  //   不必依赖全局 sStopReq（流正常结束 / Stop() 也会置位它，容易误伤新任务）。
  while (sPlayRun && !sStopReq && sGen == myGen) {
    pureLen = 0;
    // ★ 语音占用时不再整体暂停循环（2026-11-22 修复"按播放却0kb无声"）：
    //   旧逻辑在这里 delay+continue，彻底停止读 TCP 流 → 服务器因长期无读取而断流，
    //   小智说完后流已死，播放永久停掉，状态显示"播放中"但 kbps=0、无声。
    //   现在改为：网络读取/解码/重采样照常跑（流保持存活、码率正常），
    //   只在下面写 I2S 处跳过输出，把喇叭让给小智（避免回声干扰拾音）。
    // 从网络读一块音频
    if (stream->connected() || stream->available()) {
      int avail = stream->available();
      if (avail > 0) {
        uint8_t buf[1024];
        // ★ 一次读 1KB 而不是 512B：减少循环次数、提高吞吐。
        //   512B 时每轮只推进约 10ms 音频，循环开销占比过高。
        int want = (avail > 1024) ? 1024 : avail;
        int got = stream->read(buf, want);
        if (got > 0) {
          sBytes += got;
          for (int i = 0; i < got; i++) {
            if (!chunked) { feedIcy(buf[i]); continue; }
            // ---- chunked 层 ----
            if (chunkRemain < 0) {
              // 读十六进制块长度行，以 \n 结束
              if (buf[i] == '\n') {
                chunkRemain = (int)strtol(chunkSizeLine.c_str(), nullptr, 16);
                if (chunkRemain == 0) printf("[Radio] chunk size=0, raw line=[%s] len=%d\n", chunkSizeLine.c_str(), chunkSizeLine.length());
                chunkSizeLine = "";
                chunkExt = false;
                chunkSkipCRLF = 0;
                if (chunkRemain == 0) { sStopReq = true; }
                continue;
              }
              if (buf[i] == '\r') continue;
              if (buf[i] == ';') { chunkExt = true; continue; }
              if (!chunkExt && chunkSizeLine.length() < 12) chunkSizeLine += (char)buf[i];
              continue;
            }
            if (chunkRemain > 0) { feedIcy(buf[i]); chunkRemain--; continue; }
            // chunkRemain==0：跳过块尾 CRLF（2 字节），然后回到读长度行
            if (chunkSkipCRLF < 2) { chunkSkipCRLF++; continue; }
            chunkRemain = -1;
            chunkSkipCRLF = 0;
          }
          // 一轮网络数据解析完毕，批量入 ring
          if (pureLen > 0) RingPush(pure, pureLen);
        }
      }
    }

    // 预缓冲门槛：未攒够前只进不出，让 512KB ring 先建立水位
    if (!primed) {
      if (sRingLen < kPrimeBytes && millis() - primeStart < 3000) {
        vTaskDelay(1);
        continue;
      }
      primed = true;
      printf("[Radio] primed ring=%d bytes in %lums\n", sRingLen, millis() - primeStart);
    }

    // 解码 + 输出
    int take = 2048 - pending;
    if (take > 0) pending += RingPop(decIn + pending, take);
    // ★ 空档等待从固定 15ms 改为 1 tick：100Hz tick 下 15ms 会取整成 10/20ms，
    //   这种周期性固定空档正是"一点点卡顿"的来源之一；ring 有水位时不会走到这里。
    if (pending <= 0) {
      // ring 见底：I2S DMA 播完会由 auto_clear_after_cb 填 0，听感就是断一下。
      // 统计并节流打印，用来客观判断卡顿频率（voiceBusy 时不算，那是主动静音）。
      if (primed && !sVoiceBusy && sRingLen < 1024) {
        sUnderrun++;
        if ((sUnderrun % 25) == 1) {
          printf("[Radio] underrun #%lu ring=%d\n", (unsigned long)sUnderrun, (int)sRingLen);
        }
      }
      vTaskDelay(1);
      continue;
    }

    esp_audio_simple_dec_raw_t raw = {};
    raw.buffer = decIn; raw.len = pending; raw.eos = false; raw.consumed = 0;
    esp_audio_simple_dec_out_t out = {};
    out.buffer = decOut; out.len = 16384;
    er = esp_audio_simple_dec_process(dec, &raw, &out);
    if (er == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
      printf("[Radio] dec buf small need=%u\n", (unsigned)out.needed_size);
      pending = 0; noConsume = 0;
      continue;
    }
    int used = (int)raw.consumed;
    if (used < 0 || used > pending) used = pending;
    if (used == 0) { if (++noConsume > 40) { pending = 0; noConsume = 0; } }
    else { noConsume = 0; pending -= used; if (pending > 0) memmove(decIn, decIn + used, pending); }

    if (out.decoded_size > 0) {
      // ★ 用循环外持久的 decInfo/decChannel：采样率与声道数一旦拿到就全程复用，
      //   绝不能每帧重建 info，否则 channel 丢失导致慢放（详见变量声明处注释）。
      if (!rateSet && esp_audio_simple_dec_get_info(dec, &decInfo) == ESP_AUDIO_ERR_OK && decInfo.sample_rate > 0) {
        rs.reset(decInfo.sample_rate);
        decChannel = (decInfo.channel >= 2) ? 2 : 1;
        rateSet = true;
        printf("[Radio] %s %uHz ch=%u (persist)\n", sStations[idx].name.c_str(), decInfo.sample_rate, decInfo.channel);
      }
      int16_t* src = (int16_t*)decOut;
      size_t samples = out.decoded_size / 2;
      // 立体声并声道：按持久保存的 channel 交错数据取平均（原地）
      int ch = decChannel;
      if (ch == 2) {
        size_t mono = 0;
        for (size_t i = 0; i + 1 < samples; i += 2) {
          int32_t v = ((int32_t)src[i] + (int32_t)src[i + 1]) >> 1;
          src[mono++] = (int16_t)v;
        }
        samples = mono;
      }
      size_t rsN = rs.run(src, samples, pcmOut, 8192 / 2);
      // ★ 语音占用：只跳过写 I2S（让出喇叭、避免回声干扰小智拾音），
      //   但上面的网络读取和解码照常进行，流不会被断开。小智说完即可无缝恢复出声。
      if (sVoiceBusy) {
        if (devOpen && sOutput) { sOutput->CloseOutput(); devOpen = false; }
        accLen = 0;                 // 丢弃未写完的尾巴，避免恢复后先播旧数据
        continue;
      }
      if (rsN > 0) {
        if (!devOpen && sOutput) {
          // ★ 必须看返回值：打开失败却标记 devOpen=true，会让整台永久无声
          if (sOutput->OpenOutput(RADIO_OUT_RATE)) devOpen = true;
        }
        // 软件音量
        for (size_t i = 0; i < rsN; i++) {
          int32_t v = (int32_t)pcmOut[i] * sVolume / 100;
          pcmOut[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
        }
        // ★ 累积到 480 samples（30ms @16k）再一次 Write。
        //   I2S DMA 是 dma_desc_num=2 × dma_frame_num=480（约 60ms）；
        //   而解码一轮只产出约 170 samples（10.6ms），直接写会让 DMA 频繁处于
        //   半空，网络一抖就 underrun —— 这正是「轻微卡顿」的根源。
        //   攒满一个描述符再写，DMA 始终有整块可播。
        int off = 0;
        while (off < (int)rsN) {
          int space = kOutChunk - accLen;
          int n = ((int)rsN - off < space) ? ((int)rsN - off) : space;
          memcpy(outAcc + accLen, pcmOut + off, (size_t)n * sizeof(int16_t));
          accLen += n; off += n;
          if (accLen >= kOutChunk) {
            sOutput->Write(outAcc, (size_t)accLen);
            accLen = 0;
          }
        }
      }
    }
  }

  printf("[Radio] loop exit: sPlayRun=%d sStopReq=%d connected=%d available=%d voiceBusy=%d\n",
         sPlayRun?1:0, sStopReq?1:0, stream->connected()?1:0, stream->available(), sVoiceBusy?1:0);
  if (devOpen && sOutput) sOutput->CloseOutput();
  esp_audio_simple_dec_close(dec);
  stream->stop();
  /* buffers are process-wide, never freed here */
  return State::kIdle;
}

// ★ 常驻播放任务：整个固件生命周期只创建一次，永不 vTaskDelete。
//   旧实现每切一次台就 xTaskCreatePinnedToCore(10240B 栈) + 任务自杀，
//   实机连切几次后内部 RAM 碎片化，xTaskCreate 永久返回 -1
//   （日志 `[Radio] task create FAILED -1` 连刷），切台彻底哑掉、
//   继续切也没反应 —— 这就是「某个台播不出来就卡住、再切不动」的根因。
//   改成常驻后：栈只分配一次，切台靠 sGen + 任务通知唤醒，零分配、零回收。
static void RadioWorker(void*) {
  for (;;) {
    // ★ 先读代际再读目标，最后二次校验：若读取期间发生了切台/停止（sGen 变化），
    //   本次快照作废，下一轮取最新值。顺序不能反，否则 Stop 刚置 -1 后
    //   仍可能拿旧台号开播，出现「按了停止却还在响」。
    uint32_t myGen = sGen;
    int idx = sWantIndex;
    if (idx < 0) {
      sPlayRun = false;
      // 100ms 轮询兜底：即使通知丢失也能发现新请求；空闲时几乎不占 CPU
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
      continue;
    }
    sWantIndex = -1;
    if (sGen != myGen) continue;
    // ★ 必须在开播前清掉 sStopReq：PlaySelected() 为了让旧台尽快收尾会把它置 true，
    //   若不清，新一趟的 while 条件第一轮就不成立 —— 刚打出 PLAYING 就退出，
    //   表现为「切到新台后 kbps 恒 0、没有声音」。
    sStopReq = false;
    sPlayRun = true;
    State endState = DoPlay(idx, myGen);
    sPlayRun = false;
    // 代际已被切台/停止接管：本趟无权写全局状态，直接回到空闲等下一个请求
    if (sGen != myGen) continue;
    sState = endState;
    sStopReq = false;
    if (endState == State::kError && sAutoRetry < 3 && sStationCount > 1) {
      // 坏台自动跳过：最多 3 次，避免全部台都坏时无限跳。
      // 状态直接转「连接中」而不是留 kError，否则 LCD 会闪一下「错误」。
      sAutoRetry++;
      int nx = (idx + 1) % sStationCount;
      sIndex = nx;
      sGen++;                    // 新代际，旧状态作废
      sWantIndex = nx;
      sState = State::kBuffering;
      sStateSinceMs = 0;
      printf("[Radio] auto-skip dead station -> %d (retry %d)\n", nx, sAutoRetry);
    }
  }
}

}  // namespace detail

// ---------------- 公共实现 ----------------
inline const char* StateText(State s) {
  switch (s) {
    case State::kIdle: return "停止";
    case State::kScanning: return "搜台中";
    case State::kBuffering: return "连接中";
    case State::kPlaying: return "播放中";
    case State::kError: return "错误";
    default: return "未知";
  }
}

inline void Init(radio_sink::RadioSink* output_device) {
  using namespace detail;
  sOutput = output_device;

  // ★ 平台自适应：一次性算出本机该用多大缓冲。
  //   有 PSRAM(≥2MB) → ring 512KB；无 PSRAM → 48KB（64kbps 约 6 秒，够吸收 WiFi 抖动，
  //   再大就会把 WiFi/mbedTLS 要用的内部 RAM 抢光，反而更容易断流）。
  const radio_cfg::Plan plan = radio_cfg::MakePlan();
  sRingSize   = (int)plan.ring;
  sPrimeBytes = plan.prime;

  printf("[Radio] platform=%s cores=%d psram=%u B tier=%s\n",
         radio_cfg::PlatformName(), (int)portNUM_PROCESSORS,
         (unsigned)radio_cfg::PsramBytes(), plan.tier);

  // ring 优先 PSRAM，失败回退内部 RAM。
  // ★ 每一步都必须判空：无 PSRAM 的板子若能照搬 512KB，两次分配都会失败，
  //   sRing=nullptr 后写空指针 → 崩溃/重启循环。
  sRing = (uint8_t*)heap_caps_malloc(sRingSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!sRing) sRing = (uint8_t*)heap_caps_malloc(sRingSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!sRing && sRingSize > 32 * 1024) {
    printf("[Radio] ring %d B alloc failed, fallback to 32KB\n", sRingSize);
    sRingSize = 32 * 1024;
    sRing = (uint8_t*)heap_caps_malloc(sRingSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (sPrimeBytes > (size_t)(sRingSize * 45 / 100)) sPrimeBytes = (size_t)(sRingSize * 45 / 100);
  }

  // 解码缓冲：开机时内存最充裕，一次性锁定，切台不再反复 malloc/free（否则堆碎片化）
  sDecIn = (uint8_t*)heap_caps_malloc(plan.dec_in, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!sDecIn) sDecIn = (uint8_t*)heap_caps_malloc(plan.dec_in, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  sDecOut = (uint8_t*)heap_caps_malloc(plan.dec_out, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!sDecOut) sDecOut = (uint8_t*)heap_caps_malloc(plan.dec_out, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  // PCM 输出必须放内部 RAM：I2S 实时路径，PSRAM 的 cache miss 会造成周期性断续
  sPcmOut = (int16_t*)heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

  printf("[Radio] buffers ring=%p(%d B) prime=%u decIn=%p decOut=%p pcmOut=%p\n",
         (void*)sRing, sRingSize, (unsigned)sPrimeBytes,
         (void*)sDecIn, (void*)sDecOut, (void*)sPcmOut);
  if (!sRing || !sDecIn || !sDecOut || !sPcmOut) {
    // 不 abort：让 PlaySelected() 的空指针检查拒绝播放，串口能看清原因
    printf("[Radio] FATAL: buffer alloc failed, radio disabled (free=%u, largest=%u)\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  }
  sPrefs.begin(kNvs(), true);
  sVolume = sPrefs.getInt("vol", 70);
  sIndex = sPrefs.getInt("idx", -1);
  sPrefs.end();
  LoadStations();
  if (sIndex >= sStationCount) sIndex = -1;
  if (sIndex >= 0) sStationName = sStations[sIndex].name;
  sBpsAt = millis();
  // ★ 开机时内部 RAM 最充裕，此时创建常驻播放任务；之后切台不再创建/删除任务。
  //   若这里失败（极少见），Loop() 会每 2 秒重试一次。
  TaskHandle_t h = nullptr;
  if (xTaskCreatePinnedToCore(RadioWorker, "radioPlay", RADIO_STACK_PLAY, nullptr,
                              RADIO_PRIO_PLAY, &h, RADIO_CORE_PLAY) == pdPASS) {
    sTask = h;
    printf("[Radio] worker ready (persistent, stack once)\n");
  } else {
    printf("[Radio] worker create FAILED at boot, Loop() will retry\n");
  }
  printf("[Radio] init: %d stations, vol=%d\n", sStationCount, sVolume);
}

inline void Loop() {
  using namespace detail;
  unsigned long now = millis();
  if (now - sBpsAt >= 1000) {
    unsigned long dt = now - sBpsAt;
    // 字节数×8=bit，÷毫秒=kbps；原公式多除一次 1000 导致恒为 0
    sKbps = dt ? (int)(sBytes * 8 / dt) : 0;
    sBpsAt = now; sBytes = 0;
  }

  // === 状态看护 ===
  // 播放/停止全部由常驻 RadioWorker() 自己驱动：切台只登记 sWantIndex 并唤醒它，
  // 不再创建任务、不再等旧任务退出，因此不存在「等超时 → 标志不同步 → 永久卡住」。
  // 这里只负责两件事：
  //   1) 常驻任务尚未创建成功（开机 RAM 瞬时紧张）时重试创建；
  //   2) 没有任何播放在进行时，kError / kBuffering 不得粘在 LCD 上。
  if (sTask == nullptr) {
    if (now - sWorkerTryMs >= 2000) {
      sWorkerTryMs = now;
      TaskHandle_t h = nullptr;
      if (xTaskCreatePinnedToCore(RadioWorker, "radioPlay", RADIO_STACK_PLAY, nullptr,
                              RADIO_PRIO_PLAY, &h, RADIO_CORE_PLAY) == pdPASS) {
        sTask = h;
        printf("[Radio] worker created (persistent)\n");
      } else {
        printf("[Radio] worker create failed, retry in 2s\n");
      }
    }
    return;
  }

  if (sPlayRun) { sStateSinceMs = 0; return; }

  // 无待启动请求：kError / kBuffering 不得粘在 LCD 上
  if (sState == State::kError || sState == State::kBuffering) {
    if (sStateSinceMs == 0) sStateSinceMs = now;
    else if (now - sStateSinceMs >= 1000) {
      sState = State::kIdle;
      sStateSinceMs = 0;
      printf("[Radio] watchdog: clear sticky state -> IDLE\n");
    }
  } else {
    sStateSinceMs = 0;
  }
}

inline void StartScan() {
  using namespace detail;
  if (sState == State::kScanning) return;
  // ★ 播放/缓冲中不启动扫描：ScanTask 会把 sState 改成 kScanning 覆盖播放状态，
  //   且探测过程与播放争用网络；等停止后再搜台。
  if (sState == State::kPlaying || sState == State::kBuffering) {
    printf("[Radio] scan skipped while playing\n");
    return;
  }
  xTaskCreatePinnedToCore(ScanTask, "radioScan", RADIO_STACK_SCAN, nullptr, RADIO_PRIO_SCAN, nullptr, RADIO_CORE_SCAN);
}

inline void PlaySelected(int index) {
  using namespace detail;
  // ★ Init() 缓冲分配失败时明确拒绝，而不是拿空指针去跑
  if (!sRing || !sDecIn || !sDecOut || !sPcmOut) {
    printf("[Radio] play refused: buffers not ready\n");
    return;
  }
  if (index >= 0 && index < sStationCount) sIndex = index;
  if (sIndex < 0) sIndex = 0;
  if (sIndex >= sStationCount) return;
  // ★ 切台 = 登记请求 + 递增代际 + 唤醒常驻任务。
  //   不等待旧台退出、不创建任务：常驻任务会在下一轮唤醒时看到 sGen 变化，
  //   自己收尾当前台，然后取 sWantIndex 播放新台。多次连切只有最后一次生效。
  sAutoRetry = 0;                 // 用户主动切台：重置自动跳台计数
  sGen++;                         // 让正在播的旧台立即收尾
  sStopReq = true;
  sWantIndex = sIndex;
  sState = State::kBuffering;     // 立即冲掉 LCD 上的「错误」
  sStateSinceMs = 0;
  SavePrefs();
  if (sTask) xTaskNotifyGive(sTask);
  printf("[Radio] switch -> %d (gen=%lu)\n", sIndex, (unsigned long)sGen);
}

inline void Stop() {
  using namespace detail;
  // 用户主动停止：取消待播请求与自动跳台，否则常驻任务会把刚停的电台又打开。
  // ★ sGen 必须先递增：常驻任务取快照时靠它判断「期间有变更、本次作废」，
  //   放在最后会出现「按了停止、电台却又响一声」。
  sGen++;
  sWantIndex = -1;
  sAutoRetry = 0;
  sStopReq = true;
  sState = State::kIdle;        // 立即清除 kError，避免错误状态粘在 UI 上
  sTitle = "";
  sStateSinceMs = 0;
  if (sTask) xTaskNotifyGive(sTask);
  // 等它关掉 ES8311（BOOT 唤醒小智需要让出喇叭）。播放循环是非阻塞轮询，
  // 一个 tick 就能看到 sStopReq，所以 1.5 秒足够；不等也不会强杀任务。
  unsigned long t0 = millis();
  while (sPlayRun && millis() - t0 < 1500) vTaskDelay(pdMS_TO_TICKS(10));
}

inline void Next() {
  using namespace detail;
  if (sStationCount == 0) return;
  PlaySelected(((sIndex < 0 ? 0 : sIndex) + 1) % sStationCount);
}
inline void Prev() {
  using namespace detail;
  if (sStationCount == 0) return;
  PlaySelected(((sIndex < 0 ? 0 : sIndex) + sStationCount - 1) % sStationCount);
}
inline void Toggle() {
  if (GetState() == State::kPlaying || GetState() == State::kBuffering) Stop();
  else PlaySelected();
}
inline void SetVoiceBusy(bool busy) { detail::sVoiceBusy = busy; }
inline bool VoiceBusy() { return detail::sVoiceBusy; }
inline void SetVolume(int vol) {
  using namespace detail;
  sVolume = vol; if (sVolume < 0) sVolume = 0; if (sVolume > 100) sVolume = 100;
  SavePrefs();
}
inline State GetState() { return detail::sState; }
inline int AvailableCount() { return detail::sStationCount; }
inline bool IsScanned() { return detail::sScanned; }
inline int StationCount() { return detail::sStationCount; }
inline Station StationAt(int i) {
  if (i < 0 || i >= detail::sStationCount) return Station();
  return detail::sStations[i];
}
inline UiData Snapshot() {
  using namespace detail;
  UiData d;
  d.state = sState;
  d.index = sIndex;
  d.count = sStationCount;
  d.volume = sVolume;
  d.kbps = sKbps;
  d.title = sTitle;
  d.station_name = sStationName;
  d.voice_busy = sVoiceBusy;
  return d;
}

}  // namespace web_radio
