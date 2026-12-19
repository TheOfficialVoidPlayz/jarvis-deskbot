#pragma once
// QMI8658 physical gestures. Called from the IMU task at IMU_HZ; loop() consumes the flags.
// Face-down uses +Z: on this Waveshare 1.75 the chip faces away from the glass, so glass-on-table reads az ~ +1 g.
#include <Arduino.h>
#include <math.h>

namespace gestures {

static constexpr float SHAKE_G = 0.42f;         // | |a| - 1 | above this counts as a shake sample
static constexpr int SHAKE_NEED = 18;           // ~90 ms at 200 Hz, rejects a single desk knock
static constexpr uint32_t SHAKE_COOL_MS = 1800;
static constexpr float FACE_DOWN_G = 0.72f;
static constexpr float FACE_UP_G = 0.38f;
static constexpr uint32_t FACE_DOWN_MS = 1200;

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool shakeHit = false;
static volatile bool faceDown = false;
static int shakeRun = 0;
static uint32_t lastShake = 0;
static uint32_t downSince = 0;
static bool downLatched = false;

static void feed(float ax, float ay, float az, float gyro, uint32_t now) {
  float mag = sqrtf(ax * ax + ay * ay + az * az);
  float spike = fabsf(mag - 1.f);
  bool shaking = spike > SHAKE_G && gyro > 40.f;
  if (shaking) {
    if (shakeRun < 1000) shakeRun++;
    if (shakeRun >= SHAKE_NEED && now - lastShake >= SHAKE_COOL_MS) {
      lastShake = now; shakeRun = 0;
      portENTER_CRITICAL(&mux); shakeHit = true; portEXIT_CRITICAL(&mux);
    }
  } else if (shakeRun > 0) {
    shakeRun -= 2;
    if (shakeRun < 0) shakeRun = 0;
  }

  bool downNow = az > FACE_DOWN_G && gyro < 80.f;
  bool upNow = az < FACE_UP_G;
  if (downNow) {
    if (!downSince) downSince = now ? now : 1;
    if (!downLatched && now - downSince >= FACE_DOWN_MS) {
      downLatched = true;
      portENTER_CRITICAL(&mux); faceDown = true; portEXIT_CRITICAL(&mux);
    }
  } else {
    downSince = 0;
    if (downLatched && (upNow || az < FACE_DOWN_G - 0.12f)) {
      downLatched = false;
      portENTER_CRITICAL(&mux); faceDown = false; portEXIT_CRITICAL(&mux);
    }
  }
}

static bool takeShake() {
  bool hit = false;
  portENTER_CRITICAL(&mux);
  if (shakeHit) { shakeHit = false; hit = true; }
  portEXIT_CRITICAL(&mux);
  return hit;
}

static bool isFaceDown() {
  bool v;
  portENTER_CRITICAL(&mux); v = faceDown; portEXIT_CRITICAL(&mux);
  return v;
}

}  // namespace gestures
