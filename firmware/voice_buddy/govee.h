#pragma once
// Direct Govee Open API client. Device list is cached in RAM so named voice
// commands skip discovery. HTTPS runs on a background task so the websocket
// keeps streaming while Jarvis waits for the control result.
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <string.h>
#include <strings.h>
#include "keys.h"

namespace govee {

static constexpr uint8_t MAX_DEV = 12;
static constexpr uint8_t CAP_POWER = 1;
static constexpr uint8_t CAP_BRIGHT = 2;
static constexpr uint8_t CAP_RGB = 4;
static constexpr uint8_t CAP_CT = 8;
static const char *HOST = "openapi.api.govee.com";
static const char *PATH_LIST = "/router/api/v1/user/devices";
static const char *PATH_CTRL = "/router/api/v1/device/control";
static const char *NO_KEY =
  "No Govee API key is configured yet. In the Govee Home app open Profile, then Settings, "
  "then Apply for API Key. Paste that free key into Jarvis-Setup at 192.168.4.1, or into "
  "secrets.h as GOVEE_API_KEY_S, then ask again.";

enum JobKind : uint8_t { JOB_NONE = 0, JOB_LIST, JOB_POWER, JOB_BRIGHT, JOB_COLOR, JOB_DISCOVER };

struct Device {
  char sku[16];
  char id[28];
  char name[40];
  uint8_t caps;
};

struct Job {
  JobKind kind;
  bool on;
  int percent;
  uint32_t rgb;
  int kelvin;          // >0 means use colorTemperatureK
  char device[40];
  char color[24];
};

static Device cache[MAX_DEV];
static uint8_t cacheN = 0;
static uint32_t cacheAt = 0;
static QueueHandle_t q = nullptr;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static char result[768] = "";
static volatile bool busy = false;
static volatile bool discoverWant = false;

static void setResult(const char *s) {
  portENTER_CRITICAL(&mux);
  strlcpy(result, s ? s : "", sizeof(result));
  portEXIT_CRITICAL(&mux);
}

static void jesc(String &o, const char *s) {
  for (; s && *s; s++) {
    char ch = *s;
    if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
    else if ((uint8_t)ch < 0x20) o += ' ';
    else o += ch;
  }
}

static void makeUuid(char *out, size_t cap) {
  uint32_t a = esp_random(), b = esp_random(), c = esp_random(), d = esp_random();
  snprintf(out, cap, "%08lx-%04lx-4%03lx-%04lx-%08lx%04lx",
           (unsigned long)a,
           (unsigned long)((b >> 16) & 0xffff),
           (unsigned long)(b & 0x0fff),
           (unsigned long)(((c >> 16) & 0x3fff) | 0x8000),
           (unsigned long)c,
           (unsigned long)(d & 0xffff));
}

static const char *findKey(const char *s, const char *key, const char *from) {
  char pat[40];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(from ? from : s, pat);
  if (!p) return nullptr;
  p += strlen(pat);
  while (*p == ' ' || *p == ':') p++;
  return p;
}

static bool jsonStr(const char *from, const char *limit, const char *key, char *out, size_t cap) {
  out[0] = 0;
  const char *p = findKey(from, key, from);
  if (!p || (limit && p >= limit) || *p != '"') return false;
  p++;
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < cap) {
    if (*p == '\\' && p[1]) p++;
    out[n++] = *p++;
  }
  out[n] = 0;
  return n > 0;
}

static bool hasInstance(const char *from, const char *limit, const char *inst) {
  char pat[48];
  snprintf(pat, sizeof(pat), "\"instance\"");
  const char *p = from;
  while (p && (!limit || p < limit)) {
    p = strstr(p, pat);
    if (!p || (limit && p >= limit)) return false;
    const char *v = p + strlen(pat);
    while (*v == ' ' || *v == ':') v++;
    if (*v == '"') {
      v++;
      size_t n = strlen(inst);
      if (!strncmp(v, inst, n) && v[n] == '"') return true;
    }
    p += 10;
  }
  return false;
}

static void lowerCopy(char *dst, size_t cap, const char *src) {
  size_t n = 0;
  while (src && *src && n + 1 < cap) {
    char c = *src++;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    dst[n++] = c;
  }
  dst[n] = 0;
}

