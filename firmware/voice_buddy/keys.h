#pragma once
// Runtime secrets: NVS overrides secrets.h when a saved value is non-empty.
// Blank NVS falls back to secrets.h so existing flashes keep working.
// Values are never logged and never written back into HTML as plaintext.
#include <Arduino.h>
#include <Preferences.h>
#include "secrets.h"
#include "config.h"

#ifndef SUMMARY_URL_S
#define SUMMARY_URL_S ""
#endif
#ifndef SUMMARY_KEY_S
#define SUMMARY_KEY_S ""
#endif
#ifndef GOVEE_API_KEY_S
#define GOVEE_API_KEY_S ""
#endif

namespace keys {

static const char *NVS_NS = "jkeys";
static Preferences prefs;
static bool prefsOk = false;
static char govee[96] = "";
static char sumUrl[192] = "";
static char sumKey[128] = "";
static bool goveeNvs = false, urlNvs = false, keyNvs = false;

static void copyCap(char *dst, size_t cap, const char *src) {
  if (!src) { dst[0] = 0; return; }
  strlcpy(dst, src, cap);
}

static void loadOne(const char *nvsKey, char *dst, size_t cap, const char *fallback, bool &fromNvs) {
  fromNvs = false;
  dst[0] = 0;
  if (prefsOk) {
    String s = prefs.getString(nvsKey, "");
    s.trim();
    if (s.length()) {
      copyCap(dst, cap, s.c_str());
      fromNvs = true;
      return;
    }
  }
  copyCap(dst, cap, fallback ? fallback : "");
}

static void reload() {
  loadOne("govee_key", govee, sizeof(govee), GOVEE_API_KEY_S, goveeNvs);
  loadOne("summary_url", sumUrl, sizeof(sumUrl), SUMMARY_URL_S, urlNvs);
  loadOne("summary_key", sumKey, sizeof(sumKey), SUMMARY_KEY_S, keyNvs);
}

static void begin() {
  prefsOk = prefs.begin(NVS_NS, false);
  if (!prefsOk) Serial.println("keys: NVS open failed, using secrets.h only");
  reload();
  Serial.printf("keys: govee %s, bridge url %s, bridge key %s\n",
                govee[0] ? (goveeNvs ? "nvs" : "secrets") : "unset",
                sumUrl[0] ? (urlNvs ? "nvs" : "secrets") : "unset",
                sumKey[0] ? (keyNvs ? "nvs" : "secrets") : "unset");
}

static const char *goveeKey() { return govee; }
static const char *summaryUrl() { return sumUrl; }
static const char *summaryKey() { return sumKey; }
static bool goveeConfigured() { return govee[0] != 0; }
static bool summaryConfigured() { return strncmp(sumUrl, "https://", 8) == 0; }
static bool goveeSaved() { return govee[0] != 0; }
static bool urlSaved() { return sumUrl[0] != 0; }
static bool keySaved() { return sumKey[0] != 0; }

static bool saveIfFilled(const char *nvsKey, const String &in) {
  String s = in;
  s.trim();
  if (!s.length()) return false;
  if (!prefsOk) return false;
  prefs.putString(nvsKey, s);
  return true;
}

// Empty fields keep the current value. Never logs the secret itself.
static bool savePortal(const String &goveeIn, const String &urlIn, const String &keyIn) {
  bool any = false;
  if (saveIfFilled("govee_key", goveeIn)) any = true;
  if (saveIfFilled("summary_url", urlIn)) any = true;
  if (saveIfFilled("summary_key", keyIn)) any = true;
  if (any) {
    reload();
    Serial.printf("keys: portal saved (govee %s, url %s, key %s)\n",
                  govee[0] ? "set" : "unset",
                  sumUrl[0] ? "set" : "unset",
                  sumKey[0] ? "set" : "unset");
  }
  return any;
}

}  // namespace keys
