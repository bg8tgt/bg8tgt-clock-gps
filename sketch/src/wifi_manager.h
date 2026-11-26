#pragma once
// ============================================================================
// wifi_manager.h — WiFi 多配置 / 自动连接 / AP 配网（v1.2 科技风 + JSON API）
//   AP 页面：GET /  配网页 / GET /scan 扫描JSON / POST /save 连接JSON
//             GET /status 状态JSON / 其它路径 302 到 /
//   存储：NVS 命名空间 wifi_cfg（最多 3 组，新条目置顶）
// ============================================================================
#include <WiFi.h>
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPUpdateServer.h>
#include <Update.h>
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "lwip/netif.h"
#include "lwip/dns.h"      // v1.7.20：setDNS 后必须 dns_clear_cache()，否则旧 DNS 的 0.0.0.0 负缓存不失效

// ★ v1.7.12：WAN MTU 黑洞兑底。实测本网络出口丢弃满尺寸 TCP 段：
//   小体积 HTTP 页面（单小段）可达、~10KB 页面/流媒体正文/天气 API 全部卡死，
//   两家独立 CDN 同症状、同网 PC 同症状 → 判定出口链路（PPPoE/隧道）MTU<1500 且 ICMP「需要分片」被阻断。
//   lwIP 的 MSS 由 netif->mtu 推导：把 STA 接口 MTU 压到 1280（IPv6 最小 MTU，通用安全值），
//   后续所有新建 TCP 连接在 SYN 中通告 MSS=1240，服务器改用小段发送即能穿过窄链路。对正常网络仅轻微降低单包效率。
static void wifiWanMtuFixup(int mtu = 1280) {
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  void* impl = sta ? esp_netif_get_netif_impl(sta) : nullptr;
  if (impl) {
    struct netif* nif = (struct netif*)impl;
    if (nif->mtu != mtu) {
      nif->mtu = mtu;
      Serial.printf("[WiFi] WAN MTU workaround: if MTU->%d (MSS %d)\n", mtu, mtu - 40);
    }
  }
}
static int wifiStaMtu() {
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  void* impl = sta ? esp_netif_get_netif_impl(sta) : nullptr;
  return impl ? ((struct netif*)impl)->mtu : 0;
}

#define MAX_WIFI 3
#define AP_SSID "BG8TGT-Clock"
#define AP_PASS "12345678"
#define OTA_USER "admin"
#define OTA_PASS "bg8tgt"

void otaStop();

struct WiFiConfig {
  String ssid;
  String password;
};

WiFiConfig wifiList[MAX_WIFI];
int wifiCount = 0;
WebServer* apServer = nullptr;
DNSServer* dnsServer = nullptr;
HTTPUpdateServer apOtaUpdater;

// ---------------- 标题 ----------------
String clock_title = "BG8TGT";

void title_load() {
  Preferences prefs;
  prefs.begin("clock_cfg", true);
  clock_title = prefs.getString("title", "BG8TGT");
  prefs.end();
}

void title_save(const String& title) {
  clock_title = title;
  Preferences prefs;
  prefs.begin("clock_cfg", false);
  prefs.putString("title", title);
  prefs.end();
}

// ---------------- 存储 ----------------
void wifiLoad() {
  Preferences prefs;
  prefs.begin("wifi_cfg", true);
  wifiCount = prefs.getInt("count", 0);
  if (wifiCount > MAX_WIFI) wifiCount = MAX_WIFI;
  for (int i = 0; i < wifiCount; i++) {
    wifiList[i].ssid = prefs.getString(("ssid_" + String(i)).c_str(), "");
    wifiList[i].password = prefs.getString(("pass_" + String(i)).c_str(), "");
  }
  prefs.end();
  Serial.printf("[WiFi] loaded %d\n", wifiCount);
}

void wifiSave() {
  Preferences prefs;
  prefs.begin("wifi_cfg", false);
  prefs.putInt("count", wifiCount);
  for (int i = 0; i < wifiCount; i++) {
    prefs.putString(("ssid_" + String(i)).c_str(), wifiList[i].ssid);
    prefs.putString(("pass_" + String(i)).c_str(), wifiList[i].password);
  }
  prefs.end();
}

void wifiAdd(const String& ssid, const String& password) {
  for (int i = 0; i < wifiCount; i++) {
    if (wifiList[i].ssid == ssid) { wifiList[i].password = password; wifiSave(); return; }
  }
  if (wifiCount >= MAX_WIFI) wifiCount = MAX_WIFI - 1;
  for (int i = wifiCount; i > 0; i--) wifiList[i] = wifiList[i - 1];
  wifiList[0].ssid = ssid;
  wifiList[0].password = password;
  wifiCount++;
  wifiSave();
}

