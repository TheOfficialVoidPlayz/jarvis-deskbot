// Modified for the Jarvis Deskbot fork: the barge-in comment names Jarvis.
#include <Wire.h>
// Full-duplex audio for Waveshare ESP32-S3-Touch-AMOLED-1.75.
// Pins (HARDWARE_REFERENCE.md + BSP esp32_s3_touch_amoled_1_75.h): MCLK 42, BCLK 9, WS 45, DOUT 8 (ES8311), DIN 10 (ES7210), PA 46.
// I2S layout reproduces what the BSP/esp_codec_dev end up with for "ES8311 playback + ES7210 4-slot TDM capture":
//   TX = STD Philips stereo, 16-bit data in 32-bit slots; RX = TDM 4 x 16-bit slots (ws width 32, left aligned);
//   both 16 kHz, MCLK = 256 fs, I2S0 full duplex (RX shares TX BCLK/WS). RX slot order: MIC1, MIC3(ref), MIC2, MIC4.
#pragma once
#include <Arduino.h>
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_aec.h"
#include "es8311.h"
#include "es7210_mini.h"
#include "ring.h"
#include "config.h"
#include "music.h"
#include <Preferences.h>
#include <math.h>
#include <string.h>
#include <strings.h>

#define AUD_RATE      16000
#define PIN_MCLK      42
#define PIN_BCLK      9
#define PIN_WS        45
#define PIN_DOUT      8
#define PIN_DIN       10
#define PIN_PA        46
#define SPK_VOLUME    80      // ES8311 0..100 (BSP default 80)

// Echo handling: 1 = AEC (esp-sr) with the hardware loopback reference + residual gate while speaking
//                0 = half duplex: uplink muted while the speaker plays (+ tail)
#ifndef ECHO_MODE
#define ECHO_MODE 1
#endif
#define PLAY_TAIL_MS  250     // speaker considered active this long after the last non-silent sample
#define PLAY_PREBUF_MS 250   // jitter buffer before the first sample of each response
#define PLAY_REBUF_MS  400   // after the 1st mid-response underrun refill this much; doubles per further underrun (max 3 s)
#define PLAY_REBUF_MAX 3000
#define I2S_LATE_US  80000   // audio loop period above this risks TX DMA (6x16 ms = 96 ms) running dry

