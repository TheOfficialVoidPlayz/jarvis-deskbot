#pragma once
// Portable multi-Wi-Fi failover, NVS extra networks, Jarvis-Setup captive portal,
// and auto / manual offline. secrets.h still only needs WIFI_SSID_S / WIFI_PASS_S.
// Optional WIFI_SSID_2_S / WIFI_PASS_2_S (phone hotspot) default to empty.
// Two extra SSIDs can be saved from the setup AP without reflashing.
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <time.h>
#include "secrets.h"
#include "keys.h"
#include "govee.h"

#ifndef WIFI_SSID_S
#define WIFI_SSID_S ""
#endif
#ifndef WIFI_PASS_S
#define WIFI_PASS_S ""
#endif
#ifndef WIFI_SSID_2_S
#define WIFI_SSID_2_S ""
#endif
#ifndef WIFI_PASS_2_S
#define WIFI_PASS_2_S ""
#endif

namespace wifi_mgr {

static constexpr uint32_t BOOT_BUDGET_MS = 12000;
static constexpr uint32_t FAILOVER_BUDGET_MS = 10000;
static constexpr uint32_t CHECK_BUDGET_MS = 8000;
static constexpr uint32_t OFFLINE_CHECK_MS = 60000;
static constexpr uint8_t NVS_SLOTS = 2;
static constexpr uint8_t KNOWN_MAX = 4;   // home + hotspot + 2 NVS
static const char *AP_SSID = "Jarvis-Setup";
static const char *AP_IP = "192.168.4.1";
static const char *NVS_NS = "jwifi";

enum Event : uint8_t { EV_NONE = 0, EV_OFFLINE, EV_ONLINE, EV_RADIO_OFF, EV_SETUP };

struct Known {
  char ssid[33];
  char pass[65];
};

static Known known[KNOWN_MAX];
static uint8_t knownN = 0;
static Preferences prefs;
static bool prefsOk = false;
static bool ntpStarted = false;
static bool bootDone = false;
static volatile bool autoOffline = false;
static volatile bool manualOffline = false;
static volatile bool portalOn = false;
static volatile bool portalWant = false;
static volatile bool portalCancel = false;
static volatile bool manualWant = false;
static volatile bool manualEnable = false;
static volatile bool reconnectNow = false;
static volatile bool savedWant = false;
static char savedSsid[33] = "";
static char savedPass[65] = "";
static uint32_t lastCheckMs = 0;
static uint32_t lastScanMs = 0;
static bool wasConnected = false;
static volatile uint8_t pendingEv = EV_NONE;
static char scanSsid[12][33];
static int scanRssi[12];
static uint8_t scanN = 0;
static WebServer http(80);
static DNSServer dns;
static bool httpStarted = false;

static void copyCred(char *dst, size_t cap, const char *src) {
  if (!src) { dst[0] = 0; return; }
  strlcpy(dst, src, cap);
}

static bool ssidEq(const char *a, const char *b) {
  return a && b && a[0] && !strcmp(a, b);
}

static void addKnown(const char *ssid, const char *pass) {
  if (!ssid || !ssid[0] || knownN >= KNOWN_MAX) return;
  for (uint8_t i = 0; i < knownN; i++) if (ssidEq(known[i].ssid, ssid)) {
    copyCred(known[i].pass, sizeof(known[i].pass), pass ? pass : "");
    return;
  }
  copyCred(known[knownN].ssid, sizeof(known[knownN].ssid), ssid);
  copyCred(known[knownN].pass, sizeof(known[knownN].pass), pass ? pass : "");
  knownN++;
}

static void loadNvs() {
  knownN = 0;
  addKnown(WIFI_SSID_S, WIFI_PASS_S);
  addKnown(WIFI_SSID_2_S, WIFI_PASS_2_S);
  if (!prefsOk) return;
  for (uint8_t i = 0; i < NVS_SLOTS; i++) {
    char ks[8], kp[8], ssid[33] = "", pass[65] = "";
    snprintf(ks, sizeof(ks), "s%u", (unsigned)i);
    snprintf(kp, sizeof(kp), "p%u", (unsigned)i);
    String s = prefs.getString(ks, "");
    String p = prefs.getString(kp, "");
    if (s.length()) {
      copyCred(ssid, sizeof(ssid), s.c_str());
      copyCred(pass, sizeof(pass), p.c_str());
      addKnown(ssid, pass);
    }
  }
}

static bool saveNvsSlot(const char *ssid, const char *pass) {
  if (!prefsOk || !ssid || !ssid[0]) return false;
  int match = -1, empty = -1;
  char slotSsid[NVS_SLOTS][33];
  for (uint8_t i = 0; i < NVS_SLOTS; i++) {
    char ks[8]; snprintf(ks, sizeof(ks), "s%u", (unsigned)i);
    String s = prefs.getString(ks, "");
    copyCred(slotSsid[i], sizeof(slotSsid[i]), s.c_str());
    if (ssidEq(slotSsid[i], ssid)) match = (int)i;
    else if (!slotSsid[i][0] && empty < 0) empty = (int)i;
  }
  int slot = match >= 0 ? match : (empty >= 0 ? empty : 0);
  char ks[8], kp[8];
  snprintf(ks, sizeof(ks), "s%u", (unsigned)slot);
  snprintf(kp, sizeof(kp), "p%u", (unsigned)slot);
  prefs.putString(ks, ssid);
  prefs.putString(kp, pass ? pass : "");
  loadNvs();
  Serial.printf("wifi: saved extra network in NVS slot %d (SSID not logged)\n", slot);
  return true;
}

static void noteEvent(uint8_t ev) { pendingEv = ev; }

static uint8_t takeEvent() {
  uint8_t e = pendingEv;
  pendingEv = EV_NONE;
  return e;
}

static bool connected() { return WiFi.status() == WL_CONNECTED; }
static bool radioIsOff() { return manualOffline; }
static bool inAutoOffline() { return autoOffline && !manualOffline && !portalOn; }
static bool portalActive() { return portalOn; }
static bool bootFinished() { return bootDone; }
static bool online() { return connected() && !manualOffline; }

static const char *clockStatus() {
  if (portalOn) return "SETUP AP";
  if (manualOffline) return "OFFLINE - RADIO OFF";
  if (autoOffline || (!connected() && bootDone)) return "OFFLINE";
  if (!connected()) return "WIFI";
  return "ONLINE";
}

static void startNtp() {
  if (ntpStarted) return;
  configTzTime("CST6CDT,M3.2.0,M11.1.0", "pool.ntp.org", "time.google.com");
  ntpStarted = true;
}

static void staMode() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);
}

