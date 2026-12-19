#pragma once
// Wi-Fi internet radio for the ES8311 speaker. ESP32-S3 has BLE only, so this
// is the on-device music path when Deskbot is portable. MP3 frames decode with
// minimp3 in PSRAM, resample to 16 kHz mono, and mix in the audio task.
// Jarvis speech, wake, and touch duck or pause playback so the UI and
// websocket stay live.
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <string.h>
#include <strings.h>
#include "ring.h"
#include "mem.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

namespace music {

static constexpr int OUT_HZ = 16000;
static constexpr size_t PCM_RING = 48 * 1024;     // ~1.5 s of 16 kHz PCM16
static constexpr size_t MP3_BUF = 8 * 1024;

enum State : uint8_t { ST_STOPPED = 0, ST_CONNECTING, ST_PLAYING, ST_PAUSED, ST_ERROR };

struct Preset { const char *key; const char *title; const char *url; };
static const Preset PRESETS[] = {
  {"lofi", "Lofi", "https://ice5.somafm.com/groovesalad-128-mp3"},
  {"chill", "Chill", "https://ice5.somafm.com/dronezone-128-mp3"},
  {"synthwave", "Synthwave", "https://ice5.somafm.com/defcon-128-mp3"},
  {"jazz", "Jazz", "https://ice5.somafm.com/sonicuniverse-128-mp3"},
  {"classical", "Classical", "https://wrcj.streamguys1.com/live.mp3"},
  {"news", "News", "https://npr-ice.streamguys1.com/live.mp3"},
};

static Ring pcm;
static volatile State state = ST_STOPPED;
static volatile bool pauseWant = false;
static volatile bool stopWant = false;
static volatile bool playWant = false;
static volatile bool ducked = false;
static volatile bool pillDirty = true;
static char wantUrl[192] = "";
static char nowTitle[28] = "RADIO";
static char errNote[64] = "";
static uint32_t pillUntil = 0;

static bool active() { return state == ST_PLAYING || state == ST_PAUSED || state == ST_CONNECTING; }
static bool audible() { return state == ST_PLAYING && !pauseWant && !ducked; }
static bool pillVisible() { return active() || (pillUntil && (int32_t)(millis() - pillUntil) < 0); }
static const char *title() { return nowTitle; }
static const char *statusWord() {
  if (state == ST_CONNECTING) return "TUNING";
  if (state == ST_PAUSED || pauseWant) return "PAUSED";
  if (state == ST_ERROR) return "RADIO ERR";
  if (ducked) return "DUCKED";
  if (state == ST_PLAYING) return "NOW PLAYING";
  return "";
}

static void setTitle(const char *s) {
  strlcpy(nowTitle, s && s[0] ? s : "RADIO", sizeof(nowTitle));
  pillDirty = true;
}

static const Preset *findPreset(const char *s) {
  if (!s) return nullptr;
  char q[24]; size_t n = 0;
  for (; *s && n + 1 < sizeof(q); s++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c == ' ' || c == '_' || c == '-') continue;
    q[n++] = c;
  }
  q[n] = 0;
  if (!strcmp(q, "groove") || !strcmp(q, "groovesalad") || !strcmp(q, "lofi") || !strcmp(q, "lofibeats"))
    return &PRESETS[0];
  if (!strcmp(q, "chill") || !strcmp(q, "drone") || !strcmp(q, "dronezone") || !strcmp(q, "ambient"))
    return &PRESETS[1];
  if (!strcmp(q, "synth") || !strcmp(q, "synthwave") || !strcmp(q, "defcon") || !strcmp(q, "electronic"))
    return &PRESETS[2];
  if (!strcmp(q, "jazz") || !strcmp(q, "sonic") || !strcmp(q, "sonicuniverse"))
    return &PRESETS[3];
  if (!strcmp(q, "classical") || !strcmp(q, "classic") || !strcmp(q, "orchestra"))
    return &PRESETS[4];
  if (!strcmp(q, "news") || !strcmp(q, "npr") || !strcmp(q, "headlines"))
    return &PRESETS[5];
  for (unsigned i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++)
    if (!strcmp(q, PRESETS[i].key)) return &PRESETS[i];
  return nullptr;
}

static bool looksUrl(const char *s) {
  return s && (!strncmp(s, "http://", 7) || !strncmp(s, "https://", 8));
}

static bool play(const char *stationOrUrl) {
  if (!stationOrUrl || !stationOrUrl[0]) stationOrUrl = "lofi";
  const Preset *p = findPreset(stationOrUrl);
  if (p) {
    strlcpy(wantUrl, p->url, sizeof(wantUrl));
    setTitle(p->title);
  } else if (looksUrl(stationOrUrl)) {
    strlcpy(wantUrl, stationOrUrl, sizeof(wantUrl));
    setTitle("STREAM");
  } else {
    strlcpy(errNote, "unknown station", sizeof(errNote));
    return false;
  }
  pauseWant = false;
  stopWant = false;
  playWant = true;
  state = ST_CONNECTING;
  pillDirty = true;
  Serial.printf("music: play %s\n", nowTitle);
  return true;
}