namespace audio {
static i2s_chan_handle_t tx = nullptr, rx = nullptr;
static aec_handle_t *aec = nullptr;
static int chunk = 256;                     // samples per processing block (AEC chunk)
Ring up, play;                              // uplink (16 kHz PCM16 mono), playback (same)
static volatile bool flushPlay = false;     // set by net task on barge-in
static volatile bool playing = false;       // speaker producing audio (incl. tail)
static volatile float level = 0;            // 0..1 playback envelope for the talking face
static volatile float micLevel = 0;         // 0..1 mic envelope for the listening face
static float micEnv = 0;
static volatile uint32_t lastLoudPlayMs = 0;
static volatile bool uplinkEnabled = false; // net task: session ready
static volatile bool micMuted = false;       // long-press / face-down privacy: do not enqueue mic audio
static volatile float band[4] = {0, 0, 0, 0}; // low / low-mid / high-mid / high envelopes for the Arc Reactor
static es8311_handle_t codec = nullptr;
static volatile int volWant = SPK_VOLUME;
static volatile int volNow = SPK_VOLUME;
static volatile bool volDirty = false;
static volatile bool chimeWant = false;
static int chimeLeft = 0, chimePhase = 0, chimeNote = 0;
static int nightVolSave = -1;
static volatile bool wakeReq = false;       // local energy wake while disconnected
static volatile bool drainAll = false;      // response.done received: play the tail even if < prebuffer
// stats (reset by status printer)
static volatile float stMic = 0, stRef = 0, stOut = 0; static volatile int stRefClip = 0, stUnderrun = 0, stUpDrop = 0;
// playback health: st* reset every status line; tot* since boot; rs* per response (printed by voice on done)
static volatile uint32_t stStarveMs = 0, stLoopMaxUs = 0, stWrMaxUs = 0, stI2sLate = 0, stPlayMinMs = 0xFFFFFFFF;
static volatile uint32_t totUnderrun = 0, totStarveMs = 0, totI2sLate = 0;
static volatile uint32_t rsUnderrun = 0, rsStarveMs = 0, rsPlayedMs = 0, rsPlayMinMs = 0xFFFFFFFF, rsLoopMaxUs = 0;
static volatile bool respStart = false;   // voice: response.created -> fresh prebuffer + per-response counters
static volatile uint32_t stAecUs = 0, stPass = 0, stChunks = 0, stGate = 0, wakes = 0;
static volatile float floorRms = 20.f;       // ambient level estimate (post-AEC RMS)
static bool ok = false;
static int codecAttempt = 0;   // attempt on which ES8311 init succeeded (0 = failed / not yet)
// Runtime mic sensitivity (1..100). Audio task reads the live gain / gate / VAD values.
static volatile uint8_t sensPct = MIC_SENS_DEFAULT;
static volatile float liveGain = MIC_GAIN;
static volatile float liveGate = (float)MIC_GATE_THRESHOLD;
static volatile float liveVad = VAD_THRESHOLD;
static volatile bool vadDirty = false;      // voice task: send a live turn_detection session.update
static float hpfMicX = 0, hpfMicY = 0, hpfRefX = 0, hpfRefY = 0;
static float gateEnv = MIC_GATE_ATTEN;
static Preferences micPrefs;
static bool micPrefsOk = false;
static void loadSensitivity();
static void logMic(const char *why);
// ---- debug capture: raw 4-slot RX frames (pre-AEC) for offline checks, triggered over serial ----
static int16_t *dumpBuf = nullptr; static volatile size_t dumpFrames = 0, dumpWant = 0;

static bool initI2S() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = 6; cc.dma_frame_num = 256; cc.auto_clear = true;
  if (i2s_new_channel(&cc, &tx, &rx) != ESP_OK) return false;
  i2s_std_config_t s = {};
  s.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUD_RATE); s.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  s.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  s.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT; s.slot_cfg.ws_width = 32;
  s.gpio_cfg = { (gpio_num_t)PIN_MCLK, (gpio_num_t)PIN_BCLK, (gpio_num_t)PIN_WS, (gpio_num_t)PIN_DOUT, I2S_GPIO_UNUSED, {false, false, false} };
  i2s_tdm_config_t t = {};
  t.clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(AUD_RATE); t.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
  t.slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                 (i2s_tdm_slot_mask_t)(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3));
  t.slot_cfg.total_slot = 4; t.slot_cfg.ws_width = 32; t.slot_cfg.left_align = true; t.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_16BIT;
  t.gpio_cfg = { (gpio_num_t)PIN_MCLK, (gpio_num_t)PIN_BCLK, (gpio_num_t)PIN_WS, I2S_GPIO_UNUSED, (gpio_num_t)PIN_DIN, {false, false, false} };
  if (i2s_channel_init_std_mode(tx, &s) != ESP_OK) { Serial.println("audio: TX std init failed"); return false; }
  if (i2s_channel_init_tdm_mode(rx, &t) != ESP_OK) { Serial.println("audio: RX tdm init failed"); return false; }
  if (i2s_channel_enable(tx) != ESP_OK || i2s_channel_enable(rx) != ESP_OK) { Serial.println("audio: enable failed"); return false; }
  return true;
}

