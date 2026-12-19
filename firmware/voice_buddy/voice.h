// Grok Voice realtime session (wss://api.x.ai/v1/realtime) for the deskbot.
// Binary transport, PCM16 16 kHz both ways, server VAD, Jarvis persona. Secrets come from secrets.h (generated, never logged).
// Modified for the Jarvis Deskbot fork: session instructions and the serial turn label name Jarvis.
#pragma once
#include <WiFi.h>
#include "ws.h"
#include "audio.h"
#include "certs.h"
#include "persona.h"
#include "secrets.h"
#include "summary.h"
#include "servo.h"
#include "wake_word.h"
#include "say.h"
#include "timer.h"
#include "theme.h"
#include "idle.h"
#include "modes.h"
#include "wifi_mgr.h"
#include "keys.h"
#include "govee.h"
#include "music.h"
#include "mem.h"

// 1: every spoken turn must contain "Jarvis" (see voice_buddy.ino). 0: answer every VAD turn.
#ifndef REQUIRE_WAKE_WORD
#define REQUIRE_WAKE_WORD 1
#endif

#define XAI_HOST          "api.x.ai"
#define XAI_MODEL         "grok-voice-latest"
#define XAI_VOICE         "leo"   // authoritative British male; eve is upbeat British, the other built-ins are not labelled British
#define XAI_SPEED         "0.9"   // audio.output.speed is 0.7..1.5 (1.0 normal); a touch slower for a measured pace
#define IDLE_CLOSE_MS     40000   // close the socket after 40 s idle (no user speech, no reply playing) -- cost control
#define WAKE_WINDOW_MS    40000   // after Jarvis / tap / shake, follow-ups need no wake word for 40 s
#define PREROLL_BYTES     (16000 * 2 * 3 / 2)   // keep 1.5 s of mic audio while closed, sent after (re)connect
#define UPLINK_BYTES      2048    // 64 ms per binary frame

enum VState : uint8_t { VS_BOOT, VS_CONNECTING, VS_IDLE, VS_LISTENING, VS_THINKING, VS_TALKING, VS_DONE, VS_ERROR };
static const char *VS_NAME[] = { "boot", "connecting", "idle", "listening", "thinking", "talking", "done", "error" };

