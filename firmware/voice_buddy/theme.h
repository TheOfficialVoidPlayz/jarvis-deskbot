#pragma once
// Stark HUD palettes for the round AMOLED. Pure C++, shared by hud.h and modes.h.
#include <stdint.h>
#include <string.h>

namespace theme {

enum Id : uint8_t { CYAN = 0, GOLD, CRIMSON, EMERALD, ICE, COUNT };

struct Pal {
  uint8_t ar, ag, ab;   // rings / ticks
  uint8_t er, eg, eb;   // eyes
  const char *name;
};

static const Pal PAL[COUNT] = {
  {  0, 229, 255,  48, 240, 255, "cyan"    },  // Classic Jarvis
  {255, 184,  48, 255, 214,  96, "gold"    },  // Iron Man
  {255,  48,  64, 255,  96,  88, "crimson" },  // Mark-85 Alert
  { 32, 220, 120,  80, 255, 170, "emerald" },  // Stealth
  {190, 230, 255, 230, 245, 255, "ice"     },  // White-Blue
};

static Id current = CYAN;
static volatile uint32_t gen = 1;   // bumped on every change so painters can full-refresh

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static inline uint16_t rgb565(int r, int g, int b) {
  r = clamp255(r); g = clamp255(g); b = clamp255(b);
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static const Pal &pal() { return PAL[current < COUNT ? current : 0]; }
static const char *name() { return pal().name; }
static Id id() { return current; }

static bool setId(Id n) {
  if (n >= COUNT) return false;
  if (current != n) { current = n; gen = gen + 1; }
  return true;
}

static void cycle() { setId((Id)((current + 1) % COUNT)); }

static bool setName(const char *s) {
  if (!s) return false;
  while (*s == ' ' || *s == '\t') s++;
  char b[16]; int n = 0;
  for (; *s && *s != ' ' && n < 15; s++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    b[n++] = c;
  }
  b[n] = 0;
  if (!strcmp(b, "classic") || !strcmp(b, "jarvis") || !strcmp(b, "blue")) return setId(CYAN);
  if (!strcmp(b, "iron") || !strcmp(b, "ironman") || !strcmp(b, "amber")) return setId(GOLD);
  if (!strcmp(b, "alert") || !strcmp(b, "red") || !strcmp(b, "mark85") || !strcmp(b, "mark-85")) return setId(CRIMSON);
  if (!strcmp(b, "stealth") || !strcmp(b, "green")) return setId(EMERALD);
  if (!strcmp(b, "white") || !strcmp(b, "white-blue") || !strcmp(b, "whiteblue")) return setId(ICE);
  for (int i = 0; i < COUNT; i++) if (!strcmp(b, PAL[i].name)) return setId((Id)i);
  return false;
}

// amber 0..1 blends the live palette toward the error/offline amber.
static inline uint16_t accent(float amber, float bri) {
  bri = clampf(bri, 0.f, 1.35f);
  amber = clampf(amber, 0.f, 1.f);
  const Pal &p = pal();
  int r = (int)((p.ar + (255.f - p.ar) * amber) * bri);
  int g = (int)((p.ag + (176.f - p.ag) * amber) * bri);
  int b = (int)((p.ab + (32.f  - p.ab) * amber) * bri);
  return rgb565(r, g, b);
}

static inline uint16_t eye(float amber, float bri) {
  bri = clampf(bri, 0.f, 1.35f);
  amber = clampf(amber, 0.f, 1.f);
  const Pal &p = pal();
  int r = (int)((p.er + (255.f - p.er) * amber) * bri);
  int g = (int)((p.eg + (186.f - p.eg) * amber) * bri);
  int b = (int)((p.eb + (64.f  - p.eb) * amber) * bri);
  return rgb565(r, g, b);
}

static inline uint16_t highlight(float amber) {
  amber = clampf(amber, 0.f, 1.f);
  const Pal &p = pal();
  int r = (int)(235 + (255 - 235) * amber);
  int g = (int)((p.eg > 200 ? 255 : p.eg + 20) * (1.f - 0.08f * amber));
  int b = (int)((p.eb > 200 ? 255 : p.eb) * (1.f - 0.16f * amber));
  return rgb565(r, g, b);
}

}  // namespace theme
