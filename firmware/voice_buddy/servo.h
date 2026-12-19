#pragma once
// PCA9685 servo control (channels 0/1) on its OWN I2C bus: Wire1 (I2C port 1), SDA GPIO18 / SCL GPIO16 (expansion header
// pins 7/8), 100 kHz. The board's internal bus (Wire, SDA 15 / SCL 14: codecs, PMIC, touch, IMU, expander) is not touched here.
// On this bus the PCA may sit at its default 0x40 (no ES7210 here), so 0x40..0x7F are accepted. Identification reads registers
// this driver never writes (SUBADR1 0x02 = 0xE2, ALLCALLADR 0x05 = 0xE0), so it also works after an ESP-only reset when the PCA
// kept its configured MODE1/PRE_SCALE. 0x70 (all-call) is only a presence hint.
// Conservative limits for unconfirmed servos (likely MG90S): 1500 us center, 1200..1800 us (about +/-30 deg), never endpoints.
// Nothing is driven at boot; the chip is configured on the first command; outputs are released (full OFF) after each move.
#include <Wire.h>
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"

namespace servo {
#define SERVO_SDA 18
#define SERVO_SCL 16
static TwoWire &bus = Wire1;
static const uint16_t US_CENTER = 1500, US_MIN = 1200, US_MAX = 1800;
static const float US_PER_DEG = 10.0f;            // ~MG90S; +/-30 deg = +/-300 us
static const int MAX_DEG = 30;
static uint8_t addr = 0;                          // 0 = no usable PCA9685
static bool allCallSeen = false, inited = false;
static volatile uint32_t i2cErr = 0, moves = 0;
static volatile bool busy = false;
enum Act : uint8_t { A_WIGGLE, A_CENTER, A_ANGLE };
struct Cmd { uint8_t ch; Act act; int8_t deg; };
static QueueHandle_t q = nullptr;
static char lastResult[96] = "";
static bool present() { return addr != 0; }

static bool wr(uint8_t a, uint8_t r, const uint8_t *d, size_t n) {
  bus.beginTransmission(a); bus.write(r); for (size_t i = 0; i < n; i++) bus.write(d[i]);
  uint8_t e = bus.endTransmission(); if (e) i2cErr++; return e == 0;
}
static int rd(uint8_t a, uint8_t r) {
  bus.beginTransmission(a); bus.write(r); if (bus.endTransmission(false)) { i2cErr++; return -1; }
  if (bus.requestFrom((int)a, 1) != 1) { i2cErr++; return -1; } return bus.read();
}
static bool looksLikePca(uint8_t a) { return rd(a, 0x02) == 0xE2 && rd(a, 0x05) == 0xE0; }   // SUBADR1, ALLCALLADR (never written)

// One address probe. slow is set when the bus did not NACK promptly (floating SDA/SCL, nothing wired).
static bool probe(uint8_t a, bool &slow) {
  uint32_t t = millis();
  bus.beginTransmission(a);
  uint8_t e = bus.endTransmission();
  slow = (uint32_t)(millis() - t) >= 12;
  return e == 0;
}

// Boot: look only on the servo bus. The codec/IMU bus is not scanned. Nothing is written.
// A slow first probe means the header is empty, so we stop instead of walking every address.
static bool busOk = false;
static void scan() {
  busOk = bus.begin(SERVO_SDA, SERVO_SCL, 100000);
  if (!busOk) { Serial.println("servo: Wire1 begin on SDA18/SCL16 failed - face and voice only"); return; }
  bus.setTimeOut(15);
  bool slow = false;
  bool ack = probe(0x40, slow);
  if (!ack && slow) { Serial.println("servo: SDA18/SCL16 idle - no PCA9685 wired, face and voice only"); return; }
  if (ack && looksLikePca(0x40)) addr = 0x40;
  else if (!ack) {
    for (uint8_t a = 0x41; a <= 0x7F && !addr; a++) {
      bool s = false;
      bool ok = probe(a, s);
      if (!ok && s) { Serial.println("servo: servo bus stalled, motion disabled"); return; }
      if (a == 0x70) { if (ok) allCallSeen = true; continue; }
      if (ok && looksLikePca(a)) addr = a;
    }
  }
  if (addr) Serial.printf("servo: PCA9685 at 0x%02X on SDA18/SCL16 (SUBADR1/ALLCALLADR ok, MODE1 0x%02X, prescale %d), all-call 0x70 %s; ch 0/1, 50 Hz, %u..%u us\n",
                          addr, rd(addr, 0x00), rd(addr, 0xFE), allCallSeen ? "seen" : "absent", US_MIN, US_MAX);
  else Serial.println("servo: no PCA9685 on SDA18/SCL16 - face and voice only");
}

static bool init() {
  if (inited) return true;
  uint8_t sleep = 0x31;                         // AI | SLEEP | ALLCALL
  uint8_t pre = 121;                            // 25 MHz / (4096 * 50 Hz) - 1 = 121.07
  uint8_t wake = 0x21;                          // AI | ALLCALL, oscillator on
  uint8_t mode2 = 0x04;                         // totem-pole outputs
  uint8_t off[4] = { 0, 0, 0, 0x10 };           // ch0/ch1 full OFF before wake (no pulse)
  bool ok = wr(addr, 0x00, &sleep, 1) && wr(addr, 0xFE, &pre, 1) && wr(addr, 0x01, &mode2, 1) &&
            wr(addr, 0x06, off, 4) && wr(addr, 0x0A, off, 4) && wr(addr, 0x00, &wake, 1);
  delay(2);                                     // oscillator start (>500 us)
  int p = rd(addr, 0xFE);
  Serial.printf("servo: PCA9685 init %s (prescale %d, i2c errors %lu)\n", ok && p == 121 ? "ok" : "FAILED", p, (unsigned long)i2cErr);
  inited = ok && p == 121; return inited;
}
static bool pulse(uint8_t ch, uint16_t us) {    // us = 0 -> release (full OFF)
  uint8_t d[4];
  if (!us) { d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 0x10; }
  else {
    if (us < US_MIN) us = US_MIN; if (us > US_MAX) us = US_MAX;
    uint16_t t = (uint16_t)(((uint32_t)us * 4096UL + 9994UL) / 19988UL);   // period = 4096 * 122 / 25 MHz = 19.988 ms (50.03 Hz)
    d[0] = 0; d[1] = 0; d[2] = t & 0xFF; d[3] = (t >> 8) & 0x0F;
  }
  return wr(addr, (uint8_t)(0x06 + 4 * ch), d, 4);
}
static uint16_t usFor(int deg) { if (deg > MAX_DEG) deg = MAX_DEG; if (deg < -MAX_DEG) deg = -MAX_DEG; return (uint16_t)(US_CENTER + deg * US_PER_DEG); }

static void task(void *) {
  Cmd c;
  for (;;) {
    if (xQueueReceive(q, &c, portMAX_DELAY) != pdTRUE) continue;
    busy = true; uint32_t e0 = i2cErr, t0 = millis(); bool ok = init();
    const char *an = c.act == A_WIGGLE ? "wiggle" : c.act == A_CENTER ? "center" : "angle";
    if (ok) {
      if (c.act == A_WIGGLE) {
        const int seq[4] = { 0, 25, -25, 0 }; const int hold[4] = { 350, 450, 550, 400 };
        for (int i = 0; i < 4 && ok; i++) { ok = pulse(c.ch, usFor(seq[i])); Serial.printf("servo: ch%u -> %u us\n", c.ch, usFor(seq[i])); delay(hold[i]); }
      } else {
        uint16_t us = c.act == A_CENTER ? US_CENTER : usFor(c.deg);
        ok = pulse(c.ch, us); Serial.printf("servo: ch%u -> %u us\n", c.ch, us); delay(600);
      }
      pulse(c.ch, 0);                            // release: no holding current / buzz
    }
    moves++;
    snprintf(lastResult, sizeof(lastResult), "ch%u %s %s", c.ch, an, ok ? "ok" : "failed");
    Serial.printf("servo: ch%u %s %s in %lu ms, released (i2c errors this move %lu, total %lu)\n", c.ch, an, ok ? "done" : "FAILED",
                  (unsigned long)(millis() - t0), (unsigned long)(i2cErr - e0), (unsigned long)i2cErr);
    busy = false;
  }
}
// Validates and queues a move. Returns nullptr on success, or an error string.
static const char *request(int ch, Act act, int deg = 0) {
  if (!addr || !q) return "servos are not fitted";
  if (ch != 0 && ch != 1) return "only channels 0 and 1 are wired";
  Cmd c = { (uint8_t)ch, act, (int8_t)(deg > MAX_DEG ? MAX_DEG : deg < -MAX_DEG ? -MAX_DEG : deg) };
  if (xQueueSend(q, &c, 0) != pdTRUE) return "servo queue busy";
  return nullptr;
}
static void begin() {
#if ENABLE_SERVOS
  scan();
  if (!addr) return;   // no queue, no task, no further I2C
  q = xQueueCreate(4, sizeof(Cmd));
  if (xTaskCreatePinnedToCoreWithCaps(task, "servo", 3072, nullptr, 1, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
    xTaskCreatePinnedToCore(task, "servo", 3072, nullptr, 1, nullptr, 1);   // core 1, prio 1: never on the audio path
#else
  Serial.println("servo: ENABLE_SERVOS is 0 - motion left off");
#endif
}
}  // namespace servo