static bool isAllToken(const char *q) {
  return !strcmp(q, "all") || !strcmp(q, "everything") || !strcmp(q, "lights") ||
         !strcmp(q, "light") || !strcmp(q, "lamps") || !strcmp(q, "lamp") ||
         !strcmp(q, "plugs") || !strcmp(q, "plug") || !strcmp(q, "devices");
}

static bool nameMatch(const Device &d, const char *q) {
  if (!q || !q[0] || isAllToken(q)) return true;
  char name[40], sku[16], id[28];
  lowerCopy(name, sizeof(name), d.name);
  lowerCopy(sku, sizeof(sku), d.sku);
  lowerCopy(id, sizeof(id), d.id);
  if (strstr(name, q) || strstr(sku, q) || strstr(id, q)) return true;
  if (strstr(q, name) && name[0]) return true;
  return false;
}

static int parseDevices(const char *js) {
  cacheN = 0;
  if (!js) return 0;
  const char *p = js;
  while (cacheN < MAX_DEV) {
    const char *skuP = strstr(p, "\"sku\"");
    if (!skuP) break;
    const char *next = strstr(skuP + 5, "\"sku\"");
    Device d = {};
    jsonStr(skuP, next, "sku", d.sku, sizeof(d.sku));
    jsonStr(skuP, next, "device", d.id, sizeof(d.id));
    if (!jsonStr(skuP, next, "deviceName", d.name, sizeof(d.name)))
      strlcpy(d.name, d.sku[0] ? d.sku : "Govee", sizeof(d.name));
    if (hasInstance(skuP, next, "powerSwitch")) d.caps |= CAP_POWER;
    if (hasInstance(skuP, next, "brightness")) d.caps |= CAP_BRIGHT;
    if (hasInstance(skuP, next, "colorRgb")) d.caps |= CAP_RGB;
    if (hasInstance(skuP, next, "colorTemperatureK")) d.caps |= CAP_CT;
    if (d.sku[0] && d.id[0]) cache[cacheN++] = d;
    if (!next) break;
    p = next;
  }
  cacheAt = millis();
  return cacheN;
}

static int httpJson(const char *method, const char *path, const char *body, String &resp) {
  resp = "";
  if (WiFi.status() != WL_CONNECTED) return -10;
  const char *key = keys::goveeKey();
  if (!key[0]) return -11;
  NetworkClientSecure tls;
  tls.setInsecure();
  tls.setHandshakeTimeout(12);
  tls.setTimeout(12);
  HTTPClient http;
  http.setTimeout(12000);
  http.setReuse(false);
  String url = String("https://") + HOST + path;
  if (!http.begin(tls, url)) return -1;
  http.addHeader("Govee-API-Key", key);
  http.addHeader("Content-Type", "application/json");
  int code = 0;
  if (!strcmp(method, "GET")) code = http.GET();
  else code = http.POST((uint8_t *)body, body ? strlen(body) : 0);
  if (code > 0) resp = http.getString();
  http.end();
  tls.stop();
  return code;
}

static bool discoverNow() {
  if (!keys::goveeConfigured()) return false;
  String resp;
  int code = httpJson("GET", PATH_LIST, nullptr, resp);
  Serial.printf("govee: list HTTP %d, %u bytes\n", code, (unsigned)resp.length());
  if (code != 200) return false;
  int n = parseDevices(resp.c_str());
  Serial.printf("govee: cached %d device(s)\n", n);
  return n > 0;
}

static bool ensureCache() {
  if (cacheN && millis() - cacheAt < 10UL * 60UL * 1000UL) return true;
  return discoverNow();
}

static bool controlOne(const Device &d, const char *type, const char *inst, int value) {
  char uuid[48];
  makeUuid(uuid, sizeof(uuid));
  String body;
  body.reserve(280);
  body += "{\"requestId\":\""; body += uuid; body += "\",\"payload\":{\"sku\":\"";
  jesc(body, d.sku); body += "\",\"device\":\""; jesc(body, d.id);
  body += "\",\"capability\":{\"type\":\""; body += type;
  body += "\",\"instance\":\""; body += inst;
  body += "\",\"value\":"; body += String(value); body += "}}}";
  String resp;
  int code = httpJson("POST", PATH_CTRL, body.c_str(), resp);
  bool ok = (code == 200) && (resp.indexOf("\"success\":true") >= 0 || resp.indexOf("\"code\":200") >= 0 || resp.length() == 0);
  if (code == 200 && resp.indexOf("\"success\":false") >= 0) ok = false;
  Serial.printf("govee: control %s %s=%d -> HTTP %d %s\n", d.name, inst, value, code, ok ? "ok" : "fail");
  return ok;
}