#define ES8311_TRIES 5
#define I2C_SDA_PIN 15        // board I2C (HARDWARE_REFERENCE.md): SDA 15, SCL 14, shared with ES7210/QMI8658/TCA9554
#define I2C_SCL_PIN 14
// Recover a stuck I2C bus: release the driver, clock SCL 9x so a slave holding SDA low finishes its byte, send STOP, re-init.
static void i2cBusReset() {
  Wire.end();
  pinMode(I2C_SDA_PIN, INPUT_PULLUP); pinMode(I2C_SCL_PIN, OUTPUT_OPEN_DRAIN); digitalWrite(I2C_SCL_PIN, HIGH); delayMicroseconds(10);
  for (int i = 0; i < 9 && digitalRead(I2C_SDA_PIN) == LOW; i++) { digitalWrite(I2C_SCL_PIN, LOW); delayMicroseconds(10); digitalWrite(I2C_SCL_PIN, HIGH); delayMicroseconds(10); }
  pinMode(I2C_SDA_PIN, OUTPUT_OPEN_DRAIN); digitalWrite(I2C_SDA_PIN, LOW); delayMicroseconds(10); digitalWrite(I2C_SDA_PIN, HIGH); delayMicroseconds(10);  // STOP
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN); Wire.setClock(400000);
}
// Call after Wire.begin(), before anything else uses I2C concurrently.
static bool begin() {
  if (!up.init(256 * 1024) || !play.init(2 * 1024 * 1024)) { Serial.println("audio: PSRAM ring alloc failed"); return false; }
  pinMode(PIN_PA, OUTPUT); digitalWrite(PIN_PA, LOW);
  if (!initI2S()) return false;                       // MCLK must run before codec init
  delay(10);
  const es8311_clock_config_t clk = { false, false, true, AUD_RATE * 256, AUD_RATE };
  es8311_handle_t es = nullptr;
  for (int attempt = 1; attempt <= ES8311_TRIES; attempt++) {     // occasional I2C error right after reset left the board mute
    es = es8311_create(0, ES8311_ADDRRES_0);
    if (es && es8311_init(es, &clk, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) == ESP_OK) {
      codecAttempt = attempt; Serial.printf("audio: ES8311 init ok (attempt %d/%d)\n", attempt, ES8311_TRIES); break;
    }
    Serial.printf("audio: ES8311 init failed (attempt %d/%d), resetting I2C bus\n", attempt, ES8311_TRIES);
    if (es) { es8311_delete(es); es = nullptr; }
    if (attempt < ES8311_TRIES) { i2cBusReset(); delay(20 * attempt); }
  }
  if (!es) { Serial.println("audio: ES8311 init failed after retries"); return false; }
  codec = es;
  volWant = volNow = SPK_VOLUME;
  es8311_voice_volume_set(es, SPK_VOLUME, NULL);
  if (!es7210::begin(es7210::MIC1 | es7210::MIC2 | es7210::MIC3, MIC_GAIN_DB, REF_GAIN_DB)) { Serial.println("audio: ES7210 init failed"); return false; }
  digitalWrite(PIN_PA, HIGH);                         // NS4150B enable, active high (BSP pa_reverted=false)
#if ECHO_MODE == 1
  aec = aec_create(AUD_RATE, 4, 1, AEC_MODE_VOIP_LOW_COST);
  if (!aec) { Serial.println("audio: aec_create failed"); return false; }
  chunk = aec_get_chunksize(aec);
#endif
  Serial.printf("audio: ES8311+ES7210 ok, 16 kHz, TDM 4 slots, echo=%s chunk=%d\n", ECHO_MODE == 1 ? "AEC+gate" : "half-duplex", chunk);
  loadSensitivity();
  logMic("boot");
  ok = true; return true;
}

static inline float rms(const int16_t *x, int n) { float s = 0; for (int i = 0; i < n; i++) { float v = x[i]; s += v * v; } return sqrtf(s / n); }   // FPU float (double is soft-float on S3)

static inline int16_t hpfStep(int16_t x, float &x1, float &y1) {
  float y = (float)x - x1 + MIC_HPF_R * y1;
  x1 = (float)x; y1 = y;
  if (y > 32767.f) y = 32767.f;
  if (y < -32768.f) y = -32768.f;
  return (int16_t)y;
}
static void hpfBlock(int16_t *x, int n, float &x1, float &y1) {
  for (int i = 0; i < n; i++) x[i] = hpfStep(x[i], x1, y1);
}

static const char *sensName() {
  uint8_t p = sensPct;
  if (p <= 33) return "low";
  if (p <= 66) return "medium";
  return "high";
}
static uint8_t sensitivity() { return sensPct; }
static float vadThreshold() { return liveVad; }
static int vadPrefixMs() { return VAD_PREFIX_MS; }
static int vadSilenceMs() { return VAD_SILENCE_MS; }
static float gateThreshold() { return liveGate; }
static float micGain() { return liveGain; }