static bool waitConnected(uint32_t budgetMs) {
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < budgetMs) {
    if (portalWant || portalCancel || manualWant) return false;
    delay(40);
  }
  return WiFi.status() == WL_CONNECTED;
}

static int findKnown(const char *ssid) {
  for (uint8_t i = 0; i < knownN; i++) if (ssidEq(known[i].ssid, ssid)) return (int)i;
  return -1;
}

static void cacheScan(int n) {
  scanN = 0;
  if (n <= 0) { lastScanMs = millis(); return; }
  // Keep the strongest unique SSIDs for the setup page.
  for (int i = 0; i < n && scanN < 12; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    int rssi = WiFi.RSSI(i);
    int dup = -1;
    for (uint8_t k = 0; k < scanN; k++) if (s == scanSsid[k]) { dup = (int)k; break; }
    if (dup >= 0) { if (rssi > scanRssi[dup]) scanRssi[dup] = rssi; continue; }
    copyCred(scanSsid[scanN], sizeof(scanSsid[scanN]), s.c_str());
    scanRssi[scanN] = rssi;
    scanN++;
  }
  for (uint8_t a = 0; a < scanN; a++)
    for (uint8_t b = a + 1; b < scanN; b++)
      if (scanRssi[b] > scanRssi[a]) {
        int tr = scanRssi[a]; scanRssi[a] = scanRssi[b]; scanRssi[b] = tr;
        char tmp[33]; memcpy(tmp, scanSsid[a], 33); memcpy(scanSsid[a], scanSsid[b], 33); memcpy(scanSsid[b], tmp, 33);
      }
  lastScanMs = millis();
}

static int scanNow() {
  int n = WiFi.scanNetworks(false, false);
  cacheScan(n);
  WiFi.scanDelete();
  return n;
}

