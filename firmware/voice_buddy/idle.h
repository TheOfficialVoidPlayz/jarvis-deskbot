#pragma once
// AMOLED burn-in protection: after IDLE_DIM_SEC of no speech, touch, or timer, dim the panel.
// Night mode, face-down privacy, and user brightness all compose into one hardware level.
#include <Arduino.h>

#ifndef IDLE_DIM_SEC
#define IDLE_DIM_SEC 300
#endif

namespace idle {

static constexpr uint8_t BRI_MIN = 10;
static constexpr uint8_t BRI_MAX = 100;
static constexpr uint8_t NIGHT_BRI = 18;
static constexpr uint8_t DIM_BRI = 12;
static constexpr uint8_t FACE_DOWN_BRI = 8;

static uint8_t userPct = 100;
static bool night = false;
static bool dimmed = false;
static bool faceDown = false;
static uint32_t lastActive = 0;
static uint8_t applied = 255;

static uint8_t clampPct(int p) {
  if (p < BRI_MIN) return BRI_MIN;
  if (p > BRI_MAX) return BRI_MAX;
  return (uint8_t)p;
}

static void begin(uint32_t now) { lastActive = now; dimmed = false; applied = 255; }

static void poke(uint32_t now) {
  lastActive = now;
  if (dimmed) { dimmed = false; Serial.println("idle: wake"); }
}

static void setBrightness(int pct) { userPct = clampPct(pct); }
static uint8_t brightness() { return userPct; }

static void setNight(bool on) { night = on; }
static bool nightOn() { return night; }

static void setFaceDown(bool on) { faceDown = on; }
static bool faceDownOn() { return faceDown; }
static bool isDimmed() { return dimmed; }

static uint8_t targetPct(uint32_t now, bool timerLive) {
  if (!timerLive && IDLE_DIM_SEC > 0 && now - lastActive >= (uint32_t)IDLE_DIM_SEC * 1000u) {
    if (!dimmed) { dimmed = true; Serial.println("idle: dim"); }
  }
  uint8_t p = userPct;
  if (night && p > NIGHT_BRI) p = NIGHT_BRI;
  if (dimmed && p > DIM_BRI) p = DIM_BRI;
  if (faceDown && p > FACE_DOWN_BRI) p = FACE_DOWN_BRI;
  if (p < 4) p = 4;
  return p;
}

// CO5300 WRDISBV is 0..255. Returns true when the panel command should be sent.
static bool hwByte(uint32_t now, bool timerLive, uint8_t &out) {
  uint8_t pct = targetPct(now, timerLive);
  uint8_t hw = (uint8_t)((pct * 255u + 50u) / 100u);
  if (hw < 8) hw = 8;
  out = hw;
  if (hw == applied) return false;
  applied = hw;
  return true;
}

}  // namespace idle