static void applySensitivity(uint8_t pct, bool persist) {
  if (pct < 1) pct = 1;
  if (pct > 100) pct = 100;
  float t = pct / 100.f;
  // Higher percent = more sensitive: more digital gain, lower gate, lower server VAD threshold.
  liveGain = MIC_GAIN * (0.62f + 0.76f * t);                 // 50% -> 1.00x MIC_GAIN
  liveGate = (float)MIC_GATE_THRESHOLD * (1.42f - 0.84f * t); // 50% -> 1.00x gate
  liveVad = 0.74f - 0.28f * t;                                // 50% -> 0.60
  if (liveVad < 0.45f) liveVad = 0.45f;
  if (liveVad > 0.80f) liveVad = 0.80f;
  if (liveGate < 70.f) liveGate = 70.f;
  sensPct = pct;
  vadDirty = true;
  if (persist && micPrefsOk) micPrefs.putUChar("sens", pct);
  Serial.printf("mic: sensitivity %s/%u gain %.2f gate %.0f vad %.2f pga %.1f dB floor %.0f hpf %d Hz hang %d ms\n",
                sensName(), (unsigned)pct, (float)liveGain, (float)liveGate, (float)liveVad,
                MIC_GAIN_DB, (float)floorRms, MIC_HPF_HZ, MIC_GATE_HANG_MS);
}

static int parseSensitivity(const char *s) {
  if (!s || !s[0]) return -1;
  while (*s == ' ' || *s == '"' || *s == '\'') s++;
  if (!strncasecmp(s, "low", 3) || !strcasecmp(s, "quiet") || !strcasecmp(s, "down") ||
      !strcasecmp(s, "lower") || !strcasecmp(s, "decrease") || !strcasecmp(s, "reduce")) return MIC_SENS_LOW;
  if (!strncasecmp(s, "med", 3) || !strcasecmp(s, "normal") || !strcasecmp(s, "default")) return MIC_SENS_MED;
  if (!strncasecmp(s, "high", 4) || !strcasecmp(s, "up") || !strcasecmp(s, "max") ||
      !strcasecmp(s, "raise") || !strcasecmp(s, "higher") || !strcasecmp(s, "increase")) return MIC_SENS_HIGH;
  char *end = nullptr;
  float v = strtof(s, &end);
  if (end == s) return -1;
  if (v > 0.f && v <= 1.f) v *= 100.f;          // 0.7 -> 70%
  int pct = (int)lroundf(v);
  if (pct < 1) pct = 1;
  if (pct > 100) pct = 100;
  return pct;
}

static bool setSensitivityLevel(const char *level) {
  int pct = parseSensitivity(level);
  if (pct < 0) return false;
  applySensitivity((uint8_t)pct, true);
  return true;
}
static bool setSensitivityPercent(int pct) {
  if (pct < 1 || pct > 100) return false;
  applySensitivity((uint8_t)pct, true);
  return true;
}

static void loadSensitivity() {
  micPrefsOk = micPrefs.begin("jmic", false);
  uint8_t pct = MIC_SENS_DEFAULT;
  if (micPrefsOk) pct = micPrefs.getUChar("sens", MIC_SENS_DEFAULT);
  else Serial.println("mic: NVS open failed, using medium sensitivity");
  applySensitivity(pct, false);
}

static void logMic(const char *why) {
  Serial.printf("mic: %s sens %s/%u gain %.2f pga %.1f dB adc %.1f dB gate %.0f floor %.0f vad %.2f prefix %d ms silence %d ms hpf %d Hz\n",
                why ? why : "state", sensName(), (unsigned)sensPct, (float)liveGain, MIC_GAIN_DB, MIC_ADC_DB,
                (float)liveGate, (float)floorRms, (float)liveVad, VAD_PREFIX_MS, VAD_SILENCE_MS, MIC_HPF_HZ);
}

static void setVolume(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  volWant = pct; volDirty = true;
}
static int volume() { return volNow; }
static void requestChime() { chimeWant = true; }

// ES8311 lives on the shared I2C bus. Call from the IMU task (or loop when the IMU is absent).
static void applyVolumeIfNeeded() {
  if (!volDirty || !codec) return;
  int v = volWant;
  volDirty = false;
  if (es8311_voice_volume_set(codec, v, NULL) == ESP_OK) volNow = v;
}