static bool beginKnown(int idx, uint32_t budgetMs) {
  if (idx < 0 || idx >= knownN || !budgetMs) return false;
  Serial.printf("wifi: trying known network %d rssi wait %lu ms\n", idx, (unsigned long)budgetMs);
  WiFi.disconnect(false, false);
  delay(20);
  WiFi.begin(known[idx].ssid, known[idx].pass);
  return waitConnected(budgetMs);
}

// Scan 2.4 GHz, join the strongest known SSID, then fall back to trying stored credentials
// in order (covers hidden home APs). Bounded by budgetMs so boot never hangs.
static bool tryConnect(uint32_t budgetMs) {
  if (manualOffline || portalOn) return false;
  if (connected()) { startNtp(); return true; }
  if (!knownN) return false;
  uint32_t t0 = millis();
  staMode();
  uint32_t left = budgetMs;
  int n = scanNow();
  int best = -1, bestRssi = -127;
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      int k = findKnown(s.c_str());
      if (k < 0) continue;
      int rssi = WiFi.RSSI(i);
      if (best < 0 || rssi > bestRssi) { best = k; bestRssi = rssi; }
    }
  }
  left = budgetMs - (millis() - t0);
  if (best >= 0 && left > 800) {
    uint32_t slice = left > 7000 ? 7000 : left;
    if (beginKnown(best, slice)) {
      startNtp();
      Serial.printf("wifi: connected rssi=%d dBm ch=%d\n", (int)WiFi.RSSI(), (int)WiFi.channel());
      return true;
    }
  }
  for (uint8_t i = 0; i < knownN; i++) {
    if ((int)i == best) continue;
    left = budgetMs - (millis() - t0);
    if (left < 900) break;
    uint32_t slice = left > 4000 ? 4000 : left;
    if (beginKnown((int)i, slice)) {
      startNtp();
      Serial.printf("wifi: connected rssi=%d dBm ch=%d\n", (int)WiFi.RSSI(), (int)WiFi.channel());
      return true;
    }
  }
  Serial.println("wifi: no known network joined");
  return connected();
}

static void enterAutoOffline() {
  if (manualOffline || portalOn) return;
  bool first = !autoOffline;
  autoOffline = true;
  lastCheckMs = millis();
  if (first) {
    Serial.println("wifi: auto-offline (no known network)");
    noteEvent(EV_OFFLINE);
  }
}

static void leaveOfflineIfUp() {
  if (!connected()) return;
  bool wasOff = autoOffline || !wasConnected;
  autoOffline = false;
  startNtp();
  if (wasOff && bootDone) {
    Serial.println("wifi: back online");
    noteEvent(EV_ONLINE);
  }
}