static bool parseColor(const char *in, uint32_t &rgb, int &kelvin, char *label, size_t cap) {
  rgb = 0; kelvin = 0; label[0] = 0;
  if (!in) return false;
  while (*in == ' ') in++;
  char q[28];
  lowerCopy(q, sizeof(q), in);
  strlcpy(label, in, cap);
  if (q[0] == '#') {
    const char *h = q + 1;
    if (strlen(h) == 6) {
      rgb = (uint32_t)strtoul(h, nullptr, 16);
      return true;
    }
    return false;
  }
  if (!strcmp(q, "warm white") || !strcmp(q, "warm") || !strcmp(q, "warmwhite")) {
    kelvin = 2700; strlcpy(label, "warm white", cap); return true;
  }
  if (!strcmp(q, "cool white") || !strcmp(q, "cool") || !strcmp(q, "coolwhite") || !strcmp(q, "daylight")) {
    kelvin = 6500; strlcpy(label, "cool white", cap); return true;
  }
  struct Named { const char *n; uint32_t v; };
  static const Named NAMED[] = {
    {"red", 0xFF0000}, {"blue", 0x0000FF}, {"cyan", 0x00E5FF}, {"gold", 0xFFD700},
    {"purple", 0xA020F0}, {"green", 0x00FF00}, {"orange", 0xFF7A00}, {"pink", 0xFF4FA3},
    {"white", 0xFFFFFF}, {"yellow", 0xFFE14A}, {"magenta", 0xFF00AA},
  };
  for (unsigned i = 0; i < sizeof(NAMED) / sizeof(NAMED[0]); i++) {
    if (!strcmp(q, NAMED[i].n)) { rgb = NAMED[i].v; strlcpy(label, NAMED[i].n, cap); return true; }
  }
  return false;
}

static void fillList(String &out) {
  out = "{\"ok\":true,\"count\":";
  out += String((int)cacheN);
  out += ",\"devices\":[";
  for (uint8_t i = 0; i < cacheN; i++) {
    if (i) out += ',';
    out += '"';
    jesc(out, cache[i].name);
    out += '"';
  }
  out += "]}";
}

static void runJob(const Job &job) {
  String out;
  if (!keys::goveeConfigured()) {
    out = "{\"ok\":false,\"status\":\"not_configured\",\"note\":\"";
    jesc(out, NO_KEY);
    out += "\"}";
    setResult(out.c_str());
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    setResult("{\"ok\":false,\"error\":\"Wi-Fi is offline, so Govee cannot be reached.\"}");
    return;
  }
  if (job.kind == JOB_DISCOVER) {
    discoverNow();
    setResult("{\"ok\":true}");
    return;
  }
  if (!ensureCache()) {
    setResult("{\"ok\":false,\"error\":\"Could not load Govee devices. Check the API key and Wi-Fi.\"}");
    return;
  }
  if (job.kind == JOB_LIST) {
    fillList(out);
    setResult(out.c_str());
    return;
  }

  char q[40];
  lowerCopy(q, sizeof(q), job.device[0] ? job.device : "all");
  uint8_t hit[MAX_DEV];
  uint8_t nHit = 0;
  for (uint8_t i = 0; i < cacheN; i++) {
    if (!nameMatch(cache[i], q)) continue;
    if (job.kind == JOB_POWER && !(cache[i].caps & CAP_POWER) && cache[i].caps) continue;
    if (job.kind == JOB_BRIGHT && !(cache[i].caps & CAP_BRIGHT) && cache[i].caps) continue;
    if (job.kind == JOB_COLOR && !(cache[i].caps & (CAP_RGB | CAP_CT)) && cache[i].caps) continue;
    hit[nHit++] = i;
  }
  if (!nHit) {
    out = "{\"ok\":false,\"error\":\"No Govee device matched that name.\",\"devices\":[";
    for (uint8_t i = 0; i < cacheN; i++) {
      if (i) out += ',';
      out += '"'; jesc(out, cache[i].name); out += '"';
    }
    out += "]}";
    setResult(out.c_str());
    return;
  }

  int okN = 0;
  for (uint8_t h = 0; h < nHit; h++) {
    const Device &d = cache[hit[h]];
    bool ok = false;
    if (job.kind == JOB_POWER) {
      ok = controlOne(d, "devices.capabilities.on_off", "powerSwitch", job.on ? 1 : 0);
    } else if (job.kind == JOB_BRIGHT) {
      int pct = job.percent;
      if (pct < 1) pct = 1;
      if (pct > 100) pct = 100;
      ok = controlOne(d, "devices.capabilities.range", "brightness", pct);
    } else if (job.kind == JOB_COLOR) {
      if (job.kelvin > 0 && (d.caps & CAP_CT))
        ok = controlOne(d, "devices.capabilities.color_setting", "colorTemperatureK", job.kelvin);
      else if (d.caps & CAP_RGB)
        ok = controlOne(d, "devices.capabilities.color_setting", "colorRgb", (int)job.rgb);
      else if (d.caps & CAP_CT)
        ok = controlOne(d, "devices.capabilities.color_setting", "colorTemperatureK", job.kelvin > 0 ? job.kelvin : 4000);
    }
    if (ok) okN++;
    delay(80);   // stay under the per-device control rate limit
  }
  out = "{\"ok\":";
  out += okN ? "true" : "false";
  out += ",\"matched\":"; out += String((int)nHit);
  out += ",\"updated\":"; out += String(okN);
  out += ",\"devices\":[";
  for (uint8_t h = 0; h < nHit; h++) {
    if (h) out += ',';
    out += '"'; jesc(out, cache[hit[h]].name); out += '"';
  }
  out += "]}";
  setResult(out.c_str());
}

