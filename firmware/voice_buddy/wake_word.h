#pragma once
// Strict per-utterance wake word. ASCII, case-insensitive, token based so
// "service" or "travis" do not match. Adjacent letter-tokens are joined so a
// split transcription such as "jar vis" still counts.
#include <string.h>
#include <stdint.h>

namespace wakeword {

static inline bool eq(const char *s, int n, const char *lit) {
  int m = 0; while (lit[m]) m++;
  if (n != m) return false;
  for (int i = 0; i < n; i++) if (s[i] != lit[i]) return false;
  return true;
}

// Spellings grok-transcribe commonly emits for "Jarvis".
static inline bool token(const char *s, int n) {
  static const char *k[] = {
    "jarvis", "jarvus", "jarvas", "jervis",
    "jarvys", "jarvice", "jarviss", "jarviz", "jarves", "jarvish",
    "javis", "jervus", "jarvuss"
  };
  for (unsigned i = 0; i < sizeof(k) / sizeof(k[0]); i++) if (eq(s, n, k[i])) return true;
  return false;
}

static inline bool has(const char *t) {
  if (!t) return false;
  char cur[16], prev[16], both[16];
  int cn = 0, pn = 0;
  bool overflow = false;
  const unsigned char *p = (const unsigned char *)t;
  for (;;) {
    unsigned char c = *p;
    bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    if (letter) {
      char l = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
      if (cn < (int)sizeof(cur) - 1) cur[cn++] = l;
      else overflow = true;
      p++;
      continue;
    }
    if (!overflow && cn > 0) {
      if (token(cur, cn)) return true;
      if (pn > 0 && pn + cn < (int)sizeof(both)) {
        memcpy(both, prev, pn);
        memcpy(both + pn, cur, cn);
        if (token(both, pn + cn)) return true;
      }
      if (cn < (int)sizeof(prev)) { memcpy(prev, cur, cn); pn = cn; }
      else pn = 0;
    } else if (overflow) pn = 0;
    overflow = false;
    cn = 0;
    if (!c) break;
    p++;
  }
  return false;
}

}  // namespace wakeword
