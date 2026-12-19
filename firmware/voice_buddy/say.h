#pragma once
// Spoken-reply slot filled by the ntfy task and consumed by the voice task.
// One pending line is enough: a newer SAY replaces an older one that has not been spoken yet.
#include <Arduino.h>

namespace sayq {
static const size_t CAP = 768;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static char text[CAP] = "";
static volatile bool pending = false;
static volatile bool pulse = false;

static void push(const char *s) {
  if (!s) return;
  while (*s == ' ' || *s == '\t') s++;
  if (!*s) return;
  portENTER_CRITICAL(&mux);
  strlcpy(text, s, sizeof(text));
  pending = true;
  pulse = true;
  portEXIT_CRITICAL(&mux);
}

static bool peek(String &out) {
  portENTER_CRITICAL(&mux);
  bool ok = pending && text[0];
  if (ok) out = text;
  portEXIT_CRITICAL(&mux);
  return ok;
}

static bool take(String &out) {
  portENTER_CRITICAL(&mux);
  bool ok = pending && text[0];
  if (ok) { out = text; pending = false; text[0] = 0; }
  portEXIT_CRITICAL(&mux);
  return ok;
}

static bool waiting() { return pending; }

static bool takePulse() {
  if (!pulse) return false;
  pulse = false;
  return true;
}
}  // namespace sayq
