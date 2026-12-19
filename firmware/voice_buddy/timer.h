#pragma once
// On-device countdown / Pomodoro. Tick from loop(); audio and voice only read flags.
#include <Arduino.h>
#include <string.h>

namespace timer {

static constexpr uint32_t POMODORO_SEC = 25 * 60;
static constexpr uint32_t MAX_SEC = 24 * 3600;

enum State : uint8_t { IDLE = 0, RUNNING, PAUSED, DONE };

static State st = IDLE;
static uint32_t totalMs = 0, leftMs = 0, markMs = 0;
static char label[28] = "";
static volatile bool chime = false;
static volatile bool announce = false;
static volatile bool flash = false;
static uint32_t doneAt = 0;

static void setLabel(const char *s) {
  if (!s) { label[0] = 0; return; }
  while (*s == ' ') s++;
  strlcpy(label, s, sizeof(label));
}

static bool active() { return st == RUNNING || st == PAUSED || st == DONE; }
static bool running() { return st == RUNNING; }
static State state() { return st; }
static const char *caption() { return label[0] ? label : (st == IDLE ? "" : "TIMER"); }

static uint32_t remainMs(uint32_t now) {
  if (st == RUNNING) {
    uint32_t el = now - markMs;
    return el >= leftMs ? 0 : leftMs - el;
  }
  if (st == DONE) return 0;
  return leftMs;
}

static uint32_t remainSec(uint32_t now) { return (remainMs(now) + 999) / 1000; }

static float progress(uint32_t now) {
  if (!totalMs) return 0.f;
  float p = 1.f - (float)remainMs(now) / (float)totalMs;
  if (p < 0.f) p = 0.f;
  if (p > 1.f) p = 1.f;
  return p;
}

static void start(uint32_t seconds, const char *why, uint32_t now) {
  if (seconds < 1) seconds = 1;
  if (seconds > MAX_SEC) seconds = MAX_SEC;
  totalMs = leftMs = seconds * 1000u;
  markMs = now;
  st = RUNNING;
  setLabel(why);
  chime = false; announce = false; flash = false;
  Serial.printf("timer: start %lu s \"%s\"\n", (unsigned long)seconds, label);
}

static void pause(uint32_t now) {
  if (st != RUNNING) return;
  leftMs = remainMs(now);
  st = leftMs ? PAUSED : DONE;
  Serial.println("timer: pause");
}

static void resume(uint32_t now) {
  if (st != PAUSED || !leftMs) return;
  markMs = now;
  st = RUNNING;
  Serial.println("timer: resume");
}

static void toggle(uint32_t now) {
  if (st == RUNNING) pause(now);
  else if (st == PAUSED) resume(now);
  else start(POMODORO_SEC, "POMODORO", now);
}

static void reset() {
  st = IDLE; totalMs = leftMs = 0; label[0] = 0;
  chime = false; announce = false; flash = false;
  Serial.println("timer: reset");
}

static void cancel() { reset(); }

static void tick(uint32_t now) {
  if (st != RUNNING) {
    if (st == DONE && now - doneAt > 12000) flash = false;
    return;
  }
  if (remainMs(now) > 0) return;
  leftMs = 0; st = DONE; doneAt = now;
  chime = true; announce = true; flash = true;
  Serial.printf("timer: done \"%s\"\n", label);
}

static bool takeChime() { bool v = chime; chime = false; return v; }
static bool takeAnnounce() { bool v = announce; announce = false; return v; }
static bool flashing(uint32_t now) { return flash && ((now / 180) & 1); }

static void formatRemain(uint32_t now, char *out, size_t cap) {
  uint32_t s = remainSec(now);
  uint32_t m = s / 60; s %= 60;
  if (m > 99) m = 99;
  snprintf(out, cap, "%02lu:%02lu", (unsigned long)m, (unsigned long)s);
}

}  // namespace timer