namespace voice {
static volatile VState state = VS_BOOT;
static volatile uint32_t stateMs = 0;
static volatile bool wsOpen = false, sessionReady = false;
static volatile uint32_t stUp = 0, stDown = 0, stUpSkip = 0;   // bytes since last status
static uint32_t lastRx = 0;
static int lastHttp = 0; static char errMsg[96] = "";
static WsClient ws;
static char convId[64] = "";

static void setState(VState s) { if (state != s) { state = s; stateMs = millis(); Serial.printf("state: %s\n", VS_NAME[s]); } }
static constexpr bool wakeRequired() { return REQUIRE_WAKE_WORD != 0; }

// ---------------- transcript hooks (phase 2: Page logging / Jarvis hand-off) ----------------
static String userText, jarvisText;
// Called once per finished turn with the final user transcript and Jarvis's spoken transcript.
// Phase 2: queue {millis, userText, jarvisText} here and POST it to the logging webhook / Page.
static void onTurnComplete(const String &user, const String &jarvis) {
  Serial.printf("turn: user=\"%s\" | jarvis=\"%s\"\n", user.c_str(), jarvis.c_str());
  summary::addTurn(user, jarvis);   // session transcript -> webhook on close
}
// Function tools (session.update "tools"). Outputs are queued here and sent, followed by ONE response.create,
// when the response that carried the call(s) is done (avoids "active response" errors; handles parallel calls).
static String pendingFnOut; static int pendingFnCount = 0;
static const char *findKey(const char *s, const char *key, const char *from);
static void jesc(String &o, const char *s);
static bool jstr(const char *s, const char *key, String &out, const char *from);
static void sendResponseCreate();
static bool needResponse = false;
static volatile bool shakeWakeReq = false;
static volatile bool panelDirty = true;
static uint8_t savedMode = 0;
static int savedVol = SPK_VOLUME;
static char timerSay[96] = "";
static volatile bool timerSayWait = false;
static volatile bool offlineAfterSpeech = false;
static uint32_t offlineSpeechAt = 0;
static bool goveeHold = false;
static bool goveeFlush = false;
static String goveeCall;
static uint32_t goveeAt = 0;
static void queueFnOut(const String &callId, const String &out) {
  String item = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"function_call_output\",\"call_id\":\"";
  jesc(item, callId.c_str()); item += "\",\"output\":\""; jesc(item, out.c_str()); item += "\"}}";
  pendingFnOut += item; pendingFnOut += '\x01'; pendingFnCount++;
}
static void flushFnOut() {
  if (!pendingFnCount) return;
  int sent = 0, start = 0;
  for (int i = 0; i < (int)pendingFnOut.length(); i++) if (pendingFnOut[i] == '\x01') {
    String one = pendingFnOut.substring(start, i); if (ws.sendText(one.c_str(), one.length())) sent++; start = i + 1; }
  sendResponseCreate(); needResponse = false;
  Serial.printf("function_call: sent %d output(s) + response.create\n", sent);
  pendingFnOut = ""; pendingFnCount = 0; userText = "";
}
static void onFunctionCall(const String &name, const String &callId, const String &args) {
  String out;
  if (name == "move_servo") {
    const char *a = args.c_str();
    const char *pc = findKey(a, "channel", nullptr); int ch = pc ? atoi(*pc == '"' ? pc + 1 : pc) : -1;
    String act; jstr(a, "action", act, nullptr); if (!act.length()) act = "wiggle";
    const char *pd = findKey(a, "angle_deg", nullptr); int deg = pd ? (int)lroundf(atof(pd)) : 0;
    servo::Act sa = act == "center" ? servo::A_CENTER : act == "angle" ? servo::A_ANGLE : servo::A_WIGGLE;
    if (sa == servo::A_WIGGLE) act = "wiggle";
    int clamped = deg > servo::MAX_DEG ? servo::MAX_DEG : deg < -servo::MAX_DEG ? -servo::MAX_DEG : deg;
    const char *err = servo::request(ch, sa, clamped);
    Serial.printf("function_call: move_servo channel=%d action=%s angle_deg=%d -> %s\n", ch, act.c_str(), clamped, err ? err : "queued");
    if (err) { out = "{\"ok\":false,\"error\":\""; jesc(out, err); out += "\"}"; }
    else { out = "{\"ok\":true,\"channel\":" + String(ch) + ",\"action\":\"" + act + "\"";
           if (sa == servo::A_ANGLE) out += ",\"angle_deg\":" + String(clamped);
           out += ",\"note\":\"motion started (about 2 s), limited to +/-30 deg\"}"; }
  } else if (name == "set_timer") {
    float sec = 0; const char *ps = findKey(args.c_str(), "seconds", nullptr);
    if (ps) sec = (*ps == '"') ? atof(ps + 1) : atof(ps);
    String lab; jstr(args.c_str(), "label", lab, nullptr);
    if (sec < 1.f) sec = 1.f;
    if (sec > (float)timer::MAX_SEC) sec = (float)timer::MAX_SEC;
    timer::start((uint32_t)lroundf(sec), lab.length() ? lab.c_str() : "TIMER", millis());
    modes::invalidate();
    idle::poke(millis());
    out = "{\"ok\":true,\"seconds\":" + String((int)lroundf(sec)) + ",\"label\":\"";
    jesc(out, timer::caption()); out += "\"}";
    Serial.printf("function_call: set_timer %.0f \"%s\"\n", sec, timer::caption());
  } else if (name == "cancel_timer") {
    timer::cancel(); modes::invalidate();
    out = "{\"ok\":true,\"note\":\"timer cancelled\"}";
    Serial.println("function_call: cancel_timer");
  } else if (name == "set_hud_theme") {
    String th; jstr(args.c_str(), "theme", th, nullptr);
    if (theme::setName(th.c_str())) {
      hud::invalidate(); modes::invalidate();
      out = "{\"ok\":true,\"theme\":\""; out += theme::name(); out += "\"}";
    } else out = "{\"ok\":false,\"error\":\"theme must be cyan, gold, crimson, emerald, or ice\"}";
    Serial.printf("function_call: set_hud_theme %s -> %s\n", th.c_str(), theme::name());
  } else if (name == "set_brightness") {
    float pct = 100; const char *pp = findKey(args.c_str(), "percent", nullptr);
    if (pp) pct = (*pp == '"') ? atof(pp + 1) : atof(pp);
    idle::setBrightness((int)lroundf(pct)); panelDirty = true; idle::poke(millis());
    out = "{\"ok\":true,\"percent\":" + String((int)idle::brightness()) + "}";
    Serial.printf("function_call: set_brightness %d\n", (int)idle::brightness());
  } else if (name == "set_night_mode") {
    bool en = false; const char *pe = findKey(args.c_str(), "enabled", nullptr);
    if (pe) {
      if (!strncmp(pe, "true", 4) || *pe == '1') en = true;
      else if (*pe == '"') en = (pe[1] == 't' || pe[1] == '1' || pe[1] == 'T');
    }
    if (en && !idle::nightOn()) {
      savedMode = modes::id(); savedVol = audio::volume();
      idle::setNight(true); audio::setVolume(savedVol > 28 ? 28 : savedVol);
      modes::setId(modes::CLOCK, millis()); hud::command("sleepy");
    } else if (!en && idle::nightOn()) {
      idle::setNight(false); audio::setVolume(savedVol);
      modes::setId((modes::Id)savedMode, millis()); hud::command("auto");
    }
    panelDirty = true; idle::poke(millis()); modes::invalidate();
    out = en ? "{\"ok\":true,\"night\":true}" : "{\"ok\":true,\"night\":false}";
    Serial.printf("function_call: set_night_mode %d\n", (int)en);
  } else if (name == "set_volume") {
    float pct = 80; const char *pv = findKey(args.c_str(), "percent", nullptr);
    if (pv) pct = (*pv == '"') ? atof(pv + 1) : atof(pv);
    audio::setVolume((int)lroundf(pct));
    out = "{\"ok\":true,\"percent\":" + String(audio::volWant) + "}";
    Serial.printf("function_call: set_volume %d\n", audio::volWant);
  } else if (name == "set_mode") {
    String md; jstr(args.c_str(), "mode", md, nullptr);
    if (modes::setName(md.c_str(), millis())) {
      idle::poke(millis());
      out = "{\"ok\":true,\"mode\":\""; out += modes::key(); out += "\"}";
    } else out = "{\"ok\":false,\"error\":\"mode must be face, clock, timer, or visualizer\"}";
    Serial.printf("function_call: set_mode %s -> %s\n", md.c_str(), modes::key());
  } else if (name == "set_mic_sensitivity") {
    String lv; jstr(args.c_str(), "level", lv, nullptr);
    int pct = -1;
    if (lv.length()) pct = audio::parseSensitivity(lv.c_str());
    if (pct < 0) {
      const char *p = findKey(args.c_str(), "level", nullptr);
      if (!p) p = findKey(args.c_str(), "percent", nullptr);
      if (p) {
        if (*p == '"') pct = audio::parseSensitivity(p + 1);
        else pct = (int)lroundf(atof(p) > 0.f && atof(p) <= 1.f ? atof(p) * 100.f : atof(p));
      }
    }
    if (pct < 1 || pct > 100) {
      out = "{\"ok\":false,\"error\":\"level must be low, medium, high, or 1 to 100\"}";
    } else {
      audio::setSensitivityPercent(pct);
      out = "{\"ok\":true,\"level\":\""; out += audio::sensName();
      out += "\",\"percent\":" + String((int)audio::sensitivity());
      out += ",\"gain\":" + String(audio::micGain(), 2);
      out += ",\"gate\":" + String((int)lroundf(audio::gateThreshold()));
      out += ",\"vad_threshold\":" + String(audio::vadThreshold(), 2) + "}";
    }
    Serial.printf("function_call: set_mic_sensitivity %s -> %s/%u\n",
                  lv.length() ? lv.c_str() : "?", audio::sensName(), (unsigned)audio::sensitivity());
  } else if (name == "set_offline_mode") {
    bool en = false; const char *pe = findKey(args.c_str(), "enabled", nullptr);
    if (pe) {
      if (!strncmp(pe, "true", 4) || *pe == '1') en = true;
      else if (*pe == '"') en = (pe[1] == 't' || pe[1] == '1' || pe[1] == 'T');
    }
    if (en) {
      offlineAfterSpeech = true; offlineSpeechAt = millis();
      out = "{\"ok\":true,\"offline\":true,\"note\":\"Give a brief spoken sign-off. The radio then switches off.\"}";
    } else {
      wifi_mgr::requestManualOffline(false);
      out = "{\"ok\":true,\"offline\":false}";
    }
    Serial.printf("function_call: set_offline_mode %d\n", (int)en);
  } else if (name == "set_expression") {
    String md; jstr(args.c_str(), "mood", md, nullptr);
    if (!md.length()) jstr(args.c_str(), "expression", md, nullptr);
    bool ok = hud::command(md.c_str());
    if (ok) {
      uint8_t e = (uint8_t)hud::overrideId();
      if (e < hud::EX_COUNT) hud::poke(e, md == "sleepy" ? 8000 : 2800, millis());
      hud::command("auto");
      out = "{\"ok\":true,\"mood\":\""; jesc(out, md.c_str()); out += "\"}";
    } else out = "{\"ok\":false,\"error\":\"mood must be happy, thinking, surprised, unimpressed, sleepy, or idle\"}";
    Serial.printf("function_call: set_expression %s\n", md.c_str());
  } else if (name == "ask_jarvis") {
    String req; jstr(args.c_str(), "request", req, nullptr);
    if (!req.length()) req = userText.length() ? userText : String("Sir asked for help");
    Serial.printf("function_call: ask_jarvis request_len=%u\n", (unsigned)req.length());
    if (!summary::commandConfigured()) {
      out = "{\"status\":\"not_configured\",\"note\":\"Jarvis bridge webhook is not set. Paste SUMMARY_URL_S in secrets.h or save summary_url in Jarvis-Setup.\"}";
    } else if (summary::dispatchCommand(req)) {
      out = "{\"status\":\"dispatched\",\"note\":\"Main Jarvis is handling this now and will reply shortly.\"}";
    } else {
      out = "{\"status\":\"error\",\"note\":\"Could not queue the request.\"}";
    }
  } else if (name == "govee_list_devices" || name == "govee_power" || name == "govee_brightness" || name == "govee_color") {
    if (govee::missingKey(out)) {
      Serial.println("function_call: govee not configured");
    } else {
      bool started = false;
      if (name == "govee_list_devices") started = govee::startList();
      else if (name == "govee_power") {
        String dev; jstr(args.c_str(), "device", dev, nullptr);
        bool on = true; const char *po = findKey(args.c_str(), "on", nullptr);
        if (po) {
          if (!strncmp(po, "false", 5) || *po == '0') on = false;
          else if (*po == '"') on = !(po[1] == 'f' || po[1] == 'F' || po[1] == '0');
        }
        started = govee::startPower(dev.length() ? dev.c_str() : "all", on);
      } else if (name == "govee_brightness") {
        String dev; jstr(args.c_str(), "device", dev, nullptr);
        float pct = 50; const char *pp = findKey(args.c_str(), "percent", nullptr);
        if (pp) pct = (*pp == '"') ? atof(pp + 1) : atof(pp);
        started = govee::startBrightness(dev.length() ? dev.c_str() : "all", (int)lroundf(pct));
      } else {
        String dev, col; jstr(args.c_str(), "device", dev, nullptr); jstr(args.c_str(), "color", col, nullptr);
        started = govee::startColor(dev.length() ? dev.c_str() : "all", col.c_str(), out);
        if (!started && out.length()) { queueFnOut(callId, out); return; }
      }
      if (!started) out = "{\"ok\":false,\"error\":\"Govee is busy. Try again in a moment.\"}";
      else {
        goveeHold = true; goveeCall = callId; goveeAt = millis();
        Serial.printf("function_call: %s queued\n", name.c_str());
        return;
      }
    }
  } else if (name == "play_radio") {
    String st; jstr(args.c_str(), "station_or_url", st, nullptr);
    if (!st.length()) jstr(args.c_str(), "station", st, nullptr);
    if (!st.length()) st = "lofi";
    if (music::play(st.c_str())) {
      out = "{\"ok\":true,\"station\":\""; jesc(out, music::title()); out += "\"}";
    } else out = "{\"ok\":false,\"error\":\"station must be lofi, chill, synthwave, jazz, classical, news, or a direct stream URL\"}";
    Serial.printf("function_call: play_radio %s\n", st.c_str());
  } else if (name == "stop_music") {
    music::stop();
    out = "{\"ok\":true,\"note\":\"radio stopped\"}";
    Serial.println("function_call: stop_music");
  } else {
    Serial.printf("function_call: unknown tool %s\n", name.c_str());
    out = "{\"ok\":false,\"error\":\"unknown tool\"}";
  }
  queueFnOut(callId, out);
}

// ---------------- tiny JSON helpers (no allocation-heavy parser needed) ----------------
static const char *findKey(const char *s, const char *key, const char *from = nullptr) {
  char pat[48]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(from ? from : s, pat); if (!p) return nullptr;
  p += strlen(pat); while (*p == ' ' || *p == ':') p++; return p;
}
static void putUtf8(String &o, uint32_t cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
  else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}
static bool jstr(const char *s, const char *key, String &out, const char *from = nullptr) {
  const char *p = findKey(s, key, from); out = ""; if (!p || *p != '"') return false; p++;
  while (*p && *p != '"') {
    if (*p == '\\' && p[1]) {
      p++;
      switch (*p) {
        case 'n': out += ' '; break; case 't': out += ' '; break; case 'r': break;
        case 'u': { uint32_t cp = strtoul(String(p + 1).substring(0, 4).c_str(), nullptr, 16); p += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') { uint32_t lo = strtoul(String(p + 3).substring(0, 4).c_str(), nullptr, 16); cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
          putUtf8(out, cp); break; }
        default: out += *p;
      }
      p++;
    } else out += *p++;
  }
  return true;
}
// Top-level "type" (depth 1). Key order is not guaranteed: session.updated puts "session" (with nested "type"s) first.
static bool topType(const char *s, String &out) {
  int depth = 0; bool inStr = false; const char *keyStart = nullptr;
  for (const char *p = s; *p; p++) {
    char ch = *p;
    if (inStr) {
      if (ch == '\\' && p[1]) { p++; continue; }
      if (ch == '"') {
        inStr = false;
        if (depth == 1 && keyStart && (size_t)(p - keyStart) == 4 && !strncmp(keyStart, "type", 4)) {
          const char *q = p + 1; while (*q == ' ' || *q == ':') q++;
          if (*q == '"') { out = ""; for (q++; *q && *q != '"'; q++) out += *q; return true; }
        }
      }
      continue;
    }
    if (ch == '"') { inStr = true; keyStart = p + 1; }
    else if (ch == '{' || ch == '[') depth++;
    else if (ch == '}' || ch == ']') depth--;
  }
  return false;
}
static void jesc(String &o, const char *s) {
  for (; *s; s++) {
    char ch = *s;
    if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
    else if (ch == '\n') o += "\\n"; else if (ch == '\r') {} else if ((uint8_t)ch < 0x20) o += ' ';
    else o += ch;
  }
}

static char *sessBuf = nullptr;
static size_t sessCap = 24 * 1024;
static size_t sessLen = 0;
static bool sessReady() {
  if (!sessBuf) sessBuf = (char *)heap_caps_malloc(sessCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  sessLen = 0;
  if (sessBuf) sessBuf[0] = 0;
  return sessBuf != nullptr;
}
static void sessAdd(const char *s) {
  if (!sessBuf || !s) return;
  size_t n = strlen(s);
  if (sessLen + n + 1 > sessCap) return;
  memcpy(sessBuf + sessLen, s, n);
  sessLen += n;
  sessBuf[sessLen] = 0;
}
static void sessAddEsc(const char *s) {
  if (!s) return;
  for (; *s; s++) {
    char ch = *s;
    if (ch == '"' || ch == '\\') { char t[3] = {'\\', ch, 0}; sessAdd(t); }
    else if (ch == '\n') sessAdd("\\n");
    else if (ch == '\r') {}
    else if ((uint8_t)ch < 0x20) sessAdd(" ");
    else { char t[2] = {ch, 0}; sessAdd(t); }
  }
}
static void sessAddNum(const char *fmt, float v) {
  char b[24]; snprintf(b, sizeof(b), fmt, v); sessAdd(b);
}

static bool sendSessionUpdate() {
  if (!sessReady()) { Serial.println("session.update: no PSRAM buffer"); return false; }
  memLog("before session.update");
  sessAdd("{\"type\":\"session.update\",\"session\":{\"voice\":\"" XAI_VOICE "\",\"instructions\":\"");
  sessAddEsc(JARVIS_INSTRUCTIONS);
  sessAddEsc(servo::present() ? JARVIS_SERVO_INSTRUCTIONS : JARVIS_NOSERVO_INSTRUCTIONS);
  // create_response/interrupt_response false: VAD + grok-transcribe still run, but the server should
  // not speak or barge in until we send response.create. xAI has ignored create_response in the
  // past, so a transcript without the wake word also cancels and drops any audio that starts.
  sessAdd("\",\"turn_detection\":{\"type\":\"server_vad\"");
  sessAdd(",\"threshold\":"); sessAddNum("%.2f", audio::vadThreshold());
  sessAdd(",\"prefix_padding_ms\":"); sessAddNum("%.0f", (float)audio::vadPrefixMs());
  sessAdd(",\"silence_duration_ms\":"); sessAddNum("%.0f", (float)audio::vadSilenceMs());
  if (wakeRequired()) sessAdd(",\"create_response\":false,\"interrupt_response\":false");
  sessAdd("},\"reasoning\":{\"effort\":\"none\"},\"resumption\":{\"enabled\":true},"
       "\"audio\":{\"input\":{\"format\":{\"type\":\"audio/pcm\",\"rate\":16000},\"transport\":\"binary\","
       "\"transcription\":{\"model\":\"grok-transcribe\"");
  if (wakeRequired()) sessAdd(",\"keyterms\":[\"Jarvis\"]");
  sessAdd("}},"
       "\"output\":{\"format\":{\"type\":\"audio/pcm\",\"rate\":16000},\"transport\":\"binary\",\"speed\":" XAI_SPEED "}}");
  // Built-in xAI tools run server-side. ask_jarvis is a client function. move_servo is advertised only when a driver answered at boot.
  sessAdd(",\"tools\":[{\"type\":\"web_search\"},{\"type\":\"x_search\"},"
       "{\"type\":\"function\",\"name\":\"ask_jarvis\","
       "\"description\":\"Ask the main Jarvis assistant to check or do something that needs Sir's personal accounts, PC, calendar, email, files, finance, Discord, GitHub, YouTube Music, or Windows media controls such as play a song, pause, next track, or volume. "
       "Use this instead of guessing. After calling, give a brief acknowledgement such as On it, Sir.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"request\":{\"type\":\"string\",\"description\":\"Concise description of what Sir wants Jarvis to check or do\"}},"
       "\"required\":[\"request\"]}},"
       "{\"type\":\"function\",\"name\":\"set_timer\","
       "\"description\":\"Start an on-device countdown timer. Use when Sir asks for a timer, reminder, or Pomodoro.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"seconds\":{\"type\":\"number\",\"description\":\"Countdown length in seconds\"},"
       "\"label\":{\"type\":\"string\",\"description\":\"Short label such as tea or pomodoro\"}},"
       "\"required\":[\"seconds\"]}},"
       "{\"type\":\"function\",\"name\":\"cancel_timer\","
       "\"description\":\"Cancel the active on-device countdown timer.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{}}},"
       "{\"type\":\"function\",\"name\":\"set_hud_theme\","
       "\"description\":\"Change the HUD colour theme.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"theme\":{\"type\":\"string\",\"enum\":[\"cyan\",\"gold\",\"crimson\",\"emerald\",\"ice\"]}},"
       "\"required\":[\"theme\"]}},"
       "{\"type\":\"function\",\"name\":\"set_brightness\","
       "\"description\":\"Set the round AMOLED brightness from 10 to 100 percent.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"percent\":{\"type\":\"number\",\"description\":\"Brightness percent, 10 to 100\"}},"
       "\"required\":[\"percent\"]}},"
       "{\"type\":\"function\",\"name\":\"set_night_mode\","
       "\"description\":\"Enable or disable night mode: dim display, sleepy clock, lower volume.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"enabled\":{\"type\":\"boolean\"}},"
       "\"required\":[\"enabled\"]}},"
       "{\"type\":\"function\",\"name\":\"set_volume\","
       "\"description\":\"Set speaker volume from 0 to 100 percent.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"percent\":{\"type\":\"number\"}},"
       "\"required\":[\"percent\"]}},"
       "{\"type\":\"function\",\"name\":\"set_mode\","
       "\"description\":\"Switch the round display mode. face is the HUD eyes, clock is the Stark dial, timer is the countdown ring, visualizer is the Arc Reactor.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"mode\":{\"type\":\"string\",\"enum\":[\"face\",\"clock\",\"timer\",\"visualizer\"]}},"
       "\"required\":[\"mode\"]}},"
       "{\"type\":\"function\",\"name\":\"set_expression\","
       "\"description\":\"Show a HUD facial expression on cue.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"mood\":{\"type\":\"string\",\"enum\":[\"happy\",\"thinking\",\"surprised\",\"unimpressed\",\"sleepy\",\"idle\"]}},"
       "\"required\":[\"mood\"]}},"
       "{\"type\":\"function\",\"name\":\"set_offline_mode\","
       "\"description\":\"Turn portable offline mode on or off. enabled true gives a brief sign-off, closes the voice link, and switches the Wi-Fi radio off for battery life. enabled false turns the radio back on.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"enabled\":{\"type\":\"boolean\"}},"
       "\"required\":[\"enabled\"]}},"
       "{\"type\":\"function\",\"name\":\"set_mic_sensitivity\","
       "\"description\":\"Set microphone sensitivity for the current room. Use low in a loud room, high on a quiet desk, or a percent from 1 to 100. Raise or lower maps to high or low. Saved across reboots.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"level\":{\"type\":\"string\",\"description\":\"low, medium, high, or a percent from 1 to 100\"}},"
       "\"required\":[\"level\"]}},"
       "{\"type\":\"function\",\"name\":\"govee_list_devices\","
       "\"description\":\"List discovered Govee lights and plugs by name.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{}}},"
       "{\"type\":\"function\",\"name\":\"govee_power\","
       "\"description\":\"Turn a named Govee device on or off. device may be a fuzzy name such as desk, bedroom, lights, strip, or all.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"device\":{\"type\":\"string\"},\"on\":{\"type\":\"boolean\"}},"
       "\"required\":[\"device\",\"on\"]}},"
       "{\"type\":\"function\",\"name\":\"govee_brightness\","
       "\"description\":\"Set Govee brightness from 1 to 100 percent on a named device or all.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"device\":{\"type\":\"string\"},\"percent\":{\"type\":\"number\"}},"
       "\"required\":[\"device\",\"percent\"]}},"
       "{\"type\":\"function\",\"name\":\"govee_color\","
       "\"description\":\"Set a Govee light color. Accepts red, blue, cyan, gold, warm white, cool white, purple, green, orange, pink, white, or #RRGGBB.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"device\":{\"type\":\"string\"},\"color\":{\"type\":\"string\"}},"
       "\"required\":[\"device\",\"color\"]}},"
       "{\"type\":\"function\",\"name\":\"play_radio\","
       "\"description\":\"Play internet radio on Deskbot's speaker. station_or_url is lofi, chill, synthwave, jazz, classical, news, or a direct MP3 stream URL.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"station_or_url\":{\"type\":\"string\"}},"
       "\"required\":[\"station_or_url\"]}},"
       "{\"type\":\"function\",\"name\":\"stop_music\","
       "\"description\":\"Stop Deskbot internet radio playback.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{}}}");
  if (servo::present()) {
    sessAdd(",{\"type\":\"function\",\"name\":\"move_servo\","
         "\"description\":\"Move one of the deskbot's two hobby servos (PCA9685 channel 0 or 1). Use when the user asks to move/test motor 0 or 1, "
         "e.g. '모터 0번 움직여봐' or 'move motor 1'. Default action is wiggle (center, +25, -25, center). Motion is limited to +/-30 degrees from center.\","
         "\"parameters\":{\"type\":\"object\",\"properties\":{"
         "\"channel\":{\"type\":\"integer\",\"enum\":[0,1],\"description\":\"Servo channel: 0 or 1\"},"
         "\"action\":{\"type\":\"string\",\"enum\":[\"wiggle\",\"center\",\"angle\"],\"description\":\"wiggle (default), center, or angle\"},"
         "\"angle_deg\":{\"type\":\"number\",\"description\":\"Only for action=angle: offset from center in degrees, -30..30\"}},"
         "\"required\":[\"channel\"]}}");
  }
  sessAdd("]}");
  sessAdd("}");
  Serial.printf("session.update: %u bytes\n", (unsigned)sessLen);
  bool ok = ws.sendText(sessBuf, sessLen);
  memLog(ok ? "after session.update" : "session.update send failed");
  if (ok) audio::vadDirty = false;
  return ok;
}

// Live VAD-only update after set_mic_sensitivity. Avoids resending the full persona and tool list.
static bool sendVadUpdate() {
  if (!wsOpen || !sessionReady) return false;
  String j; j.reserve(220);
  j += "{\"type\":\"session.update\",\"session\":{\"turn_detection\":{\"type\":\"server_vad\"";
  j += ",\"threshold\":"; j += String(audio::vadThreshold(), 2);
  j += ",\"prefix_padding_ms\":"; j += String(audio::vadPrefixMs());
  j += ",\"silence_duration_ms\":"; j += String(audio::vadSilenceMs());
  if (wakeRequired()) j += ",\"create_response\":false,\"interrupt_response\":false";
  j += "}}}";
  bool ok = ws.sendText(j.c_str(), j.length());
  if (ok) {
    audio::vadDirty = false;
    Serial.printf("mic: live VAD threshold %.2f prefix %d ms silence %d ms\n",
                  audio::vadThreshold(), audio::vadPrefixMs(), audio::vadSilenceMs());
  }
  return ok;
}

// ---------------- events ----------------
static volatile bool dropAudio = false, responseActive = false, hadSpeech = false, firstAudio = false;
static uint32_t lastActivity = 0, tStop = 0;
static volatile uint32_t lastSendMs = 0;
static volatile uint32_t stDownGapMax = 0, stSendMaxMs = 0, rsDownGapMax = 0, lastDownMs = 0;
static volatile bool testReq = false, testShort = false, testMotor = false;   // testMotor: serial 'm' = inject text "모터 0번 움직여봐"
   // testShort: serial 'w' = short webhook test turn   // serial 't': ask for a long spoken reply via a text turn (no mic/volume needed)
static uint32_t connects = 0, reconnects = 0, wsOpenedAt = 0;   // reconnects = successful connects after the first
static uint64_t connMsTotal = 0;                                 // closed-session connected time since boot
static volatile uint32_t sentFrames = 0;   // uplink frames sent on the current connection
static bool sendingMic() {   // privacy dot: socket open, session ready, uplink enabled, frames flowing (5 s stall => off)
  return wsOpen && sessionReady && audio::uplinkEnabled && !audio::micMuted && sentFrames > 0 && millis() - lastSendMs < 5000;
}
// Wake gate. xAI may still emit response.created when create_response is false, so audio stays
// dropped until the transcript contains the wake word; a miss cancels that response and deletes the item.
static volatile bool touchTapReq = false;
static int expectResponse = 0;                 // response.create we sent (tests, tools, accepted wake turns)
static bool wakeHit = false, rejectUtterance = false, unconfirmed = false, suppressLog = false, acceptedNew = false;
static uint32_t wakeWindowUntil = 0;
static bool wakeWindowLogged = false;
static bool wakeWindowOpen() {
  return wakeWindowUntil && (int32_t)(millis() - wakeWindowUntil) < 0;
}
static bool wakeArmed() { return wakeRequired() && !wakeWindowOpen(); }
static void refreshWakeWindow(const char *why, bool log = true) {
  if (!wakeRequired()) return;
  wakeWindowUntil = millis() + WAKE_WINDOW_MS;
  wakeWindowLogged = false;
  if (log) Serial.printf("wake: follow-up window %u s (%s)\n", (unsigned)(WAKE_WINDOW_MS / 1000), why ? why : "refresh");
}
static void closeWakeWindow() {
  if (wakeWindowUntil) Serial.println("wake: follow-up window closed");
  wakeWindowUntil = 0;
  wakeWindowLogged = false;
}
static uint32_t needResponseAt = 0;
static char wakeItem[48] = "";
static String inflightUser;                    // user text belonging to the response we will log
static String heldName[4], heldId[4], heldArgs[4]; static int heldN = 0;   // tool calls that arrive before the wake word is confirmed
static void clearHeld() { heldN = 0; }
static void flushHeld() { for (int i = 0; i < heldN; i++) onFunctionCall(heldName[i], heldId[i], heldArgs[i]); heldN = 0; }

static void sendCancel() {
  static const char *cc = "{\"type\":\"response.cancel\"}";
  ws.sendText(cc, strlen(cc));
}
static void sendResponseCreate() {
  static const char *rc = "{\"type\":\"response.create\"}";
  expectResponse++;
  ws.sendText(rc, strlen(rc));
}
static void deleteWakeItem() {
  if (!wakeItem[0]) return;
  String j; j.reserve(96);
  j = "{\"type\":\"conversation.item.delete\",\"item_id\":\"";
  jesc(j, wakeItem); j += "\"}";
  ws.sendText(j.c_str(), j.length());
  wakeItem[0] = 0;
}
static void settleAfterIgnore() {
  bool live = (audio::playing || audio::play.used()) && !dropAudio;
  setState(live ? VS_TALKING : VS_IDLE);
}
// First time this utterance says the name: cut a reply already playing, or keep one the server just started for this turn.
static void bargeForWake() {
  if (unconfirmed) {
    dropAudio = false; unconfirmed = false; acceptedNew = true;
    audio::respStart = true; needResponse = false; flushHeld();
    return;
  }
  if (audio::playing || audio::play.used()) {
    audio::flushPlay = true; dropAudio = true;
    Serial.println("barge-in: playback flushed");
  }
  if (responseActive) sendCancel();
}
static void ignoreUtterance(const String &heard) {
  rejectUtterance = true; wakeHit = false; needResponse = false; clearHeld();
  if (!heard.length()) Serial.println("wake: ignored (no wake word)");
  else Serial.printf("wake: ignored (no wake word) \"%s\"\n", heard.c_str());
  deleteWakeItem();
  if (unconfirmed || (responseActive && acceptedNew)) {
    suppressLog = true; dropAudio = true; audio::flushPlay = true;
    if (responseActive) sendCancel();
  }
  settleAfterIgnore();
}
static void noteTranscript(const char *js, bool final) {
  String id; if (jstr(js, "item_id", id) && id.length()) strlcpy(wakeItem, id.c_str(), sizeof(wakeItem));
  String x; if (!jstr(js, "transcript", x)) x = "";
  if (!wakeRequired()) { if (x.length() && x != userText) userText = x; return; }
  bool named = wakeword::has(x.c_str());
  bool follow = wakeWindowOpen();
  if (named || follow) {
    if (!wakeHit) bargeForWake();
    wakeHit = true; rejectUtterance = false;
    if (!final) return;
    userText = x;
    refreshWakeWindow(named ? "jarvis" : "follow-up");
    if (acceptedNew) { inflightUser = x; needResponse = false; dropAudio = false; flushHeld(); }
    else { needResponse = true; needResponseAt = millis() + 250; }
    return;
  }
  if (final) ignoreUtterance(x);
}
static uint32_t connectedSec() { return (uint32_t)((connMsTotal + (wsOpen ? millis() - wsOpenedAt : 0)) / 1000); }

static void handleEvent(const char *js) {
  String type; if (!topType(js, type)) return;
  const char *t = type.c_str();
  if (!strcmp(t, "conversation.item.input_audio_transcription.updated")) {
    if (wakeArmed() || wakeWindowOpen()) noteTranscript(js, false);   // partials can open the gate before speech ends; not logged
    return;
  }
  if (!strcmp(t, "ping") || strstr(t, ".delta") || strstr(t, ".added") || !strcmp(t, "response.content_part.done") ||
      !strcmp(t, "response.output_item.done")) return;
  if (strcmp(t, "conversation.item.input_audio_transcription.completed")) Serial.printf("evt: %s\n", t);
  if (!strcmp(t, "session.updated")) {
    sessionReady = true; audio::uplinkEnabled = true; lastActivity = millis();
    if (state == VS_CONNECTING || state == VS_BOOT || state == VS_ERROR) setState(VS_IDLE);
  } else if (!strcmp(t, "conversation.created")) {
    const char *c = strstr(js, "\"conversation\""); String id;
    if (c && jstr(js, "id", id, c)) { if (!convId[0]) Serial.println("session: new conversation (resumable 30 min)"); else Serial.println("session: conversation resumed");
      strlcpy(convId, id.c_str(), sizeof(convId)); }
  } else if (!strcmp(t, "input_audio_buffer.speech_started")) {
    lastActivity = millis(); hadSpeech = true;
    if (!wakeArmed()) {
      if (audio::playing || audio::play.used()) { audio::flushPlay = true; Serial.println("barge-in: playback flushed"); }
      dropAudio = true; userText = "";
      if (wakeWindowOpen()) wakeHit = true;
      setState(VS_LISTENING);
    } else {
      // Ambient speech must not cut Jarvis off. Barge-in waits until the name is in the transcript.
      wakeHit = false; rejectUtterance = false; acceptedNew = false; needResponse = false; wakeItem[0] = 0;
      setState(VS_LISTENING);
    }
  } else if (!strcmp(t, "input_audio_buffer.speech_stopped")) {
    lastActivity = millis(); tStop = millis();
    if (wakeArmed() && rejectUtterance) settleAfterIgnore();
    else setState(VS_THINKING);
  } else if (!strcmp(t, "conversation.item.input_audio_transcription.completed")) {
    noteTranscript(js, true);
  } else if (!strcmp(t, "response.created")) {
    needResponse = false;
    bool injected = expectResponse > 0; if (injected) expectResponse--;
    bool accept = !wakeArmed() || wakeHit || injected;
    responseActive = true; lastRx = millis();
    if (!accept) {
      // Server spoke on its own. Hold the speaker until the transcript confirms the wake word.
      unconfirmed = true; dropAudio = true;
      if (rejectUtterance) { suppressLog = true; audio::flushPlay = true; sendCancel(); settleAfterIgnore(); }
      else if (state != VS_LISTENING) setState(VS_THINKING);
      return;
    }
    unconfirmed = false; rejectUtterance = false; acceptedNew = true;
    if (wakeRequired()) inflightUser = userText;
    refreshWakeWindow("reply", false);
    dropAudio = false; audio::drainAll = false; jarvisText = ""; firstAudio = true;
    audio::respStart = true; rsDownGapMax = 0; lastDownMs = 0;
    if (state != VS_TALKING) setState(VS_THINKING);
  } else if (!strcmp(t, "response.output_audio_transcript.done")) {
    if (!(wakeArmed() && unconfirmed)) jstr(js, "transcript", jarvisText);
  } else if (!strcmp(t, "response.function_call_arguments.done")) {
    String n, id, a; jstr(js, "name", n); jstr(js, "call_id", id); jstr(js, "arguments", a);
    if (wakeArmed() && unconfirmed) {
      if (heldN < 4) { heldName[heldN] = n; heldId[heldN] = id; heldArgs[heldN] = a; heldN++; }
      else Serial.printf("function_call: dropped (no wake word yet) %s\n", n.c_str());
    } else onFunctionCall(n, id, a);
  } else if (!strcmp(t, "response.done")) {
    responseActive = false; audio::drainAll = true; lastActivity = millis();
    bool dropTurn = suppressLog || (wakeArmed() && unconfirmed);
    suppressLog = false; unconfirmed = false;
    if (dropTurn) {
      pendingFnOut = ""; pendingFnCount = 0; needResponse = false; clearHeld();
      if (state == VS_THINKING || state == VS_LISTENING) settleAfterIgnore();
    } else {
      onTurnComplete((wakeRequired() && inflightUser.length()) ? inflightUser : userText, jarvisText);
      refreshWakeWindow("reply finished");
      acceptedNew = false;
      if (goveeHold) goveeFlush = true;       // wait for the Govee task, then send the tool output
      else if (pendingFnCount) flushFnOut();
    }
  } else if (!strcmp(t, "error")) {
    String m; jstr(js, "message", m); strlcpy(errMsg, m.c_str(), sizeof(errMsg));
    Serial.printf("api error: %s\n", errMsg);
    if (strstr(js, "conversation") && convId[0]) convId[0] = 0;   // stale resume id: start fresh next time
  }
}

static uint8_t *msg = nullptr; static size_t msgCap = 128 * 1024, msgLen = 0; static uint8_t msgOp = 0;

// Reads one frame if available. Returns false on connection error.
static bool pollFrame() {
  if (ws.c.available() < 2) return ws.c.connected();
  uint8_t h[2]; if (!ws.readExact(h, 2)) return false;
  bool fin = h[0] & 0x80; uint8_t op = h[0] & 0x0f; uint64_t len = h[1] & 0x7f;
  if (len == 126) { uint8_t e[2]; if (!ws.readExact(e, 2)) return false; len = (e[0] << 8) | e[1]; }
  else if (len == 127) { uint8_t e[8]; if (!ws.readExact(e, 8)) return false; len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | e[i]; }
  if (h[1] & 0x80) { uint8_t mk[4]; if (!ws.readExact(mk, 4)) return false; }   // servers do not mask
  if (op >= 0x8) {                                   // control
    uint8_t cb[126]; size_t n = len < sizeof(cb) ? len : sizeof(cb);
    if (!ws.readExact(cb, n)) return false;
    if (op == 0x9) ws.sendFrame(0xA, cb, n);         // ping -> pong
    else if (op == 0x8) { int code = n >= 2 ? (cb[0] << 8 | cb[1]) : 0; Serial.printf("ws: server close %d\n", code); return false; }
    return true;
  }
  if (op != 0) msgOp = op;                           // 0 = continuation
  if (msgOp == 0x2) {                                // binary = assistant audio, stream straight into the ring
    static uint8_t *tmp = nullptr;
    if (!tmp) tmp = (uint8_t *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) tmp = (uint8_t *)heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!tmp) return false;
    uint64_t left = len;
    while (left) { size_t n = left > 8192 ? 8192 : left; if (!ws.readExact(tmp, n)) return false; left -= n;
      stDown += n;
      { uint32_t nm = millis(); if (lastDownMs && responseActive) { uint32_t g = nm - lastDownMs; if (g > stDownGapMax) stDownGapMax = g; if (g > rsDownGapMax) rsDownGapMax = g; } lastDownMs = nm; }
      if (firstAudio && !dropAudio) { firstAudio = false; if (tStop) Serial.printf("latency: first audio %lu ms after speech_stopped\n", millis() - tStop); }
      if (!dropAudio) { audio::play.write(tmp, n); if (state != VS_TALKING && state != VS_LISTENING) setState(VS_TALKING); } }
    return true;
  }
  if (op != 0) msgLen = 0;
  uint64_t left = len;
  while (left) {                                     // text: buffer (truncate past msgCap; type is at the front)
    uint8_t tmp[1024]; size_t n = left > sizeof(tmp) ? sizeof(tmp) : left; if (!ws.readExact(tmp, n)) return false; left -= n;
    size_t c = msgLen + n < msgCap - 1 ? n : (msgCap - 1 > msgLen ? msgCap - 1 - msgLen : 0); memcpy(msg + msgLen, tmp, c); msgLen += c;
  }
  if (fin) { msg[msgLen] = 0; handleEvent((const char *)msg); msgLen = 0; }
  return true;
}

static void wifiUp() {
  wifi_mgr::service();
}

static void wsDown(const char *why);
static bool wsUp() {
  setState(VS_CONNECTING);
  char path[160]; snprintf(path, sizeof(path), "/v1/realtime?model=" XAI_MODEL "%s%s", convId[0] ? "&conversation_id=" : "", convId);
  uint32_t t0 = millis();
  bool okc = ws.connect(XAI_HOST, path, XAI_KEY_S, XAI_ROOT_CA);
  lastHttp = ws.httpStatus;
  if (!okc) {
    Serial.printf("ws: connect failed, http=%d (%lu ms)\n", lastHttp, millis() - t0);
    if (lastHttp == 401 || lastHttp == 403) snprintf(errMsg, sizeof(errMsg), "xAI key/credits rejected (%d)", lastHttp);
    else if (lastHttp == 404 || lastHttp == 400) { convId[0] = 0; strlcpy(errMsg, "bad request", sizeof(errMsg)); }
    else strlcpy(errMsg, "connect failed", sizeof(errMsg));
    setState(VS_ERROR); return false;
  }
  Serial.printf("ws: HTTP 101 upgraded in %lu ms\n", millis() - t0);
  errMsg[0] = 0;   // clears the on-screen error band
  summary::sessionStart();
  wsOpen = true; wsOpenedAt = millis(); if (connects++) reconnects++;
  sessionReady = false; dropAudio = false; hadSpeech = false; tStop = 0; sentFrames = 0;
  unconfirmed = false; needResponse = false; wakeHit = false; rejectUtterance = false; suppressLog = false; acceptedNew = false;
  if (!sendSessionUpdate()) { wsDown("session.update send failed"); return false; }
  return true;
}

static void wsDown(const char *why) {
  Serial.printf("ws: closing (%s)\n", why);
  summary::sessionEnd();
  if (wsOpen) connMsTotal += millis() - wsOpenedAt;
  ws.close(); wsOpen = false; sessionReady = false; audio::uplinkEnabled = false; responseActive = false;
  needResponse = false; unconfirmed = false; expectResponse = 0;
  closeWakeWindow();
  errMsg[0] = 0;   // in-session API errors are logged, not left on screen after a normal close
}

static void task(void *) {
  msg = (uint8_t *)heap_caps_malloc(msgCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t *ub = (uint8_t *)heap_caps_malloc(UPLINK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!ub) ub = (uint8_t *)heap_caps_malloc(UPLINK_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t backoff = 1000, nextTry = 0; bool want = true;   // connect once at boot
  wifi_mgr::bootConnect();
  if (wifi_mgr::online()) govee::requestDiscover();
  if (!wifi_mgr::online() && state != VS_ERROR) setState(VS_IDLE);
  for (;;) {
    wifiUp();
    if (offlineAfterSpeech && ((!wsOpen && millis() - offlineSpeechAt > 400) ||
        (wsOpen && sessionReady && !responseActive && !pendingFnCount &&
         !audio::playing && audio::play.used() == 0 &&
         (state == VS_IDLE || state == VS_DONE || millis() - offlineSpeechAt > 8000)))) {
      offlineAfterSpeech = false;
      if (wsOpen) wsDown("manual offline sign-off");
      wifi_mgr::requestManualOffline(true);
      want = false;
      setState(VS_IDLE);
      delay(20); continue;
    }
    if (wifi_mgr::portalActive() || wifi_mgr::radioIsOff() || !wifi_mgr::online()) {
      if (wsOpen) wsDown(wifi_mgr::radioIsOff() ? "radio off" : "wifi offline");
      if (timerSayWait) timerSayWait = false;   // chime already played locally
      if (state != VS_ERROR && state != VS_IDLE && state != VS_BOOT) setState(VS_IDLE);
      delay(wifi_mgr::portalActive() ? 2 : 20);
      continue;
    }
    if (audio::micMuted) { size_t u = audio::up.used(); if (u) audio::up.skip(u & ~1u); }
    if (touchTapReq) {
      touchTapReq = false; lastActivity = millis();
      refreshWakeWindow("tap");
      if (!wsOpen || !sessionReady) { audio::wakeReq = true; Serial.println("touch: tap, waking session"); }
      else if (audio::playing || audio::play.used() || responseActive || state == VS_TALKING) {
        audio::flushPlay = true; dropAudio = true;
        if (responseActive) { if (unconfirmed || rejectUtterance) suppressLog = true; sendCancel(); }
        Serial.println("touch: tap, playback flushed");
      } else Serial.println("touch: tap");
    }
    if (shakeWakeReq) {
      shakeWakeReq = false; lastActivity = millis();
      refreshWakeWindow("shake");
      if (!wsOpen && !want) Serial.println("wake: shake -> connecting");
      if (!wsOpen) want = true;
    }
    if (!wsOpen) {
      if (!sessionReady) { size_t u = audio::up.used(); if (u > PREROLL_BYTES) audio::up.skip((u - PREROLL_BYTES) & ~1u); }
      if (testReq && !want) { want = true; Serial.println("test: connecting for long reply"); }
      if (audio::wakeReq) { audio::wakeReq = false; if (!want) Serial.println("wake: local voice energy -> connecting"); want = true; }
      if (sayq::waiting()) { lastActivity = millis(); if (!want) Serial.println("say: reconnecting to speak main Jarvis reply"); want = true; }
      if (timerSayWait) { lastActivity = millis(); if (!want) Serial.println("timer: reconnecting to announce"); want = true; }
      if (want && millis() >= nextTry) {
        if (wsUp()) { backoff = 1000; }
        else { nextTry = millis() + backoff; backoff = min<uint32_t>(backoff * 2, (lastHttp == 401 || lastHttp == 403) ? 300000 : 30000); }
      } else if (!want && state != VS_ERROR && state != VS_IDLE && state != VS_DONE) setState(VS_IDLE);
      delay(5); continue;
    }
    // ---- connected ----
    // Reads always come first and between every uplink frame: the server streams replies faster than real time,
    // and if we block in write() while not reading, both sides stall (seen on-device: reply stopped after ~1 s).
    if (sessionReady && (responseActive || audio::playing)) {   // during a reply keep uplink near real time (<0.5 s backlog)
      size_t u = audio::up.used(); if (u > 16000) { audio::up.skip((u - 16000) & ~1u); stUpSkip += (u - 16000) & ~1u; }
    }
    bool fail = false;
    for (int round = 0; round < 6 && !fail; round++) {
      int guard = 0;
      while (ws.c.available() >= 2 && guard++ < 16) { if (!pollFrame()) { fail = true; break; } lastRx = millis(); }
      if (fail || !sessionReady || audio::micMuted || audio::up.used() < UPLINK_BYTES) break;
      audio::up.read(ub, UPLINK_BYTES);
      uint32_t ts = millis();
      if (!ws.sendBinary(ub, UPLINK_BYTES)) { fail = true; break; }
      ts = millis() - ts; if (ts > stSendMaxMs) stSendMaxMs = ts;
      stUp += UPLINK_BYTES; lastSendMs = millis(); sentFrames = sentFrames + 1;
    }
    if (fail) { wsDown("read/send error or server close"); nextTry = millis() + backoff; continue; }
    if (!ws.c.connected()) { wsDown("tcp dropped"); nextTry = millis() + backoff; continue; }
    if (sessionReady && audio::vadDirty) sendVadUpdate();
    if (goveeHold) lastActivity = millis();
    if (goveeHold) {
      String gout;
      bool got = govee::takeResult(gout);
      if (!got && millis() - goveeAt > 9000) {
        gout = "{\"ok\":false,\"error\":\"Govee did not answer in time.\"}";
        got = true;
      }
      if (got) {
        queueFnOut(goveeCall, gout);
        goveeHold = false;
        if (goveeFlush && sessionReady && !responseActive) { goveeFlush = false; flushFnOut(); }
      }
    }
    // ---- state upkeep ----
    uint32_t now = millis();
    if (state == VS_TALKING && !responseActive && !audio::playing && audio::play.used() == 0) {
      Serial.printf("playback: reply %lu ms, underruns %lu, gap total %lu ms, min buffer %lu ms, max net gap %lu ms, max audio loop %lu us\n",
        (unsigned long)audio::rsPlayedMs, (unsigned long)audio::rsUnderrun, (unsigned long)audio::rsStarveMs,
        (unsigned long)(audio::rsPlayMinMs == 0xFFFFFFFF ? 0 : audio::rsPlayMinMs), (unsigned long)rsDownGapMax, (unsigned long)audio::rsLoopMaxUs);
      setState(VS_DONE);
    }
    if (testReq && sessionReady && !responseActive) {
      if (testMotor && !servo::present()) {
        testReq = false; testMotor = false;
        Serial.println("test: no PCA9685, motor test skipped");
      } else {
      testReq = false; hadSpeech = true; lastActivity = now;
      static const char *tl = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"(audio test) Please tell me a calm story about a small desk robot, about 40 seconds long, in English.\"}]}}";
      static const char *ts = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"[TEST] This is an automated deskbot webhook test turn, not a real conversation. Reply with one short sentence: test received.\"}]}}";
      static const char *tm = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"모터 0번 움직여봐\"}]}}";
      const char *tj = testMotor ? tm : testShort ? ts : tl;
      if (testShort) userText = "[TEST] automated deskbot webhook test turn (not a real conversation)";
      if (testMotor) userText = "[TEST] 모터 0번 움직여봐 (injected servo function-call test)";
      testShort = false; testMotor = false; needResponse = false;
      ws.sendText(tj, strlen(tj)); sendResponseCreate(); Serial.println("test: long reply requested");
      }
    }
    if (needResponse && wakeHit && !rejectUtterance && sessionReady && !responseActive && expectResponse == 0 && now >= needResponseAt) {
      needResponse = false; sendResponseCreate(); Serial.println("wake: response.create");
    }
    // Spoken ntfy reply: inject after the current response and playback finish. Bypasses the wake-word gate.
    if (sayq::waiting() && sessionReady && !responseActive && expectResponse == 0 && !needResponse &&
        state != VS_LISTENING && !audio::playing && audio::play.used() == 0) {
      String spoken;
      if (sayq::peek(spoken) && spoken.length()) {
        String item; item.reserve(spoken.length() + 220);
        item += "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\",\"text\":\"";
        String prompt = "(Main Jarvis reply) Speak this exact result concisely to Sir, in one or two short sentences. Do not add extra commentary: ";
        prompt += spoken;
        jesc(item, prompt.c_str());
        item += "\"}]}}";
        if (ws.sendText(item.c_str(), item.length())) {
          sayq::take(spoken);
          hadSpeech = true; lastActivity = now; needResponse = false;
          userText = "[SAY] main Jarvis reply";
          sendResponseCreate();
          Serial.printf("say: speaking main Jarvis reply (%u chars)\n", (unsigned)spoken.length());
        }
      }
    }
    if (state == VS_DONE && now - stateMs > 900) setState(VS_IDLE);
    uint32_t thinkLimit = (!wakeArmed() || wakeHit || needResponse) ? 8000 : 1500;
    if (state == VS_THINKING && !responseActive && now - stateMs > thinkLimit) setState(VS_IDLE);    // VAD blip, or no wake word and no transcript
    if (state == VS_LISTENING && now - stateMs > WAKE_WINDOW_MS) setState(VS_IDLE);
    if (responseActive && now - lastRx > 15000) { Serial.println("watchdog: reply stalled 15 s, resetting"); responseActive = false; audio::drainAll = true; }
    if (audio::playing) { lastActivity = now; refreshWakeWindow("speaking", false); }
    if (wakeWindowUntil && !wakeWindowOpen() && !wakeWindowLogged) {
      wakeWindowLogged = true;
      Serial.println("wake: follow-up window closed");
      wakeWindowUntil = 0;
    }
    if (sayq::waiting()) lastActivity = now;
    if (timerSayWait && sessionReady && !responseActive && expectResponse == 0 && !needResponse &&
        state != VS_LISTENING && !audio::playing && audio::play.used() == 0) {
      String item; item.reserve(280);
      item += "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\",\"text\":\"";
      String prompt = "(Timer complete) Speak this exact result concisely to Sir, in one short sentence. Do not add extra commentary: ";
      prompt += timerSay[0] ? timerSay : "Sir, the timer is complete.";
      jesc(item, prompt.c_str());
      item += "\"}]}}";
      if (ws.sendText(item.c_str(), item.length())) {
        timerSayWait = false; hadSpeech = true; lastActivity = now; needResponse = false;
        userText = "[TIMER] complete";
        sendResponseCreate();
        Serial.println("timer: speaking completion");
      }
    }
    if (timerSayWait) lastActivity = now;
    if (wsOpen && sessionReady && state == VS_IDLE && !responseActive && !audio::playing && now - lastActivity > IDLE_CLOSE_MS) {
      Serial.printf("idle: closing after %lu ms idle (session %lu ms)\n", now - lastActivity, now - wsOpenedAt);
      wsDown(hadSpeech ? "idle 40 s, saving cost; local voice wakes it" : "no speech 40 s after connect"); want = false;
    }
    delay(2);
  }
}
}  // namespace voice