static void stop() {
  stopWant = true;
  playWant = false;
  pauseWant = false;
  pillUntil = millis() + 800;
  pillDirty = true;
  Serial.println("music: stop");
}

static void togglePause() {
  if (!active() && state != ST_PAUSED) return;
  if (state == ST_PAUSED || pauseWant) {
    pauseWant = false;
    if (state == ST_PAUSED) state = ST_PLAYING;
    Serial.println("music: resume");
  } else {
    pauseWant = true;
    Serial.println("music: pause");
  }
  pillDirty = true;
}

static void setDuck(bool on) {
  if (ducked == on) return;
  ducked = on;
  pillDirty = true;
}

static bool takeDirty() {
  bool d = pillDirty;
  pillDirty = false;
  return d;
}

// Audio task: pull 16 kHz mono samples. Returns samples written.
static int pull(int16_t *out, int n) {
  if (!out || n <= 0) return 0;
  if (!audible()) { memset(out, 0, (size_t)n * 2); return 0; }
  size_t need = (size_t)n * 2;
  size_t got = pcm.read((uint8_t *)out, need);
  int samples = (int)(got / 2);
  if (samples < n) memset(out + samples, 0, (size_t)(n - samples) * 2);
  return samples;
}

static bool pillHit(int x, int y) {
  if (!pillVisible()) return false;
  return y >= 392 && y <= 430 && x >= 70 && x <= 396;
}

struct Stream {
  HTTPClient http;
  NetworkClientSecure tls;
  NetworkClient plain;
  NetworkClient *stream = nullptr;
  bool https = false;
  int metaInt = 0;
  int metaLeft = 0;
  bool inMeta = false;
  int metaNeed = 0;
};

static void closeStream(Stream &s) {
  s.http.end();
  s.tls.stop();
  s.plain.stop();
  s.stream = nullptr;
}

static bool openStream(Stream &s, const char *url) {
  closeStream(s);
  s.https = !strncmp(url, "https://", 8);
  s.metaInt = s.metaLeft = s.metaNeed = 0;
  s.inMeta = false;
  s.http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  s.http.setTimeout(8000);
  s.http.setUserAgent("JarvisDeskbot/1.0");
  s.http.setReuse(false);
  bool ok = false;
  if (s.https) {
    s.tls.setInsecure();
    s.tls.setHandshakeTimeout(12);
    s.tls.setTimeout(8);
    ok = s.http.begin(s.tls, url);
  } else {
    ok = s.http.begin(s.plain, url);
  }
  if (!ok) return false;
  s.http.addHeader("Icy-MetaData", "1");
  s.http.addHeader("Accept", "*/*");
  const char *want[] = { "icy-metaint", "icy-name" };
  s.http.collectHeaders(want, 2);
  int code = s.http.GET();
  if (code != 200) {
    Serial.printf("music: HTTP %d for stream\n", code);
    closeStream(s);
    return false;
  }
  String mi = s.http.header("icy-metaint");
  s.metaInt = mi.length() ? mi.toInt() : 0;
  s.metaLeft = s.metaInt;
  String icy = s.http.header("icy-name");
  if (icy.length() && !strcmp(nowTitle, "STREAM")) {
    char tmp[28];
    strlcpy(tmp, icy.c_str(), sizeof(tmp));
    setTitle(tmp);
  }
  s.stream = s.http.getStreamPtr();
  Serial.printf("music: stream open metaint=%d\n", s.metaInt);
  return s.stream != nullptr;
}

static int readAudio(Stream &s, uint8_t *dst, int cap) {
  if (!s.stream) return -1;
  int wrote = 0;
  uint32_t t0 = millis();
  while (wrote < cap && millis() - t0 < 40) {
    if (!s.http.connected() && !s.stream->available()) return wrote ? wrote : -1;
    int avail = s.stream->available();
    if (avail <= 0) { delay(2); continue; }
    if (s.metaInt > 0) {
      if (s.inMeta) {
        if (s.metaNeed <= 0) {
          int lb = s.stream->read();
          if (lb < 0) break;
          s.metaNeed = lb * 16;
          if (s.metaNeed == 0) { s.inMeta = false; s.metaLeft = s.metaInt; }
          continue;
        }
        int n = s.metaNeed;
        if (n > avail) n = avail;
        while (n-- > 0) { if (s.stream->read() < 0) break; s.metaNeed--; }
        if (s.metaNeed <= 0) { s.inMeta = false; s.metaLeft = s.metaInt; }
        continue;
      }
      int n = cap - wrote;
      if (n > s.metaLeft) n = s.metaLeft;
      if (n > avail) n = avail;
      int r = s.stream->readBytes(dst + wrote, n);
      if (r <= 0) break;
      wrote += r;
      s.metaLeft -= r;
      if (s.metaLeft <= 0) s.inMeta = true;
    } else {
      int n = cap - wrote;
      if (n > avail) n = avail;
      int r = s.stream->readBytes(dst + wrote, n);
      if (r <= 0) break;
      wrote += r;
    }
  }
  return wrote;
}