static void feedBands(const int16_t *x, int n, float env) {
  float lp = 0, hp = 0, e0 = 0, e1 = 0, e2 = 0, e3 = 0;
  for (int i = 0; i < n; i++) {
    float s = (float)x[i];
    lp += 0.08f * (s - lp);
    float mid = s - lp;
    hp += 0.35f * (mid - hp);
    float hi = mid - hp;
    e0 += lp * lp; e1 += mid * mid; e2 += hp * hp; e3 += hi * hi;
  }
  float inv = n > 0 ? 1.f / (float)n : 0;
  float t0 = fminf(1.f, sqrtf(e0 * inv) / 3500.f);
  float t1 = fminf(1.f, sqrtf(e1 * inv) / 2800.f);
  float t2 = fminf(1.f, sqrtf(e2 * inv) / 2200.f);
  float t3 = fminf(1.f, sqrtf(e3 * inv) / 1800.f);
  float mix = env;
  band[0] = band[0] + ((t0 > mix ? t0 : mix * 0.6f) - band[0]) * 0.35f;
  band[1] = band[1] + (t1 - band[1]) * 0.35f;
  band[2] = band[2] + (t2 - band[2]) * 0.40f;
  band[3] = band[3] + (t3 - band[3]) * 0.45f;
}

// Two-note Stark chime mixed into the speaker without touching I2C.
static void mixChime(int16_t *stereo, int n) {
  if (chimeWant) {
    chimeWant = false; chimeNote = 0; chimeLeft = AUD_RATE * 180 / 1000; chimePhase = 0;
  }
  if (chimeLeft <= 0 && chimeNote == 0) return;
  static const float HZ[3] = { 784.f, 988.f, 1318.f };  // G5 B5 E6
  for (int i = 0; i < n; i++) {
    if (chimeLeft <= 0) {
      chimeNote++;
      if (chimeNote >= 3) { chimeNote = 0; chimeLeft = 0; break; }
      chimeLeft = AUD_RATE * 160 / 1000; chimePhase = 0;
    }
    float t = (float)chimePhase / (float)AUD_RATE;
    float env = 1.f;
    int total = AUD_RATE * 160 / 1000;
    int done = total - chimeLeft;
    if (done < 80) env = done / 80.f;
    if (chimeLeft < 400) env *= chimeLeft / 400.f;
    int16_t s = (int16_t)(sinf(2.f * 3.14159265f * HZ[chimeNote] * t) * 9000.f * env);
    int a = stereo[2 * i] + s; if (a > 32767) a = 32767; if (a < -32768) a = -32768;
    stereo[2 * i] = stereo[2 * i + 1] = (int16_t)a;
    chimePhase++; chimeLeft--;
  }
}