static void htmlEsc(String &o, const char *s) {
  for (; s && *s; s++) {
    char c = *s;
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
}

static void sendPortalPage(const char *note) {
  String h; h.reserve(4200);
  h += F("<!DOCTYPE html><html><head><meta charset=utf-8>"
         "<meta name=viewport content='width=device-width,initial-scale=1'>"
         "<title>Jarvis Setup</title><style>"
         "body{font-family:sans-serif;background:#071016;color:#d7f7ff;margin:24px;}"
         "h1{color:#00e5ff;font-size:22px;margin:0 0 8px}"
         "h2{color:#00e5ff;font-size:18px;margin:28px 0 8px}"
         "p{color:#8fb4be;line-height:1.4}"
         "label{display:block;margin:12px 0 4px;color:#00e5ff}"
         "input,select,button{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;"
         "border:1px solid #1b4a55;background:#0c1c24;color:#e8fbff;font-size:16px}"
         "button{margin-top:16px;background:#00e5ff;color:#041016;font-weight:700;border:0}"
         ".n{color:#ffd27a}</style></head><body>"
         "<h1>Jarvis Setup</h1>"
         "<p>Pick a nearby network or type a phone hotspot. Saved networks stay on the deskbot.</p>");
  if (note && note[0]) { h += F("<p class=n>"); htmlEsc(h, note); h += F("</p>"); }
  h += F("<form method=POST action=/save><label>Nearby</label><select name=pick onchange=\"document.getElementById('ssid').value=this.value\">"
         "<option value=''>Type SSID below</option>");
  for (uint8_t i = 0; i < scanN; i++) {
    h += F("<option value=\""); htmlEsc(h, scanSsid[i]); h += F("\">");
    htmlEsc(h, scanSsid[i]);
    h += F(" ("); h += String(scanRssi[i]); h += F(" dBm)</option>");
  }
  h += F("</select><label>SSID</label><input id=ssid name=ssid maxlength=32 required>"
         "<label>Password</label><input name=pass type=password maxlength=63>"
         "<button type=submit>Save and connect</button></form>"
         "<h2>Keys and Jarvis bridge</h2>"
         "<p>Paste a Govee API key and the main Jarvis webhook. Saved keys stay in NVS across firmware flashes. Leave a field blank to keep the current value. Secrets are never shown back.</p>"
         "<form method=POST action=/keys>");
  h += F("<label>Govee API Key</label><input name=govee_key type=password maxlength=95 autocomplete=off placeholder=\"");
  h += keys::goveeSaved() ? F("Configured (leave blank to keep)") : F("Paste Govee API key");
  h += F("\"><label>Jarvis Bridge Webhook URL</label><input name=summary_url type=password maxlength=191 autocomplete=off placeholder=\"");
  h += keys::urlSaved() ? F("Configured (leave blank to keep)") : F("https://...");
  h += F("\"><label>Jarvis Bridge Webhook Key</label><input name=summary_key type=password maxlength=127 autocomplete=off placeholder=\"");
  h += keys::keySaved() ? F("Configured (leave blank to keep)") : F("Bearer token");
  h += F("\"><button type=submit>Save keys</button></form>"
         "<p>Open http://192.168.4.1 if this page did not appear on its own.</p>"
         "</body></html>");
  http.send(200, "text/html", h);
}

static void handleRoot() {
  if (millis() - lastScanMs > 15000) scanNow();
  sendPortalPage("");
}
static void handleSave() {
  String ssid = http.arg("ssid");
  String pass = http.arg("pass");
  ssid.trim();
  if (!ssid.length() || ssid.length() > 32) { sendPortalPage("SSID must be 1 to 32 characters."); return; }
  copyCred(savedSsid, sizeof(savedSsid), ssid.c_str());
  copyCred(savedPass, sizeof(savedPass), pass.c_str());
  saveNvsSlot(savedSsid, savedPass);
  savedWant = true;
  http.send(200, "text/html",
            F("<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
              "<title>Saved</title></head><body style='font-family:sans-serif;background:#071016;color:#d7f7ff;margin:24px'>"
              "<h1 style='color:#00e5ff'>Saved</h1><p>Jarvis is joining that network now. You can close this page.</p>"
              "</body></html>"));
}
static void handleKeys() {
  String govee = http.arg("govee_key");
  String url = http.arg("summary_url");
  String key = http.arg("summary_key");
  govee.trim(); url.trim(); key.trim();
  if (url.length() && !url.startsWith("https://")) {
    sendPortalPage("Bridge URL must start with https://");
    return;
  }
  bool any = keys::savePortal(govee, url, key);
  if (any) govee::requestDiscover();
  sendPortalPage(any ? "Keys saved. Leave a field blank later to keep it." : "No new key values were entered.");
}
static void handleRedirect() {
  http.sendHeader("Location", "http://192.168.4.1/", true);
  http.send(302, "text/plain", "");
}

static void startHttp() {
  if (httpStarted) return;
  http.on("/", HTTP_GET, handleRoot);
  http.on("/save", HTTP_POST, handleSave);
  http.on("/keys", HTTP_POST, handleKeys);
  http.on("/generate_204", HTTP_GET, handleRedirect);
  http.on("/gen_204", HTTP_GET, handleRedirect);
  http.on("/hotspot-detect.html", HTTP_GET, handleRedirect);
  http.on("/library/test/success.html", HTTP_GET, handleRedirect);
  http.on("/connecttest.txt", HTTP_GET, handleRedirect);
  http.on("/ncsi.txt", HTTP_GET, handleRedirect);
  http.on("/canonical.html", HTTP_GET, handleRedirect);
  http.on("/success.txt", HTTP_GET, handleRedirect);
  http.on("/fwlink", HTTP_GET, handleRedirect);
  http.onNotFound(handleRedirect);
  http.begin();
  httpStarted = true;
}

static void stopPortalRadio() {
  dns.stop();
  http.stop();
  httpStarted = false;
  WiFi.softAPdisconnect(true);
  portalOn = false;
}

static void startPortalNow() {
  portalCancel = false;
  savedWant = false;
  if (manualOffline) {
    manualOffline = false;
  }
  autoOffline = false;
  WiFi.persistent(false);
  WiFi.disconnect(true, false);
  delay(40);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.softAP(AP_SSID);   // open AP for phone setup
  delay(80);
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", WiFi.softAPIP());
  startHttp();
  scanNow();
  portalOn = true;
  noteEvent(EV_SETUP);
  Serial.println("wifi: setup AP Jarvis-Setup at 192.168.4.1");
}

static void finishSavedJoin() {
  savedWant = false;
  stopPortalRadio();
  staMode();
  addKnown(savedSsid, savedPass);
  Serial.println("wifi: joining network saved from setup AP");
  uint32_t t0 = millis();
  WiFi.begin(savedSsid, savedPass);
  waitConnected(8000);
  if (!connected()) {
    uint32_t used = millis() - t0;
    uint32_t left = used < FAILOVER_BUDGET_MS ? (FAILOVER_BUDGET_MS - used) : 4000;
    tryConnect(left);
  }
  if (connected()) {
    wasConnected = true;
    autoOffline = false;
    startNtp();
    noteEvent(EV_ONLINE);
    Serial.printf("wifi: connected rssi=%d dBm ch=%d\n", (int)WiFi.RSSI(), (int)WiFi.channel());
  } else enterAutoOffline();
}

static void applyManual(bool on) {
  if (on) {
    if (portalOn) stopPortalRadio();
    if (connected()) WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
    manualOffline = true;
    autoOffline = false;
    wasConnected = false;
    noteEvent(EV_RADIO_OFF);
    Serial.println("wifi: manual offline, radio off");
  } else {
    manualOffline = false;
    reconnectNow = true;
    staMode();
    Serial.println("wifi: leaving manual offline");
  }
}

static void requestPortal() { portalWant = true; }
static void requestPortalCancel() { portalCancel = true; }
static void requestManualOffline(bool on) { manualEnable = on; manualWant = true; }
static void toggleManualOffline() { requestManualOffline(!manualOffline); }

static void begin() {
  prefsOk = prefs.begin(NVS_NS, false);
  if (!prefsOk) Serial.println("wifi: NVS open failed, using secrets.h only");
  loadNvs();
  Serial.printf("wifi: %u known network(s) loaded\n", (unsigned)knownN);
}

static void bootConnect() {
  staMode();
  bool ok = tryConnect(BOOT_BUDGET_MS);
  bootDone = true;
  wasConnected = ok;
  if (ok) {
    autoOffline = false;
    startNtp();
    Serial.printf("wifi: boot connected rssi=%d dBm\n", (int)WiFi.RSSI());
  } else enterAutoOffline();
}

// Called from the voice task. Portal HTTP/DNS run here so the render loop never scans.
static void service() {
  if (manualWant) {
    manualWant = false;
    applyManual(manualEnable);
  }
  if (portalWant) {
    portalWant = false;
    startPortalNow();
  }
  if (portalOn) {
    dns.processNextRequest();
    http.handleClient();
    if (savedWant) { finishSavedJoin(); return; }
    if (portalCancel) {
      portalCancel = false;
      stopPortalRadio();
      staMode();
      Serial.println("wifi: setup AP cancelled");
      if (!tryConnect(FAILOVER_BUDGET_MS)) enterAutoOffline();
      else { wasConnected = true; leaveOfflineIfUp(); }
    }
    return;
  }
  portalCancel = false;
  if (manualOffline) return;

  if (connected()) {
    if (!wasConnected) leaveOfflineIfUp();
    wasConnected = true;
    autoOffline = false;
    return;
  }

  if (wasConnected) {
    wasConnected = false;
    Serial.println("wifi: link dropped, scanning known networks");
    if (tryConnect(FAILOVER_BUDGET_MS)) { wasConnected = true; leaveOfflineIfUp(); }
    else enterAutoOffline();
    return;
  }

  if (!bootDone) return;

  uint32_t now = millis();
  if (reconnectNow || (autoOffline && now - lastCheckMs >= OFFLINE_CHECK_MS)) {
    reconnectNow = false;
    lastCheckMs = now;
    Serial.println("wifi: background check for known networks");
    if (tryConnect(CHECK_BUDGET_MS)) { wasConnected = true; leaveOfflineIfUp(); }
    else enterAutoOffline();
  }
}

}  // namespace wifi_mgr
