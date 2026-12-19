#pragma once
// CST9217 capacitive touch for the Waveshare ESP32-S3-Touch-AMOLED-1.75.
// Shared onboard I2C (HARDWARE_REFERENCE / pin_config.h): SDA GPIO15, SCL GPIO14,
// address 0x5A, reset GPIO40 (TP_RST), interrupt GPIO11 (TP_INT).
// SensorLib 0.3.1 notes the interrupt is not held low while a finger is down, so
// coordinates are polled with TouchDrvCST92xx. Mirror matches Waveshare's CO5300
// rotation-0 examples (setMaxCoordinates(466, 466) + setMirrorXY(true, true)).
//
// begin() never blocks boot: a missing controller is logged and ignored.
// poll() touches Wire and must run on the task that already owns it (the IMU task,
// or loop() when the IMU did not start). snapshot / takeTap / takeLong / takeDouble /
// takeSwipe are for loop(). A tap is delayed ~280 ms so a double-tap can win.
#include <Arduino.h>
#include <Wire.h>
#include "TouchDrvCSTXXX.hpp"

namespace touch {

static constexpr int PIN_SDA = 15;
static constexpr int PIN_SCL = 14;
static constexpr int PIN_RST = 40;
static constexpr int PIN_INT = 11;
static constexpr int SCREEN = 466;
static constexpr int CX = 233;
static constexpr int CY = 233;
static constexpr uint32_t LONG_MS = 1000;
static constexpr uint32_t CLOCK_LONG_MS = 1500;   // Clock dial: hold to open Jarvis-Setup
static constexpr uint32_t TAP_MIN_MS = 40;
static constexpr int SLOP2 = 28 * 28;          // past this, a press is a drag
static constexpr int SWIPE_DX = 78;            // horizontal travel that counts as a mode swipe
static constexpr uint32_t SWIPE_MS = 650;
static constexpr uint32_t DOUBLE_MS = 280;
static constexpr float GAZE_X = 30.f;          // px, inside the HUD eye-travel clamp
static constexpr float GAZE_Y = 22.f;

static TouchDrvCST92xx drv;
static bool online = false;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static bool finger = false;
static int16_t px = CX, py = CY;
static float gx = 0, gy = 0;
static uint8_t taps = 0, longs = 0, doubles = 0, clockLongs = 0;
static int8_t swipe = 0;                       // -1 left, +1 right, 0 none
static bool pendingTap = false;
static uint32_t pendingTapAt = 0;

struct Snap { bool down; int x, y; float gx, gy; };

static bool ready() { return online; }

static bool begin() {
  online = false;
  drv.setPins(PIN_RST, PIN_INT);
  Wire.setTimeOut(50);   // a missing CST9217 NACKs or times out; setup does not spin
  if (!drv.begin(Wire, CST92XX_SLAVE_ADDRESS, PIN_SDA, PIN_SCL)) {
    Serial.println("touch: CST9217 not found on SDA15/SCL14 - face and voice only");
    return false;
  }
  int16_t rx = 0, ry = 0;
  drv.getResolution(&rx, &ry);
  drv.setMaxCoordinates(SCREEN, SCREEN);
  drv.setMirrorXY(true, true);
  online = true;
  Serial.printf("touch: %s on SDA15/SCL14 rst %d int %d, chip res %dx%d\n",
                drv.getModelName(), PIN_RST, PIN_INT, (int)rx, (int)ry);
  return true;
}

static void publish(bool down, int x, int y) {
  float ngx = 0, ngy = 0;
  if (down) {
    float nx = (x - (float)CX) / (float)CX;
    float ny = (y - (float)CY) / (float)CY;
    if (nx < -1.f) nx = -1.f; else if (nx > 1.f) nx = 1.f;
    if (ny < -1.f) ny = -1.f; else if (ny > 1.f) ny = 1.f;
    ngx = nx * GAZE_X; ngy = ny * GAZE_Y;
  }
  portENTER_CRITICAL(&mux);
  finger = down; px = (int16_t)x; py = (int16_t)y; gx = ngx; gy = ngy;
  portEXIT_CRITICAL(&mux);
}

static Snap snapshot() {
  Snap s;
  portENTER_CRITICAL(&mux);
  s.down = finger; s.x = px; s.y = py; s.gx = gx; s.gy = gy;
  portEXIT_CRITICAL(&mux);
  return s;
}

static bool takeTap() {
  bool hit = false;
  portENTER_CRITICAL(&mux);
  if (taps) { taps--; hit = true; }
  portEXIT_CRITICAL(&mux);
  return hit;
}

static bool takeLong() {
  bool hit = false;
  portENTER_CRITICAL(&mux);
  if (longs) { longs--; hit = true; }
  portEXIT_CRITICAL(&mux);
  return hit;
}

static bool takeClockLong() {
  bool hit = false;
  portENTER_CRITICAL(&mux);
  if (clockLongs) { clockLongs--; hit = true; }
  portEXIT_CRITICAL(&mux);
  return hit;
}

static bool takeDouble() {
  bool hit = false;
  portENTER_CRITICAL(&mux);
  if (doubles) { doubles--; hit = true; }
  portEXIT_CRITICAL(&mux);
  return hit;
}

static int takeSwipe() {
  int dir = 0;
  portENTER_CRITICAL(&mux);
  dir = swipe; swipe = 0;
  portEXIT_CRITICAL(&mux);
  return dir;
}

static void flushPendingTap(uint32_t now) {
  portENTER_CRITICAL(&mux);
  if (pendingTap && now - pendingTapAt >= DOUBLE_MS) {
    pendingTap = false;
    if (taps < 8) taps++;
  }
  portEXIT_CRITICAL(&mux);
}

static int clampScreen(int v) {
  if (v < 0) return 0;
  if (v >= SCREEN) return SCREEN - 1;
  return v;
}

// One sample. Two empty reads in a row count as a lift, so a single missed
// poll in the middle of a drag does not become a tap.
static void poll() {
  if (!online) return;
  int16_t x[1] = {0}, y[1] = {0};
  uint8_t n = drv.getPoint(x, y, 1);
  uint32_t now = millis();
  flushPendingTap(now);
  static bool down = false, moved = false, longFired = false, clockLongFired = false;
  static uint8_t gaps = 0;
  static int x0 = 0, lastX = CX, lastY = CY;
  static int y0 = 0;
  static uint32_t t0 = 0;

  if (n > 0) {
    int sx = clampScreen(x[0]), sy = clampScreen(y[0]);
    gaps = 0;
    if (!down) {
      down = true; moved = false; longFired = false; clockLongFired = false;
      x0 = lastX = sx; y0 = lastY = sy; t0 = now;
    } else {
      int dx = sx - x0, dy = sy - y0;
      if (dx * dx + dy * dy > SLOP2) moved = true;
      lastX = sx; lastY = sy;
      if (!moved && !longFired && now - t0 >= LONG_MS) {
        longFired = true;
        portENTER_CRITICAL(&mux); if (longs < 8) longs++; portEXIT_CRITICAL(&mux);
      }
      if (!moved && !clockLongFired && now - t0 >= CLOCK_LONG_MS) {
        clockLongFired = true;
        portENTER_CRITICAL(&mux); if (clockLongs < 8) clockLongs++; portEXIT_CRITICAL(&mux);
      }
    }
    publish(true, lastX, lastY);
    return;
  }
  if (!down) return;
  if (++gaps < 2) return;
  uint32_t held = now - t0;
  int dx = lastX - x0, dy = lastY - y0;
  int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
  bool isSwipe = adx >= SWIPE_DX && adx > ady + ady / 2 && held <= SWIPE_MS;
  if (isSwipe) {
    portENTER_CRITICAL(&mux);
    swipe = (dx < 0) ? -1 : 1;
    pendingTap = false;
    portEXIT_CRITICAL(&mux);
  } else if (!moved && !longFired && !clockLongFired && held >= TAP_MIN_MS && held < LONG_MS) {
    portENTER_CRITICAL(&mux);
    if (pendingTap && now - pendingTapAt < DOUBLE_MS) {
      pendingTap = false;
      if (doubles < 8) doubles++;
    } else {
      pendingTap = true; pendingTapAt = now;
    }
    portEXIT_CRITICAL(&mux);
  }
  down = false; gaps = 0;
  publish(false, lastX, lastY);
}

}  // namespace touch