static void task(void *) {
  int16_t *rxb = (int16_t *)heap_caps_malloc(chunk * 4 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  int16_t *txb = (int16_t *)heap_caps_malloc(chunk * 2 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  int16_t *mic = (int16_t *)heap_caps_aligned_alloc(16, chunk * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  int16_t *ref = (int16_t *)heap_caps_aligned_alloc(16, chunk * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  int16_t *out = (int16_t *)heap_caps_aligned_alloc(16, chunk * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  int16_t *pb  = (int16_t *)heap_caps_malloc(chunk * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  bool started = false; int loud = 0, gap = 0, gateRun = 0; uint32_t gateUntil = 0; float env = 0, refEnv = 0, pkEnv = 0;
  bool everStarted = false; uint32_t lastIter = 0, rebufMs = PLAY_REBUF_MS;
  for (;;) {
    size_t got = 0;
    if (i2s_channel_read(rx, rxb, chunk * 8, &got, pdMS_TO_TICKS(200)) != ESP_OK || got < (size_t)chunk * 8) continue;
    { uint32_t nowUs = micros(); if (lastIter) { uint32_t per = nowUs - lastIter;   // RX and TX share the clock: one RX chunk per TX chunk
        if (per > stLoopMaxUs) stLoopMaxUs = per; if (per > rsLoopMaxUs) rsLoopMaxUs = per;
        if (per > I2S_LATE_US) { stI2sLate = stI2sLate + 1; totI2sLate = totI2sLate + 1; } } lastIter = nowUs; }
    if (dumpWant && dumpBuf) { size_t n = min((size_t)chunk, dumpWant - dumpFrames); memcpy(dumpBuf + dumpFrames * 4, rxb, n * 8); dumpFrames = dumpFrames + n; if (dumpFrames >= dumpWant) dumpWant = 0; }
    int clip = 0;
    for (int i = 0; i < chunk; i++) { mic[i] = rxb[4 * i + 0]; ref[i] = rxb[4 * i + 1]; if (ref[i] > 32000 || ref[i] < -32000) clip++; }
    hpfBlock(mic, chunk, hpfMicX, hpfMicY);   // strip DC bias, desk rumble, fan hum before AEC / VAD
    hpfBlock(ref, chunk, hpfRefX, hpfRefY);   // same filter on the playback reference so AEC stays matched
    uint32_t t0 = micros();
#if ECHO_MODE == 1
    aec_process(aec, mic, ref, out);
#else
    memcpy(out, mic, chunk * 2);
#endif
    stAecUs = micros() - t0;
    // ---- playback ----
    if (flushPlay) { play.skip(play.used()); flushPlay = false; started = false; everStarted = false; }
    if (respStart) { respStart = false; everStarted = false; rebufMs = PLAY_REBUF_MS; rsUnderrun = rsStarveMs = rsPlayedMs = rsLoopMaxUs = 0; rsPlayMinMs = 0xFFFFFFFF; }
    size_t need = chunk * 2;
    const uint32_t chunkMs = chunk * 1000 / AUD_RATE;
    size_t gate = (size_t)(everStarted ? rebufMs : PLAY_PREBUF_MS) * AUD_RATE / 1000 * 2;
    if (!started && (play.used() >= gate || (drainAll && play.used() > 0))) { started = true; everStarted = true; }
    size_t n = 0;
    if (started) {
      uint32_t bufMs = play.used() / 32; if (!drainAll) { if (bufMs < stPlayMinMs) stPlayMinMs = bufMs; if (bufMs < rsPlayMinMs) rsPlayMinMs = bufMs; }
      n = play.read((uint8_t *)pb, need);
      if (n) rsPlayedMs = rsPlayedMs + chunkMs;
      if (n < need) {
        if (!drainAll) {   // ran dry mid-response (network slower than real time): count it and rebuffer
          if (n == 0 || play.used() == 0) { stUnderrun = stUnderrun + 1; totUnderrun = totUnderrun + 1; rsUnderrun = rsUnderrun + 1;
            if (rsUnderrun > 1) rebufMs = min<uint32_t>(rebufMs * 2, PLAY_REBUF_MAX); }   // slow link: fewer, longer refills
          started = false;
        } else started = play.used() > 0;
      }
    } else if (everStarted && !drainAll) {   // waiting for refill mid-response = audible gap
      stStarveMs = stStarveMs + chunkMs; totStarveMs = totStarveMs + chunkMs; rsStarveMs = rsStarveMs + chunkMs;
    }
    if (n < need) memset((uint8_t *)pb + n, 0, need - n);
    float pr = rms(pb, chunk);
    for (int i = 0; i < chunk; i++) { txb[2 * i] = pb[i]; txb[2 * i + 1] = pb[i]; }
    // Mix internet radio after measuring TTS RMS so radio does not look like Jarvis speaking.
    if (music::audible() && chunk <= 512) {
      static int16_t radioPcm[512];
      music::pull(radioPcm, chunk);
      for (int i = 0; i < chunk; i++) {
        int a = (int)txb[2 * i] + (int)radioPcm[i];
        if (a > 32767) a = 32767;
        if (a < -32768) a = -32768;
        txb[2 * i] = txb[2 * i + 1] = (int16_t)a;
      }
    }
    mixChime(txb, chunk);
    uint32_t tw = micros(); size_t w = 0; i2s_channel_write(tx, txb, chunk * 4, &w, pdMS_TO_TICKS(100)); tw = micros() - tw;
    if (tw > stWrMaxUs) stWrMaxUs = tw;
    uint32_t now = millis();
    if (pr > 200) lastLoudPlayMs = now;
    playing = (now - lastLoudPlayMs) < PLAY_TAIL_MS;
    float tgt = fminf(1.f, pr / 5000.f); env += (tgt - env) * (tgt > env ? 0.6f : 0.2f); level = env;
    // ---- uplink ----
    float mr = rms(mic, chunk), rr = rms(ref, chunk), orr = rms(out, chunk);
    refEnv = rr > refEnv ? rr : refEnv * 0.9f;            // ref peak-hold, ~150 ms decay (covers echo tail)
    stMic = fmaxf(stMic, mr); stRef = fmaxf(stRef, rr); stOut = fmaxf(stOut, orr); stRefClip = stRefClip + clip;
    bool pass = true;
#if ECHO_MODE == 1
    if (playing && orr < fmaxf((float)BARGE_MIN, BARGE_REF * refEnv)) pass = false;   // residual-echo gate; loud near speech still barges in
#else
    if (playing) pass = false;
#endif
    if (!pass) memset(out, 0, chunk * 2);
    else {
      int pk = 0; for (int i = 0; i < chunk; i++) { int a = abs(out[i]); if (a > pk) pk = a; }
      pkEnv = pk > pkEnv ? pk : pkEnv * 0.995f;                          // fast attack, ~3 s release
      float g = fminf(liveGain, 20000.f / fmaxf(1.f, pkEnv));
      for (int i = 0; i < chunk; i++) {
        float v = out[i] * g;
        // Soft clip above ~-4 dBFS so loud desk speech stays round instead of hard-edged.
        float a = fabsf(v);
        if (a > 20000.f) {
          float over = (a - 20000.f) / 12767.f;
          a = 20000.f + 12767.f * tanhf(over);
          v = v < 0.f ? -a : a;
        }
        if (v > 32767.f) v = 32767.f;
        if (v < -32768.f) v = -32768.f;
        out[i] = (int16_t)v;
      }
    }
    stPass = stPass + (pass ? 1 : 0); stChunks = stChunks + 1;
    // Adaptive noise floor: fall quickly, rise slowly, and freeze while the gate is open so speech
    // does not inflate the floor. Wake / gate thresholds ride on top of this estimate.
    bool gateOpen = (int32_t)(now - gateUntil) < 0;
    if (!playing && !gateOpen) {
      if (orr < floorRms) floorRms = floorRms + (orr - floorRms) * 0.25f;
      else floorRms = floorRms + (orr - floorRms) * 0.004f;
    }
    if (floorRms < 8.f) floorRms = 8.f;
    if (!uplinkEnabled && !playing && !micMuted) {
      float thr = fmaxf((float)WAKE_MIN_RMS, WAKE_FLOOR_X * floorRms);
      if (orr > thr) { loud++; gap = 0; } else if (loud && ++gap > 2) { loud = 0; gap = 0; }
      if (loud * chunk >= AUD_RATE * WAKE_SUSTAIN_MS / 1000) { wakeReq = true; wakes = wakes + 1; loud = 0; gap = 0; }
    } else { loud = 0; gap = 0; }
    // Smooth noise gate with hysteresis + hangover. Closed-gate audio is attenuated so room hum
    // stays quiet for both xAI Realtime and the Arc Reactor visualizer.
    float openThr = fmaxf(liveGate, MIC_GATE_FLOOR_X * floorRms);
    float closeThr = openThr * MIC_GATE_HYST;
    if (pass && !playing) {
      bool loudChunk = gateOpen ? (orr > closeThr) : (orr > openThr);
      if (loudChunk) { if (++gateRun >= MIC_GATE_OPEN_CH) gateUntil = now + MIC_GATE_HANG_MS; }
      else gateRun = 0;
      gateOpen = (int32_t)(now - gateUntil) < 0;
      float want = gateOpen ? 1.f : MIC_GATE_ATTEN;
      gateEnv += (want - gateEnv) * (want > gateEnv ? MIC_GATE_ATTACK : MIC_GATE_RELEASE);
      if (gateEnv < 0.999f) { for (int i = 0; i < chunk; i++) out[i] = (int16_t)(out[i] * gateEnv); }
      if (gateOpen) stGate = stGate + 1;
    } else if (!pass) {
      gateEnv = MIC_GATE_ATTEN;
    }
    float gated = rms(out, chunk);
    float mtgt = fminf(1.f, gated / 4000.f);   // speech peaks land near 1 after gain; face / visualizer use this
    micEnv += (mtgt - micEnv) * (mtgt > micEnv ? 0.45f : 0.16f);
    micLevel = micEnv;
    feedBands(playing || pr > 200 ? pb : out, chunk, playing ? env : micEnv);
    if (micMuted) { /* voice task discards anything already queued; do not write speech */ }
    else if (up.space() >= (size_t)chunk * 2) up.write((uint8_t *)out, chunk * 2); else stUpDrop = stUpDrop + 1;
  }
}
}  // namespace audio