void wifiDelete(int index) {
  if (index < 0 || index >= wifiCount) return;
  for (int i = index; i < wifiCount - 1; i++) wifiList[i] = wifiList[i + 1];
  wifiCount--;
  wifiSave();
}

// ---------------- 连接 ----------------
bool wifiConnect(const String& ssid, const String& password, int timeoutSec = 15) {
  Serial.printf("[WiFi] connect %s\n", ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < timeoutSec * 2) {
    delay(500);
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setSleep(false);        // 每次重连后重设：AP 配网/断线重连路径不重设会回到 modem-sleep，拉流规律性卡顿（radio-esp32-kit 卡顿手册 #1）
    wifiWanMtuFixup();           // ★ v1.7.12：WAN 路径 MTU 黑洞兑底（见函数注释）
    // ★ v1.7.23：按用户要求改用本地 DNS（跟随 DHCP 下发的服务器），不再硬编码公共 DNS。
    //   实机证据（verify_v1723_live.txt）：设备开机 3.4h 后 srv0 从 119.29.29.29 变回
    //   61.166.150.123 —— DHCP 续租(T1/T2)会覆盖 setDNS 写的服务器槽，长期运行后硬编码
    //   公共 DNS 形同虚设，还制造"以为在用公共 DNS"的错觉。跟随 DHCP 反而行为可预期。
    //   域名解析统一走 radioDnsResolve()：本地网关 UDP 直查优先（绕开被污染的服务器槽）。
    //   仍清一次缓存：清掉本地 DNS 曾返回的 0.0.0.0 负缓存，强制重新解析。
    dns_clear_cache();
    Serial.printf("[WiFi] OK IP=%s DNS(local)=%s/%s cache cleared\n",
                  WiFi.localIP().toString().c_str(),
                  ipaddr_ntoa(dns_getserver(0)), ipaddr_ntoa(dns_getserver(1)));
    wifiAdd(ssid, password);
    return true;
  }
  WiFi.disconnect();
  return false;
}

bool wifiAutoConnect(int timeoutSec = 20) {
  if (wifiCount == 0) return false;
  for (int i = 0; i < wifiCount; i++) {
    if (wifiConnect(wifiList[i].ssid, wifiList[i].password, timeoutSec)) return true;
  }
  return false;
}

bool wifiBootInit() {
  wifiLoad();
  title_load();
  if (wifiCount > 0) return wifiAutoConnect(12);
  return false;
}

// ---------------- AP 配网 ----------------
void stopAPMode() {
  if (apServer) { apServer->stop(); delete apServer; apServer = nullptr; }
  if (dnsServer) { dnsServer->stop(); delete dnsServer; dnsServer = nullptr; }
  WiFi.softAPdisconnect(true);
}

static const char* AP_CSS =
  "<style>body{font-family:Consolas,Menlo,monospace;background:#04070f;color:#d6e8ff;margin:0;padding:16px}"
  ".w{max-width:520px;margin:0 auto}h1{font-size:18px;letter-spacing:3px;color:#00e5ff;margin:0 0 2px}"
  ".v{color:#5b7fa6;font-size:11px;letter-spacing:2px;margin-bottom:14px}"
  ".g{border:1px solid #16324a;border-radius:8px;padding:12px;margin-bottom:12px;background:#070d18}"
  "input{width:100%;box-sizing:border-box;padding:10px;margin:5px 0;background:#050a14;color:#d6e8ff;"
  "border:1px solid #16324a;border-radius:4px;font-family:inherit}"
  "button{width:100%;padding:12px;margin-top:8px;background:#00e5ff;color:#04070f;border:0;border-radius:5px;"
  "font-weight:bold;letter-spacing:2px;cursor:pointer}button.s{background:#00ffc8}"
  ".wifi{display:flex;justify-content:space-between;padding:9px;margin:5px 0;border:1px solid #16324a;"
  "border-radius:5px;cursor:pointer;font-size:13px}.wifi:hover{background:#0b1a2c}"
  ".rs{color:#00ffc8}.ms{color:#ff3d71}</style>";