static void pushResampled(const int16_t *pcmIn, int samples, int channels, int hz, float &phase, int16_t &prev) {
  if (samples <= 0 || channels <= 0 || hz <= 0) return;
  int frames = samples / channels;
  float step = (float)hz / (float)OUT_HZ;
  for (int i = 0; i < frames; i++) {
    int32_t mix = pcmIn[i * channels];
    if (channels > 1) mix = (mix + pcmIn[i * channels + 1]) / 2;
    int16_t cur = (int16_t)mix;
    while (phase < 1.f) {
      float a = (float)prev + ((float)cur - (float)prev) * phase;
      int16_t s = (int16_t)a;
      if (pcm.space() >= 2) pcm.write((uint8_t *)&s, 2);
      phase += step;
    }
    phase -= 1.f;
    prev = cur;
  }
}

static void task(void *) {
  uint8_t *mp3 = (uint8_t *)heap_caps_malloc(MP3_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  int16_t *frame = (int16_t *)heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  mp3dec_t *dec = (mp3dec_t *)heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!dec) dec = (mp3dec_t *)heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!mp3 || !frame || !dec) {
    Serial.println("music: alloc failed");
    vTaskDelete(nullptr);
    return;
  }
  Stream st;
  int mp3Len = 0;
  float phase = 0;
  int16_t prev = 0;
  char openUrl[192] = "";
  for (;;) {
    if (stopWant) {
      stopWant = false;
      playWant = false;
      closeStream(st);
      pcm.skip(pcm.used());
      mp3Len = 0;
      openUrl[0] = 0;
      state = ST_STOPPED;
      pillDirty = true;
    }
    if (playWant) {
      playWant = false;
      closeStream(st);
      pcm.skip(pcm.used());
      mp3Len = 0;
      phase = 0; prev = 0;
      mp3dec_init(dec);
      strlcpy(openUrl, wantUrl, sizeof(openUrl));
      state = ST_CONNECTING;
      if (WiFi.status() != WL_CONNECTED || !openStream(st, openUrl)) {
        state = ST_ERROR;
        strlcpy(errNote, "stream failed", sizeof(errNote));
        pillDirty = true;
        Serial.println("music: connect failed");
      } else {
        state = pauseWant ? ST_PAUSED : ST_PLAYING;
        pillDirty = true;
      }
    }
    if (state == ST_PLAYING || state == ST_PAUSED) {
      if (pauseWant) state = ST_PAUSED;
      else if (state == ST_PAUSED && !pauseWant) state = ST_PLAYING;
      if (WiFi.status() != WL_CONNECTED) {
        closeStream(st);
        state = ST_ERROR;
        pillDirty = true;
        delay(50);
        continue;
      }
      // Keep a little decoded audio ready, but never spin: leave CPU for UI / websocket.
      if (state == ST_PLAYING && !ducked && pcm.used() < PCM_RING / 2) {
        if (mp3Len < (int)MP3_BUF / 2) {
          int n = readAudio(st, mp3 + mp3Len, (int)MP3_BUF - mp3Len);
          if (n < 0) {
            Serial.println("music: stream dropped, reconnecting");
            closeStream(st);
            delay(200);
            if (!openStream(st, openUrl)) { state = ST_ERROR; pillDirty = true; }
            mp3Len = 0;
            continue;
          }
          mp3Len += n;
        }
        int skip = 0;
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        int samples = mp3dec_decode_frame(dec, mp3, mp3Len, frame, &info);
        if (info.frame_bytes > 0) {
          skip = info.frame_bytes;
          if (samples > 0) pushResampled(frame, samples * info.channels, info.channels, info.hz, phase, prev);
        } else if (mp3Len > 2048) {
          skip = 1;   // resync
        }
        if (skip > 0) {
          if (skip > mp3Len) skip = mp3Len;
          memmove(mp3, mp3 + skip, mp3Len - skip);
          mp3Len -= skip;
        }
      } else {
        delay(8);
      }
    } else {
      delay(20);
    }
  }
}

static void begin() {
  if (!pcm.init(PCM_RING)) Serial.println("music: PCM ring alloc failed");
  startTaskPsram(task, "music", 20480, 2, 1);
}

}  // namespace music