static bool enqueue(const Job &job) {
  if (!q) return false;
  if (busy) return false;
  busy = true;
  setResult("");
  if (xQueueSend(q, &job, 0) != pdTRUE) { busy = false; return false; }
  return true;
}

static bool missingKey(String &out) {
  if (keys::goveeConfigured()) return false;
  out = "{\"ok\":false,\"status\":\"not_configured\",\"note\":\"";
  String note; jesc(note, NO_KEY); out += note; out += "\"}";
  return true;
}

static bool startList() {
  Job j = {}; j.kind = JOB_LIST;
  return enqueue(j);
}
static bool startPower(const char *device, bool on) {
  Job j = {}; j.kind = JOB_POWER; j.on = on;
  strlcpy(j.device, device && device[0] ? device : "all", sizeof(j.device));
  return enqueue(j);
}
static bool startBrightness(const char *device, int percent) {
  Job j = {}; j.kind = JOB_BRIGHT; j.percent = percent;
  strlcpy(j.device, device && device[0] ? device : "all", sizeof(j.device));
  return enqueue(j);
}
static bool startColor(const char *device, const char *colorName, String &err) {
  uint32_t rgb = 0; int kelvin = 0; char label[24];
  if (!parseColor(colorName, rgb, kelvin, label, sizeof(label))) {
    err = "{\"ok\":false,\"error\":\"color must be a common name or #RRGGBB\"}";
    return false;
  }
  Job j = {}; j.kind = JOB_COLOR; j.rgb = rgb; j.kelvin = kelvin;
  strlcpy(j.device, device && device[0] ? device : "all", sizeof(j.device));
  strlcpy(j.color, label, sizeof(j.color));
  return enqueue(j);
}
static bool takeResult(String &out) {
  if (busy) return false;
  portENTER_CRITICAL(&mux);
  bool ok = result[0] != 0;
  if (ok) out = result;
  if (ok) result[0] = 0;
  portEXIT_CRITICAL(&mux);
  return ok;
}

static void requestDiscover() { discoverWant = true; }

static void task(void *) {
  Job job;
  for (;;) {
    if (discoverWant && keys::goveeConfigured() && WiFi.status() == WL_CONNECTED && !busy) {
      discoverWant = false;
      discoverNow();
    }
    if (xQueueReceive(q, &job, pdMS_TO_TICKS(250)) == pdTRUE) {
      runJob(job);
      busy = false;
    }
  }
}

static void begin() {
  q = xQueueCreate(2, sizeof(Job));
  xTaskCreatePinnedToCore(task, "govee", 12288, nullptr, 1, nullptr, 1);
}

}  // namespace govee