void startAPMode() {
  WiFi.disconnect();
  delay(150);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.printf("[AP] %s IP %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  dnsServer = new DNSServer();
  dnsServer->start(53, "*", WiFi.softAPIP());

  apServer = new WebServer(80);

  apServer->on("/", []() {
    String h;
    h.reserve(1800);
    h += "<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'><title>BG8TGT Setup</title>";
    h += AP_CSS;
    h += "</head><body><div class='w'><h1>BG8TGT<span style='font-size:12px;color:#5b7fa6'> SETUP</span></h1>";
    h += "<div class='v'>AP: " AP_SSID " / " AP_PASS "</div>";
    h += "<div class='g'><input id='s' placeholder='WiFi SSID'><input id='p' type='password' placeholder='Password'>";
    h += "<button onclick='save()'>SAVE &amp; CONNECT</button>";
    h += "<button class='s' onclick='scan()'>SCAN</button></div>";
    h += "<div class='g' id='list'><div class='v'>tap SCAN to list networks</div></div>";
    h += R"JS(<script>
function setList(html){document.getElementById('list').innerHTML=html;}
function scan(){
  setList('scanning...');
  fetch('/scan').then(function(r){return r.json()}).then(function(list){
    var box=document.getElementById('list'); box.innerHTML='';
    if(!list.length){box.innerHTML='none';return;}
    list.forEach(function(x){
      var d=document.createElement('div');
      d.className='wifi';
      d.setAttribute('data-s', x.s);
      d.onclick=function(){document.getElementById('s').value=this.getAttribute('data-s');};
      d.innerHTML=x.s+'<span class="'+(x.r>-70?'rs':'ms')+'">'+x.r+'dB</span>';
      box.appendChild(d);
    });
  });
}
function save(){
  var s=document.getElementById('s').value, p=document.getElementById('p').value;
  if(!s){alert('SSID required');return;}
  setList('connecting...');
  fetch('/save',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'ssid='+encodeURIComponent(s)+'&password='+encodeURIComponent(p)})
  .then(function(r){return r.json()}).then(function(j){
    setList(j.ok ? 'CONNECTED '+j.ip : 'FAILED '+j.err);
  });
}
</script></div></body></html>)JS";
    apServer->send(200, "text/html; charset=utf-8", h);
  });

  apServer->on("/scan", []() {
    int n = WiFi.scanNetworks();
    String j = "[";
    j.reserve(700);
    for (int i = 0; i < n && i < 18; i++) {
      if (i) j += ",";
      String s = WiFi.SSID(i);
      s.replace("\\", "\\\\");
      s.replace("\"", "\\\"");
      j += "{\"s\":\"" + s + "\",\"r\":" + String(WiFi.RSSI(i)) +
           ",\"e\":" + String((int)WiFi.encryptionType(i)) + "}";
    }
    j += "]";
    WiFi.scanDelete();
    apServer->send(200, "application/json", j);
  });

  apServer->on("/save", HTTP_POST, []() {
    String ssid = apServer->arg("ssid");
    String pass = apServer->arg("password");
    if (ssid.length() == 0) { apServer->send(200, "application/json", "{\"ok\":false,\"err\":\"ssid\"}"); return; }
    WiFi.softAPdisconnect(true);
    delay(150);
    bool ok = wifiConnect(ssid, pass, 18);
    if (ok) {
      apServer->send(200, "application/json",
                     "{\"ok\":true,\"ip\":\"" + WiFi.localIP().toString() + "\"}");
    } else {
      // 失败：恢复热点等待重试（不重建服务器，避免泄漏）
      WiFi.mode(WIFI_AP);
      WiFi.softAP(AP_SSID, AP_PASS);
      if (dnsServer) { dnsServer->stop(); dnsServer->start(53, "*", WiFi.softAPIP()); }
      apServer->send(200, "application/json", "{\"ok\":false,\"err\":\"connect\"}");
    }
  });

  apServer->on("/status", []() {
    String j = "{\"connected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false");
    j += ",\"ip\":\"" + (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("-")) + "\"";
    j += ",\"saved\":" + String(wifiCount) + "}";
    apServer->send(200, "application/json", j);
  });

  apServer->onNotFound([]() {
    apServer->sendHeader("Location", "/", true);
    apServer->send(302, "text/plain", "");
  });

  apOtaUpdater.setup(apServer, "/update", OTA_USER, OTA_PASS);
  apServer->begin();
}

bool handleAPWebServer() {
  if (WiFi.status() == WL_CONNECTED) return true;
  if (!apServer || !dnsServer) return false;
  dnsServer->processNextRequest();
  apServer->handleClient();
  return false;
}
