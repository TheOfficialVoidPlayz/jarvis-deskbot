// Jarvis HUD face for the 466x466 round AMOLED.
// Pure C++, no Arduino types, so the same renderer builds on the device and in the host preview.
//
// The static bezel (rings, ticks, side bars, baked captions) is a luminance plate in PSRAM.
// Each frame only the parts that moved are colorized into a scratch buffer and pushed:
// eyes, mouth, listening bars, and the rotating arc segments. Black plate pixels stay
// black so the AMOLED cells stay off. Expression parameters ease; nothing hard-cuts.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "hud_labels.h"

namespace hud {

static const int FACE = 466;
static const float FC = 233.f;
static const float kPi = 3.14159265f;   // Arduino.h #defines PI, so this can't use that name
static const float D2R = 0.0174532925f;
static const uint32_t SLEEPY_AFTER_MS = 45000;
static const uint32_t DEMO_MS = 3400;

enum Expr : uint8_t {
  EX_IDLE = 0, EX_LISTENING, EX_THINKING, EX_TALKING, EX_HAPPY,
  EX_SLEEPY, EX_SURPRISED, EX_UNIMPRESSED, EX_ERROR, EX_COUNT
};
static const char *EXPR_NAME[EX_COUNT] = {
  "idle", "listening", "thinking", "talking", "happy",
  "sleepy", "surprised", "unimpressed", "error"
};

struct Rect { int x, y, w, h; };
struct Input {
  uint8_t base;                 // state-machine expression, ignored while demo/override/poke is set
  float talk, mic;              // 0..1 playback and mic envelopes
  float tiltX, tiltY, roll;     // eye shift in px, roll in radians
  float hintX, hintY, hintW;    // extra gaze lock (connecting scan, typing)
  uint32_t now;
};

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline int clampi(int v, int a, int b) { return v < a ? a : (v > b ? b : v); }
static inline float wrap360(float a) {
  a = fmodf(a, 360.f);
  if (a < 0) a += 360.f;
  return a;
}
static inline bool angIn(float a, float a0, float a1) {
  if (a0 <= a1) return a >= a0 && a <= a1;
  return a >= a0 || a <= a1;
}
static inline float smooth(float u) { u = clampf(u, 0.f, 1.f); return u * u * (3.f - 2.f * u); }
static inline float approach(float cur, float tgt, float dt, float tau) {
  if (tau < 0.001f) return tgt;
  float k = 1.f - expf(-dt / tau);
  return cur + (tgt - cur) * k;
}
static inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static inline uint16_t rgb565(int r, int g, int b) {
  r = clamp255(r); g = clamp255(g); b = clamp255(b);
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static inline uint16_t mix565(uint16_t a, uint16_t b, int n, int d) {
  if (n <= 0) return a;
  if (n >= d) return b;
  int ar = (a >> 11) << 3, ag = ((a >> 5) & 63) << 2, ab = (a & 31) << 3;
  int br = (b >> 11) << 3, bg = ((b >> 5) & 63) << 2, bb = (b & 31) << 3;
  return rgb565(ar + (br - ar) * n / d, ag + (bg - ag) * n / d, ab + (bb - ab) * n / d);
}
static inline uint16_t add565(uint16_t a, uint16_t b) {
  int r = (a >> 11) + (b >> 11); if (r > 31) r = 31;
  int g = ((a >> 5) & 63) + ((b >> 5) & 63); if (g > 63) g = 63;
  int bl = (a & 31) + (b & 31); if (bl > 31) bl = 31;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}
// Cyan #00E5FF toward amber. bri and dim are 0..1+.
static inline uint16_t accent(float amber, float bri) {
  bri = clampf(bri, 0.f, 1.35f);
  int r = (int)((0.f + 255.f * amber) * bri);
  int g = (int)((229.f + (176.f - 229.f) * amber) * bri);
  int b = (int)((255.f + (32.f - 255.f) * amber) * bri);
  return rgb565(r, g, b);
}
static inline uint16_t eyeCol(float amber, float bri) {
  bri = clampf(bri, 0.f, 1.35f);
  int r = (int)((48.f + (255.f - 48.f) * amber) * bri);
  int g = (int)((240.f + (186.f - 240.f) * amber) * bri);
  int b = (int)((255.f + (64.f - 255.f) * amber) * bri);
  return rgb565(r, g, b);
}

static uint32_t rng = 0xA5A5u;
static inline float frand() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) * (1.0f / 16777216.f); }

// ---- tweened look (face-local px, +x right, +y down, origin at the panel centre) ----
struct Look {
  float eyeW, eyeH, rad, sep, eyeY, lid, smile, asym, pupil, pupilRound;
  float glow, dim, amber;
  float arcSpd, arcB, bars, brow, dots, bounce;
  float mouthW, mouthLine, mouthWave, mouthSmile, mouthDots, mouthOpen, mouthY;
  float gazeLock, lockX, lockY;
  uint8_t label; // 0 JARVIS 1 LISTENING 2 THINKING 3 OFFLINE
};

static Look shape(uint8_t e) {
  Look L;
  memset(&L, 0, sizeof(L));
  L.eyeW = 58; L.eyeH = 74; L.rad = 24; L.sep = 62; L.eyeY = -18; L.pupil = 1;
  L.glow = 1; L.dim = 1; L.arcSpd = 12; L.arcB = 0.9f;
  L.mouthW = 30; L.mouthLine = 1; L.mouthY = 86; L.label = 0;
  switch (e) {
    case EX_LISTENING:
      L.eyeW = 62; L.eyeH = 94; L.rad = 28; L.sep = 64; L.eyeY = -22; L.pupil = 0.55f; L.pupilRound = 1;
      L.glow = 1.08f; L.arcSpd = 26; L.arcB = 1; L.bars = 1;
      L.mouthW = 58; L.mouthLine = 0; L.mouthWave = 1; L.gazeLock = 1; L.label = 1; break;
    case EX_THINKING:
      L.eyeW = 56; L.eyeH = 66; L.rad = 22; L.eyeY = -24; L.asym = 7; L.pupil = 0.9f;
      L.arcSpd = 120; L.arcB = 1; L.brow = 1; L.dots = 1;
      L.mouthW = 16; L.mouthLine = 0; L.mouthDots = 1;
      L.gazeLock = 1; L.lockX = 8; L.lockY = -18; L.label = 2; break;
    case EX_TALKING:
      L.eyeH = 70; L.glow = 1.02f; L.arcSpd = 32; L.arcB = 1;
      L.mouthW = 52; L.mouthLine = 0.15f; L.mouthWave = 1; L.gazeLock = 0.35f; break;
    case EX_HAPPY:
      L.eyeH = 36; L.rad = 16; L.eyeY = -4; L.smile = 1; L.pupil = 0; L.bounce = 1;
      L.glow = 1.06f; L.arcSpd = 20; L.arcB = 1;
      L.mouthW = 46; L.mouthLine = 0; L.mouthSmile = 1; L.mouthY = 80; L.gazeLock = 0.25f; break;
    case EX_SLEEPY:
      L.eyeW = 66; L.eyeH = 58; L.rad = 7; L.sep = 62; L.eyeY = 6; L.lid = 0.78f; L.pupil = 0;
      L.glow = 0.62f; L.dim = 0.8f; L.arcSpd = 4; L.arcB = 0.4f;
      L.mouthW = 16; L.mouthY = 96; L.gazeLock = 1; L.lockY = 8; break;
    case EX_SURPRISED:
      L.eyeW = 98; L.eyeH = 104; L.rad = 50; L.sep = 72; L.eyeY = -26; L.pupil = 0.42f; L.pupilRound = 1;
      L.glow = 1.15f; L.arcSpd = 48; L.arcB = 1;
      L.mouthW = 16; L.mouthLine = 0; L.mouthOpen = 1; L.mouthY = 82; L.gazeLock = 1; break;
    case EX_UNIMPRESSED:
      L.eyeW = 74; L.eyeH = 20; L.rad = 9; L.sep = 66; L.eyeY = -8; L.lid = 0.05f; L.pupil = 0;
      L.glow = 0.85f; L.arcSpd = 7; L.arcB = 0.55f;
      L.mouthW = 22; L.gazeLock = 1; L.lockX = 28; L.lockY = 2; break;
    case EX_ERROR:
      L.eyeW = 68; L.eyeH = 18; L.rad = 8; L.eyeY = -6; L.pupil = 0;
      L.glow = 0.75f; L.dim = 0.9f; L.amber = 1; L.arcSpd = 9; L.arcB = 0.75f;
      L.mouthW = 24; L.gazeLock = 1; L.lockX = -12; L.lockY = 2; L.label = 3; break;
    default: break;
  }
  return L;
}

static void easeLook(Look &c, const Look &t, float dt, float tau) {
#define EASE(f) c.f = approach(c.f, t.f, dt, tau)
  EASE(eyeW); EASE(eyeH); EASE(rad); EASE(sep); EASE(eyeY); EASE(lid); EASE(smile); EASE(asym);
  EASE(pupil); EASE(pupilRound); EASE(glow); EASE(dim); EASE(amber); EASE(arcSpd); EASE(arcB);
  EASE(bars); EASE(brow); EASE(dots); EASE(bounce); EASE(mouthW); EASE(mouthLine); EASE(mouthWave);
  EASE(mouthSmile); EASE(mouthDots); EASE(mouthOpen); EASE(mouthY); EASE(gazeLock); EASE(lockX); EASE(lockY);
#undef EASE
}

static float tauFor(uint8_t e) {
  if (e == EX_SURPRISED) return 0.07f;
  if (e == EX_SLEEPY) return 0.32f;
  if (e == EX_HAPPY) return 0.16f;
  return 0.15f;
}

// ---- plate + frame state ----
static uint8_t *plate = 0;
static int plateS = FACE;
static Look cur;
static bool ready = false;
static uint8_t target = EX_IDLE, shown = EX_IDLE;
static int overrideExpr = -1;          // >=0 holds this mood until "auto"
static bool demo = false;
static uint32_t demoT0 = 0, pokeUntil = 0, lastNow = 0;
static uint8_t pokeExpr = EX_IDLE;
static float spin = 0, flash = 0, useTalk = 0, useMic = 0;
static float gazeX = 0, gazeY = 0, g0x = 0, g0y = 0, g1x = 0, g1y = 0;
static uint32_t gStart = 0, gDur = 400, gHold = 900;
static bool blinking = false;
static uint32_t blinkT = 0, nextBlink = 1800;
static float roll = 0, blinkSy = 1, breath = 0;
static float shownAmber = 0, shownDim = 1;
static uint8_t shownKey = 0;
static bool fullPending = true;   // first frame paints the whole bezel
static uint8_t keyOf(uint8_t e) { return (uint8_t)((e == EX_ERROR ? 2 : 0) | (e == EX_SLEEPY ? 1 : 0)); }

struct Box { int x0, y0, x1, y1; };
static const int EL_N = 20;
static Box curB[EL_N], prevB[EL_N];
static bool curOn[EL_N], prevOn[EL_N];

static void boxClear(Box &b) { b.x0 = 10000; b.y0 = 10000; b.x1 = -10000; b.y1 = -10000; }
static bool boxEmpty(const Box &b) { return b.x1 <= b.x0 || b.y1 <= b.y0; }
static void boxAdd(Box &b, float x, float y, float pad) {
  int x0 = (int)floorf(x - pad), y0 = (int)floorf(y - pad);
  int x1 = (int)ceilf(x + pad) + 1, y1 = (int)ceilf(y + pad) + 1;
  if (x0 < b.x0) b.x0 = x0;
  if (y0 < b.y0) b.y0 = y0;
  if (x1 > b.x1) b.x1 = x1;
  if (y1 > b.y1) b.y1 = y1;
}
static void boxUnion(Box &b, const Box &o) {
  if (boxEmpty(o)) return;
  if (boxEmpty(b)) { b = o; return; }
  if (o.x0 < b.x0) b.x0 = o.x0;
  if (o.y0 < b.y0) b.y0 = o.y0;
  if (o.x1 > b.x1) b.x1 = o.x1;
  if (o.y1 > b.y1) b.y1 = o.y1;
}
static bool boxHit(const Box &b, int ox, int oy, int dw, int dh) {
  return !boxEmpty(b) && b.x1 > ox && b.x0 < ox + dw && b.y1 > oy && b.y0 < oy + dh;
}

// draw-target window, set around paint()
static uint16_t *dst = 0;
static int dw = 0, dh = 0, ox = 0, oy = 0;

static inline void plot(int x, int y, uint16_t c, bool add) {
  if ((unsigned)(x - ox) >= (unsigned)dw || (unsigned)(y - oy) >= (unsigned)dh) return;
  uint16_t *p = dst + (y - oy) * dw + (x - ox);
  *p = add ? add565(*p, c) : c;
}
static inline void plotMix(int x, int y, uint16_t c, int a) {
  if ((unsigned)(x - ox) >= (unsigned)dw || (unsigned)(y - oy) >= (unsigned)dh) return;
  uint16_t *p = dst + (y - oy) * dw + (x - ox);
  *p = mix565(*p, c, a, 15);
}
static void span(int y, int x0, int x1, uint16_t c, bool add) {
  if ((unsigned)(y - oy) >= (unsigned)dh) return;
  if (x0 < ox) x0 = ox;
  if (x1 > ox + dw) x1 = ox + dw;
  if (x1 <= x0) return;
  uint16_t *p = dst + (y - oy) * dw + (x0 - ox);
  if (!add) {
    uint32_t c2 = ((uint32_t)c << 16) | c;
    int n = x1 - x0;
    if (n > 0 && ((uintptr_t)p & 2)) { *p++ = c; n--; }
    uint32_t *p32 = (uint32_t *)p;
    for (int k = n >> 1; k > 0; k--) *p32++ = c2;
    if (n & 1) *(uint16_t *)p32 = c;
  } else {
    for (int x = x0; x < x1; x++) { *p = add565(*p, c); p++; }
  }
}

static void fillRR(float cx, float cy, float w, float h, float rad, uint16_t c, bool add) {
  if (w < 1.f || h < 1.f) return;
  float hw = w * 0.5f, hh = h * 0.5f;
  if (rad < 0) rad = 0;
  if (rad > hw) rad = hw;
  if (rad > hh) rad = hh;
  int y0 = (int)floorf(cy - hh), y1 = (int)ceilf(cy + hh);
  if (y0 < oy) y0 = oy;
  if (y1 > oy + dh - 1) y1 = oy + dh - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = fabsf((y + 0.5f) - cy);
    if (dy > hh) continue;
    float inset = 0;
    if (rad > 0 && dy > hh - rad) {
      float ey = dy - (hh - rad);
      float in = rad * rad - ey * ey;
      if (in <= 0) continue;
      inset = rad - sqrtf(in);
    }
    int x0 = (int)ceilf(cx - hw + inset);
    int x1 = (int)floorf(cx + hw - inset) + 1;
    span(y, x0, x1, c, add);
  }
}
static void fillDisc(float cx, float cy, float rx, float ry, uint16_t c, bool add) {
  if (rx < 0.4f || ry < 0.4f) return;
  int y0 = (int)floorf(cy - ry), y1 = (int)ceilf(cy + ry);
  if (y0 < oy) y0 = oy;
  if (y1 > oy + dh - 1) y1 = oy + dh - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - cy;
    float t = 1.f - (dy * dy) / (ry * ry);
    if (t <= 0) continue;
    float xo = rx * sqrtf(t);
    span(y, (int)ceilf(cx - xo), (int)floorf(cx + xo) + 1, c, add);
  }
}
static void drawArc(float cx, float cy, float r, float width, float a0, float spanA, uint16_t c, bool add) {
  if (width < 0.4f || r < 1.f || spanA < 0.5f) return;
  if (spanA > 359.f) spanA = 359.f;
  float hw = width * 0.5f;
  float r0 = r - hw; if (r0 < 0) r0 = 0;
  float r1 = r + hw;
  float s0 = wrap360(a0), s1 = wrap360(s0 + spanA);
  int y0 = (int)floorf(cy - r1), y1 = (int)ceilf(cy + r1);
  if (y0 < oy) y0 = oy;
  if (y1 > oy + dh - 1) y1 = oy + dh - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - cy;
    float d2 = dy * dy;
    if (d2 >= r1 * r1) continue;
    float xo = sqrtf(r1 * r1 - d2);
    float xi = (r0 > 0.5f && d2 < r0 * r0) ? sqrtf(r0 * r0 - d2) : -1.f;
    float xL0 = cx - xo, xL1 = (xi < 0) ? cx : cx - xi;
    float xR0 = (xi < 0) ? cx : cx + xi, xR1 = cx + xo;
    for (int side = 0; side < 2; side++) {
      int xa = (int)ceilf(side ? xR0 : xL0);
      int xb = (int)floorf(side ? xR1 : xL1) + 1;
      if (xa < ox) xa = ox;
      if (xb > ox + dw) xb = ox + dw;
      for (int x = xa; x < xb; x++) {
        float a = wrap360(atan2f((y + 0.5f) - cy, (x + 0.5f) - cx) * (180.f / kPi));
        if (angIn(a, s0, s1)) plot(x, y, c, add);
      }
    }
  }
  float ar = s0 * D2R, br = s1 * D2R;
  fillDisc(cx + r * cosf(ar), cy + r * sinf(ar), hw, hw, c, add);
  fillDisc(cx + r * cosf(br), cy + r * sinf(br), hw, hw, c, add);
}
static void thickSeg(float x0, float y0, float x1, float y1, float w, uint16_t c) {
  float dx = x1 - x0, dy = y1 - y0;
  float len = sqrtf(dx * dx + dy * dy);
  int steps = (int)len + 1;
  if (steps > 80) steps = 80;
  float rad = w * 0.5f;
  for (int i = 0; i <= steps; i++) {
    float t = steps ? (float)i / (float)steps : 0;
    fillDisc(x0 + dx * t, y0 + dy * t, rad, rad, c, false);
  }
}

static void xform(float x, float y, float &oxs, float &oys) {
  float cr = cosf(roll), sr = sinf(roll);
  oxs = (x * cr - y * sr) + gazeX + FC;
  oys = (x * sr + y * cr) + gazeY + FC;
}

// ---- luminance plate ----
static void plotLum(int x, int y, int v) {
  if ((unsigned)x >= (unsigned)plateS || (unsigned)y >= (unsigned)plateS || !plate) return;
  uint8_t &p = plate[y * plateS + x];
  if (v > (int)p) p = (uint8_t)(v > 255 ? 255 : v);
}
static void ringLum(float r, float w, int v) {
  float hw = w * 0.5f;
  float r0 = r - hw - 1.4f, r1 = r + hw + 1.4f;
  if (r0 < 0) r0 = 0;
  int y0 = (int)floorf(FC - r1), y1 = (int)ceilf(FC + r1);
  if (y0 < 0) y0 = 0;
  if (y1 >= plateS) y1 = plateS - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - FC;
    float d2 = dy * dy;
    if (d2 >= r1 * r1) continue;
    float xo = sqrtf(r1 * r1 - d2);
    float xi = (r0 > 0.4f && d2 < r0 * r0) ? sqrtf(r0 * r0 - d2) : -1.f;
    for (int side = 0; side < 2; side++) {
      int a = (int)ceilf(side ? (xi < 0 ? FC : FC + xi) : FC - xo);
      int b = (int)floorf(side ? FC + xo : (xi < 0 ? FC : FC - xi)) + 1;
      if (a < 0) a = 0;
      if (b > plateS) b = plateS;
      for (int x = a; x < b; x++) {
        float dx = (x + 0.5f) - FC;
        float edge = (hw + 0.65f) - fabsf(sqrtf(dx * dx + d2) - r);
        if (edge <= 0) continue;
        int cov = edge >= 1.f ? v : (int)(v * edge);
        plotLum(x, y, cov);
      }
    }
  }
}
static void arcLum(float r, float w, float a0, float spanA, int v) {
  float hw = w * 0.5f, r0 = r - hw, r1 = r + hw;
  if (r0 < 0) r0 = 0;
  float s0 = wrap360(a0), s1 = wrap360(s0 + spanA);
  int y0 = (int)floorf(FC - r1), y1 = (int)ceilf(FC + r1);
  if (y0 < 0) y0 = 0;
  if (y1 >= plateS) y1 = plateS - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - FC;
    float d2 = dy * dy;
    if (d2 >= r1 * r1) continue;
    float xo = sqrtf(r1 * r1 - d2);
    float xi = (r0 > 0.4f && d2 < r0 * r0) ? sqrtf(r0 * r0 - d2) : -1.f;
    for (int side = 0; side < 2; side++) {
      float xa = side ? ((xi < 0) ? FC : FC + xi) : FC - xo;
      float xb = side ? FC + xo : ((xi < 0) ? FC : FC - xi);
      int a = (int)ceilf(xa), b = (int)floorf(xb) + 1;
      if (a < 0) a = 0;
      if (b > plateS) b = plateS;
      for (int x = a; x < b; x++) {
        float ang = wrap360(atan2f((y + 0.5f) - FC, (x + 0.5f) - FC) * (180.f / kPi));
        if (angIn(ang, s0, s1)) plotLum(x, y, v);
      }
    }
  }
}
static void lineLum(float x0, float y0, float x1, float y1, int v, int rad) {
  float dx = x1 - x0, dy = y1 - y0;
  int steps = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy)) + 1;
  if (steps > 400) steps = 400;
  for (int i = 0; i <= steps; i++) {
    float t = steps ? (float)i / (float)steps : 0;
    int x = (int)floorf(x0 + dx * t + 0.5f), y = (int)floorf(y0 + dy * t + 0.5f);
    for (int oy = -rad; oy <= rad; oy++) for (int ox = -rad; ox <= rad; ox++)
      if (ox * ox + oy * oy <= rad * rad + rad) plotLum(x + ox, y + oy, v);
  }
}
static void radialLum(float r0, float r1, float deg, int v, int rad) {
  float a = deg * D2R;
  lineLum(FC + r0 * cosf(a), FC + r0 * sinf(a), FC + r1 * cosf(a), FC + r1 * sinf(a), v, rad);
}
static void stampPlate(const hudlab::Lab *L, float cx, float cy, int gain) {
  if (!L || !plate) return;
  int x0 = (int)floorf(cx - L->w * 0.5f), y0 = (int)floorf(cy - L->h * 0.5f);
  int bpr = (L->w + 1) / 2;
  for (int y = 0; y < L->h; y++) for (int x = 0; x < L->w; x++) {
    uint8_t byte = L->data[y * bpr + (x >> 1)];
    int a = (x & 1) ? (byte & 15) : (byte >> 4);
    if (a) plotLum(x0 + x, y0 + y, a * gain);
  }
}

static void buildPlate(uint8_t *dstPlate, int s) {
  plate = dstPlate; plateS = s;
  if (!plate) return;
  memset(plate, 0, (size_t)s * s);
  // faint dot field inside the bezel — pixels stay off everywhere else
  for (int y = (int)FC % 11; y < s; y += 11)
    for (int x = (int)FC % 11; x < s; x += 11) {
      float dx = x - FC, dy = y - FC;
      if (dx * dx + dy * dy < 196.f * 196.f) plotLum(x, y, 32);
    }
  ringLum(224, 7.0f, 42);          // soft halo so the bezel blooms without lighting the field
  ringLum(224, 2.2f, 235);
  ringLum(217, 1.0f, 110);
  for (int i = 0; i < 120; i++) {
    bool lng = (i % 10) == 0;
    radialLum(lng ? 206.f : 211.f, 215.5f, i * 3.f, lng ? 220 : 130, lng ? 1 : 0);
  }
  ringLum(200, 1.3f, 70);                 // track the rotating segments ride on
  arcLum(186, 1.3f, 20, 140, 150);
  arcLum(186, 1.3f, 200, 140, 150);
  ringLum(178, 0.9f, 80);
  for (int i = 0; i < 72; i++) {
    float a = i * 5.f;
    if (a > 60.f && a < 120.f) continue;
    if (a > 240.f && a < 300.f) continue;
    bool lng = (i % 6) == 0;
    radialLum(166.f, lng ? 175.f : 172.f, a, lng ? 180 : 120, 0);
  }
  arcLum(150, 2.0f, 235, 70, 140);
  arcLum(144, 1.1f, 245, 50, 90);
  for (int sgn = -1; sgn <= 1; sgn += 2) {
    static const float LN[5] = {26, 18, 22, 12, 20};
    for (int j = 0; j < 5; j++) {
      float y = FC + (j - 2) * 7.f;
      float x0 = FC + sgn * 150.f;
      lineLum(x0, y, x0 + sgn * LN[j], y, (j % 2) ? 120 : 200, (j % 2) ? 0 : 1);
    }
  }
  stampPlate(hudlab::find("MKII"), FC, FC - 168.f, 14);
  stampPlate(hudlab::find("PWR"), FC + 118.f, FC + 150.f, 13);
  if (!ready) {
    cur = shape(EX_IDLE);
    ready = true;
    for (int i = 0; i < EL_N; i++) { boxClear(prevB[i]); prevOn[i] = false; }
  }
}

// ---- per-frame geometry ----
static void eyeAt(int side, float &cx, float &cy, float &w, float &h, float &rad) {
  float k = breath;
  float hh = cur.eyeH * (side < 0 ? (1.f - 0.12f * clampf(cur.asym / 7.f, 0.f, 1.f)) : (1.f + 0.06f * clampf(cur.asym / 7.f, 0.f, 1.f)));
  hh *= blinkSy * (1.f + 0.035f * k) * (1.f + 0.07f * useTalk);
  float ww = cur.eyeW * (1.f + 0.02f * k) * (1.f + 0.04f * useTalk);
  float yy = cur.eyeY + (side < 0 ? cur.asym : 0.f) + cur.bounce * sinf(lastNow * 0.009f) * 3.6f;
  // lid keeps the lower edge and closes from the top
  float open = hh * (1.f - 0.84f * clampf(cur.lid, 0.f, 1.f));
  if (open < 4.f) open = 4.f;
  yy += (hh - open) * 0.42f;
  xform(side * cur.sep, yy, cx, cy);
  w = ww;
  h = open;
  rad = cur.rad;
  if (rad > w * 0.5f) rad = w * 0.5f;
  if (rad > h * 0.5f) rad = h * 0.5f;
}

static void arcBoxOf(float cx, float cy, float r, float width, float a0, float spanA, Box &b) {
  boxClear(b);
  float hw = width * 0.5f + 2.f;
  float s0 = wrap360(a0);
  for (int i = 0; i <= 8; i++) {
    float a = (s0 + spanA * (i / 8.f)) * D2R;
    boxAdd(b, cx + r * cosf(a), cy + r * sinf(a), hw);
  }
  // axis extrema that fall inside the sweep, so a top arc's bbox reaches the true top
  for (int k = 0; k < 4; k++) {
    float e = k * 90.f;
    if (!angIn(e, s0, wrap360(s0 + spanA))) continue;
    float a = e * D2R;
    boxAdd(b, cx + r * cosf(a), cy + r * sinf(a), hw);
  }
}

struct Seg { float a0, span, thick, bri; };
static const Seg SEGS[6] = {
  {-80, 60, 5.6f, 1.00f}, {-10, 40, 3.1f, 0.62f}, {40, 55, 5.6f, 1.00f},
  {110, 50, 3.1f, 0.62f}, {175, 40, 5.6f, 1.00f}, {230, 32, 3.1f, 0.62f}
};

static void layout() {
  for (int i = 0; i < EL_N; i++) { boxClear(curB[i]); curOn[i] = false; }
  float halo = 16.f;
  for (int side = -1; side <= 1; side += 2) {
    float cx, cy, w, h, rad;
    eyeAt(side, cx, cy, w, h, rad);
    int id = side < 0 ? 0 : 1;
    if (cur.smile < 0.97f) boxAdd(curB[id], cx, cy, (w > h ? w : h) * 0.5f + halo);
    if (cur.smile > 0.03f) {
      Box ab; arcBoxOf(cx, cy, 20.f + 14.f * cur.smile, 8.f + 10.f * cur.smile, 200, 140, ab);
      boxUnion(curB[id], ab);
    }
    curOn[id] = true;
  }
  // mouth
  {
    float top = cur.mouthY - 8.f - cur.mouthWave * 16.f - cur.mouthOpen * 14.f - cur.mouthSmile * 10.f;
    float bot = cur.mouthY + 10.f + cur.mouthWave * 16.f + cur.mouthOpen * 14.f;
    float xL, yT, xR, yB;
    xform(-cur.mouthW - 12.f, top, xL, yT);
    xform(cur.mouthW + 12.f, bot, xR, yB);
    boxAdd(curB[2], xL, yT, 8); boxAdd(curB[2], xR, yB, 8);
    boxAdd(curB[2], xL, yB, 8); boxAdd(curB[2], xR, yT, 8);
    curOn[2] = (cur.mouthLine + cur.mouthWave + cur.mouthSmile + cur.mouthDots + cur.mouthOpen) > 0.04f;
    if (!curOn[2]) boxClear(curB[2]);
  }
  if (cur.bars > 0.03f) {
    for (int side = -1; side <= 1; side += 2) {
      int id = side < 0 ? 3 : 4;
      for (int j = 0; j < 5; j++) {
        float sx, sy; xform(side * (112.f + j * 7.f), cur.eyeY, sx, sy);
        boxAdd(curB[id], sx, sy, 28);
      }
      curOn[id] = true;
    }
  }
  if (cur.brow > 0.03f) {
    float x0, y0, x1, y1;
    xform(-98, -74, x0, y0); xform(-32, -88, x1, y1);
    boxAdd(curB[5], x0, y0, 6); boxAdd(curB[5], x1, y1, 6); curOn[5] = true;
  }
  if (cur.dots > 0.03f) {
    static const float DX[3] = {86, 106, 126}, DY[3] = {-90, -106, -122};
    for (int j = 0; j < 3; j++) {
      float sx, sy; xform(DX[j], DY[j], sx, sy);
      boxAdd(curB[6], sx, sy, 12);
    }
    curOn[6] = true;
  }
  for (int i = 0; i < 6; i++) {
    float a0 = SEGS[i].a0 + spin;
    arcBoxOf(FC, FC, 200.f + flash * 3.f, SEGS[i].thick + 8.f, a0, SEGS[i].span, curB[7 + i]);
    curOn[7 + i] = cur.arcB > 0.02f;
  }
  if (flash > 0.08f) {
    for (int k = 0; k < 4; k++) {
      arcBoxOf(FC, FC, 214.f, 4.f, spin * 1.8f + k * 90.f, 24.f, curB[13 + k]);
      curOn[13 + k] = true;
    }
  }
  // captions
  const hudlab::Lab *cap = hudlab::LABS + (cur.label < 4 ? cur.label : 0);
  boxAdd(curB[17], FC, FC + 176.f, cap->w * 0.5f + 4);
  boxAdd(curB[17], FC, FC + 176.f, 70); // cover the previous caption if it was wider
  curOn[17] = true;
  const hudlab::Lab *sys = hudlab::find(shownKey & 2 ? "SYSERR" : "SYSOK");
  if (sys) { boxAdd(curB[18], FC - 118.f, FC + 150.f, sys->w * 0.5f + 8); curOn[18] = true; }
}

static void paint(uint16_t *dest, int destW, int destH, int originX, int originY) {
  dst = dest; dw = destW; dh = destH; ox = originX; oy = originY;
  // plate under this window, colorized with the snapped accent (matches the pixels already on the panel)
  for (int row = 0; row < dh; row++) {
    int y = oy + row;
    uint16_t *out = dst + row * dw;
    const uint8_t *src = (plate && y >= 0 && y < plateS) ? plate + y * plateS + ox : 0;
    for (int col = 0; col < dw; col++) {
      int lum = src ? src[col] : 0;
      out[col] = lum ? accent(shownAmber, shownDim * (lum * (1.f / 255.f))) : 0;
    }
  }
  float amber = cur.amber, dim = cur.dim;
  uint16_t pupil = accent(amber, 0.05f);
  uint16_t hi = rgb565((int)(235 + 20 * amber), (int)(255 - 20 * amber), (int)(255 - 40 * amber));

  // rotating arcs first, so the eyes stay the brightest layer
  for (int i = 0; i < 6; i++) {
    if (!boxHit(curB[7 + i], ox, oy, dw, dh)) continue;
    float pulse = 1.f + 0.45f * useMic * cur.bars + 0.85f * flash;
    float bri = SEGS[i].bri * cur.arcB * dim * pulse * (0.86f + 0.14f * sinf(lastNow * 0.0031f + i));
    uint16_t c = accent(amber, bri);
    uint16_t glow = accent(amber, bri * 0.28f);
    float a0 = SEGS[i].a0 + spin;
    float rr = 200.f + sinf(lastNow * 0.006f + i) * (1.2f + 2.4f * useMic * cur.bars) + flash * 2.f;
    drawArc(FC, FC, rr, SEGS[i].thick + 7.f, a0, SEGS[i].span, glow, true);
    drawArc(FC, FC, rr, SEGS[i].thick, a0, SEGS[i].span, c, false);
  }
  if (flash > 0.08f) {
    uint16_t c = accent(amber, 0.9f * flash);
    for (int k = 0; k < 4; k++) {
      if (!boxHit(curB[13 + k], ox, oy, dw, dh)) continue;
      drawArc(FC, FC, 214.f, 3.2f, spin * 1.8f + k * 90.f, 24.f, c, true);
    }
  }

  for (int side = -1; side <= 1; side += 2) {
    int id = side < 0 ? 0 : 1;
    if (!boxHit(curB[id], ox, oy, dw, dh)) continue;
    float cx, cy, w, h, rad;
    eyeAt(side, cx, cy, w, h, rad);
    float smile = clampf(cur.smile, 0.f, 1.f);
    if (smile < 0.98f) {
      float sc = 1.f - smile;
      fillRR(cx, cy, w + 28.f, h + 28.f, rad + 12.f, eyeCol(amber, cur.glow * dim * 0.13f * sc), true);
      fillRR(cx, cy, w + 12.f, h + 12.f, rad + 6.f, eyeCol(amber, cur.glow * dim * 0.26f * sc), true);
      fillRR(cx, cy, w, h, rad, eyeCol(amber, cur.glow * dim * (0.84f + 0.16f * (0.5f + 0.5f * breath)) * sc), false);
      if (cur.pupil > 0.08f && h > 16.f && smile < 0.7f) {
        float gx = gazeX * 0.10f, gy = 2.f + gazeY * 0.08f;
        if (cur.pupilRound > 0.5f) {
          float pr = (w < h ? w : h) * 0.16f * cur.pupil;
          fillDisc(cx + gx, cy + gy, pr, pr, pupil, false);
        } else {
          fillRR(cx + gx, cy + gy, w * 0.30f * cur.pupil, h * 0.46f * cur.pupil, rad * 0.35f, pupil, false);
        }
      }
      if (smile < 0.65f && cur.lid < 0.45f && blinkSy > 0.55f) {
        float hx = clampf(gazeX, -28.f, 28.f) * 0.16f;
        float hy = clampf(gazeY, -18.f, 18.f) * 0.10f;
        fillDisc(cx - w * 0.16f + hx, cy - h * 0.22f + hy, w * 0.09f, h * 0.13f, hi, false);
      }
    }
    if (smile > 0.02f) {
      float R = 18.f + 16.f * smile;
      float stroke = 7.f + 10.f * smile;
      uint16_t c = eyeCol(amber, cur.glow * dim * smile);
      uint16_t g = eyeCol(amber, cur.glow * dim * 0.30f * smile);
      drawArc(cx, cy, R, stroke + 8.f, 200, 140, g, true);
      drawArc(cx, cy, R, stroke, 200, 140, c, false);
    }
  }

  if (cur.bars > 0.03f) {
    uint16_t c = accent(amber, 0.8f * cur.bars * dim);
    static const float BH[5] = {12, 24, 38, 24, 12};
    for (int side = -1; side <= 1; side += 2) {
      int id = side < 0 ? 3 : 4;
      if (!boxHit(curB[id], ox, oy, dw, dh)) continue;
      for (int j = 0; j < 5; j++) {
        float amp = (0.35f + 0.65f * useMic) * (0.62f + 0.38f * sinf(lastNow * 0.015f + j * 0.85f + side));
        float h = BH[j] * cur.bars * amp;
        if (h < 2.f) h = 2.f;
        float sx, sy; xform(side * (112.f + j * 7.f), cur.eyeY, sx, sy);
        fillRR(sx, sy, 2.8f, h, 1.3f, c, false);
      }
    }
  }
  if (cur.brow > 0.03f && boxHit(curB[5], ox, oy, dw, dh)) {
    float x0, y0, x1, y1;
    xform(-98, -74, x0, y0); xform(-32, -88, x1, y1);
    thickSeg(x0, y0, x1, y1, 4.2f, eyeCol(amber, cur.brow * dim));
  }
  if (cur.dots > 0.03f && boxHit(curB[6], ox, oy, dw, dh)) {
    static const float DX[3] = {86, 106, 126}, DY[3] = {-90, -106, -122}, DR[3] = {4.2f, 5.6f, 7.2f};
    for (int j = 0; j < 3; j++) {
      float bob = sinf(lastNow * 0.0045f + j) * 1.6f;
      float sx, sy; xform(DX[j], DY[j] + bob, sx, sy);
      fillDisc(sx, sy, DR[j], DR[j], accent(amber, cur.dots * dim * (0.7f + 0.3f * j / 2.f)), false);
    }
  }
  if (curOn[2] && boxHit(curB[2], ox, oy, dw, dh)) {
    float mx, my; xform(0, cur.mouthY + cur.bounce * sinf(lastNow * 0.009f) * 2.4f, mx, my);
    if (cur.mouthLine > 0.04f) {
      uint16_t lc = accent(amber, 0.9f * dim * cur.mouthLine);
      thickSeg(mx - cur.mouthW, my, mx + cur.mouthW, my, 3.2f, lc);
      thickSeg(mx - cur.mouthW - 6, my - 4, mx - cur.mouthW - 6, my + 4, 2.f, accent(amber, 0.55f * dim * cur.mouthLine));
      thickSeg(mx + cur.mouthW + 6, my - 4, mx + cur.mouthW + 6, my + 4, 2.f, accent(amber, 0.55f * dim * cur.mouthLine));
    }
    if (cur.mouthWave > 0.04f) {
      float amp = (4.f + 10.f * useTalk) * cur.mouthWave;
      float prevx = 0, prevy = 0;
      const int N = 36;
      for (int i = 0; i <= N; i++) {
        float t = (float)i / (float)N;
        float x = -cur.mouthW + 2.f * cur.mouthW * t;
        float env = sinf(kPi * t);
        if (env < 0) env = 0;
        env = powf(env, 0.75f);
        float y = amp * env * sinf(t * kPi * 7.f + lastNow * 0.02f);
        float sx, sy; xform(x, cur.mouthY + y, sx, sy);
        if (i) thickSeg(prevx, prevy, sx, sy, 2.4f, accent(amber, 0.9f * dim * cur.mouthWave));
        prevx = sx; prevy = sy;
      }
    }
    if (cur.mouthSmile > 0.04f) {
      drawArc(mx, my - 6.f, cur.mouthW * 0.85f, 3.6f, 18, 144, accent(amber, 0.95f * dim * cur.mouthSmile), false);
    }
    if (cur.mouthDots > 0.04f) {
      for (int j = -1; j <= 1; j++) {
        float sx, sy; xform(j * 16.f, cur.mouthY, sx, sy);
        fillDisc(sx, sy, 3.4f, 3.4f, accent(amber, 0.9f * dim * cur.mouthDots), false);
      }
    }
    if (cur.mouthOpen > 0.04f) {
      float rx = 7.f + 6.f * cur.mouthOpen, ry = 5.f + 8.f * useTalk * cur.mouthOpen + 4.f * cur.mouthOpen;
      fillDisc(mx, my, rx + 3.f, ry + 3.f, accent(amber, 0.25f * dim * cur.mouthOpen), true);
      fillDisc(mx, my, rx, ry, accent(amber, 0.95f * dim * cur.mouthOpen), false);
      fillDisc(mx, my, rx * 0.45f, ry * 0.45f, pupil, false);
    }
  }
  if (curOn[17] && boxHit(curB[17], ox, oy, dw, dh)) {
    const hudlab::Lab *cap = hudlab::LABS + (cur.label < 4 ? cur.label : 0);
    uint16_t tc = accent(amber, 0.92f * (shownKey & 1 ? shownDim : 1.f));
    int x0 = (int)floorf(FC - cap->w * 0.5f), y0 = (int)floorf(FC + 176.f - cap->h * 0.5f);
    int bpr = (cap->w + 1) / 2;
    for (int y = 0; y < cap->h; y++) for (int x = 0; x < cap->w; x++) {
      uint8_t byte = cap->data[y * bpr + (x >> 1)];
      int a = (x & 1) ? (byte & 15) : (byte >> 4);
      if (a) plotMix(x0 + x, y0 + y, tc, a);
    }
  }
  if (curOn[18] && boxHit(curB[18], ox, oy, dw, dh)) {
    const hudlab::Lab *sys = hudlab::find(shownKey & 2 ? "SYSERR" : "SYSOK");
    if (sys) {
      uint16_t tc = accent(shownAmber, 0.75f * shownDim);
      int x0 = (int)floorf(FC - 118.f - sys->w * 0.5f), y0 = (int)floorf(FC + 150.f - sys->h * 0.5f);
      int bpr = (sys->w + 1) / 2;
      for (int y = 0; y < sys->h; y++) for (int x = 0; x < sys->w; x++) {
        uint8_t byte = sys->data[y * bpr + (x >> 1)];
        int a = (x & 1) ? (byte & 15) : (byte >> 4);
        if (a) plotMix(x0 + x, y0 + y, tc, a);
      }
    }
  }
}

static Rect alignBox(const Box &b) {
  Rect r{0, 0, 0, 0};
  if (boxEmpty(b)) return r;
  int x0 = b.x0 - 2, y0 = b.y0 - 2, x1 = b.x1 + 2, y1 = b.y1 + 2;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > FACE) x1 = FACE;
  if (y1 > FACE) y1 = FACE;
  x0 &= ~1; y0 &= ~1;
  x1 = (x1 + 1) & ~1; y1 = (y1 + 1) & ~1;
  if (x1 > FACE) x1 = FACE & ~1;
  if (y1 > FACE) y1 = FACE & ~1;
  if (x1 <= x0 || y1 <= y0) return r;
  r.x = x0; r.y = y0; r.w = x1 - x0; r.h = y1 - y0;
  return r;
}
static bool rectClose(const Rect &a, const Rect &b) {
  return !(a.x + a.w + 6 < b.x || b.x + b.w + 6 < a.x || a.y + a.h + 6 < b.y || b.y + b.h + 6 < a.y);
}
static Rect rectUnion(const Rect &a, const Rect &b) {
  int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
  int x1 = (a.x + a.w > b.x + b.w) ? a.x + a.w : b.x + b.w;
  int y1 = (a.y + a.h > b.y + b.h) ? a.y + a.h : b.y + b.h;
  Rect r{x0, y0, x1 - x0, y1 - y0};
  return r;
}

// Dirty rectangles for this frame. Updates the previous-box history, so call it once per tick.
static int collect(Rect *out, int max) {
  Rect tmp[EL_N];
  int n = 0;
  for (int i = 0; i < EL_N; i++) {
    if (!curOn[i] && !prevOn[i]) { prevB[i] = curB[i]; prevOn[i] = curOn[i]; continue; }
    Box u = curB[i];
    if (prevOn[i]) boxUnion(u, prevB[i]);
    Rect r = alignBox(u);
    prevB[i] = curB[i]; prevOn[i] = curOn[i];
    if (r.w <= 0 || r.h <= 0 || n >= EL_N) continue;
    tmp[n++] = r;
  }
  // merge overlaps, but never into a box much larger than the two pieces (that would repaint the whole disc)
  bool grew = true;
  while (grew) {
    grew = false;
    for (int i = 0; i < n && !grew; i++) for (int j = i + 1; j < n; j++) {
      if (!rectClose(tmp[i], tmp[j])) continue;
      Rect u = rectUnion(tmp[i], tmp[j]);
      int ai = tmp[i].w * tmp[i].h, aj = tmp[j].w * tmp[j].h, au = u.w * u.h;
      if (au > (ai + aj) * 3 / 2 || au > 200 * 170) continue;
      tmp[i] = u; tmp[j] = tmp[--n];
      grew = true; break;
    }
  }
  if (n > max) n = max;
  for (int i = 0; i < n; i++) out[i] = tmp[i];
  return n;
}

static uint8_t resolve(const Input &in) {
  uint8_t e = in.base;
  if (e >= EX_COUNT) e = EX_IDLE;
  if (overrideExpr >= 0 && overrideExpr < EX_COUNT) e = (uint8_t)overrideExpr;
  if (pokeUntil && (int32_t)(in.now - pokeUntil) < 0) e = pokeExpr;
  if (demo) {
    if (!demoT0) demoT0 = in.now ? in.now : 1;
    uint32_t el = in.now - demoT0;
    e = (uint8_t)((el / DEMO_MS) % EX_COUNT);
  }
  return e;
}

static void tick(const Input &in) {
  if (!ready) {
    cur = shape(EX_IDLE);
    ready = true;
    for (int i = 0; i < EL_N; i++) { boxClear(prevB[i]); prevOn[i] = false; }
  }
  uint32_t now = in.now;
  float dt = (lastNow == 0) ? 0.016f : (float)(now - lastNow) / 1000.f;
  if (dt < 0) dt = 0;
  if (dt > 0.08f) dt = 0.08f;
  lastNow = now;
  target = resolve(in);
  shown = target;
  uint8_t key = keyOf(target);
  if (key != shownKey) {
    shownKey = key;
    shownAmber = (key & 2) ? 1.f : 0.f;
    shownDim = (key & 1) ? 0.40f : 1.f;
    fullPending = true;
  }
  Look goal = shape(target);
  // manual gaze hint (wake scan, typing) blends over the expression lock
  if (in.hintW > 0.01f) {
    float w = clampf(in.hintW, 0.f, 1.f);
    goal.gazeLock = goal.gazeLock + (1.f - goal.gazeLock) * w;
    goal.lockX = goal.lockX * (1.f - w) + in.hintX * w;
    goal.lockY = goal.lockY * (1.f - w) + in.hintY * w;
  }
  easeLook(cur, goal, dt, tauFor(target));
  if (cur.label > 3) cur.label = goal.label;
  // keep the caption in sync once we're close, even if amber/smile didn't move (idle → listening)
  if (fabsf(cur.eyeH - goal.eyeH) < 6.f && fabsf(cur.bars - goal.bars) < 0.25f && fabsf(cur.smile - goal.smile) < 0.2f)
    cur.label = goal.label;

  static uint8_t prevTarget = 0xFF;
  if (target == EX_SURPRISED && prevTarget != EX_SURPRISED) flash = 1.f;
  prevTarget = target;
  flash = approach(flash, target == EX_SURPRISED ? 0.22f : 0.f, dt, 0.18f);
  spin += cur.arcSpd * dt;
  if (spin > 100000.f) spin = fmodf(spin, 360.f);
  breath = sinf(now * 0.0021f);

  useTalk = clampf(in.talk, 0.f, 1.f);
  useMic = clampf(in.mic, 0.f, 1.f);
  bool synthTalk = (target == EX_TALKING) && useTalk < 0.04f && (demo || overrideExpr == EX_TALKING);
  bool synthMic = (target == EX_LISTENING) && useMic < 0.04f && (demo || overrideExpr == EX_LISTENING);
  if (synthTalk) {
    useTalk = 0.5f + 0.5f * sinf(now * 0.017f);
    if (useTalk < 0) useTalk = 0;
  }
  if (synthMic) useMic = 0.25f + 0.75f * (0.5f + 0.5f * sinf(now * 0.011f));

  // gaze: random drift, or a lock, plus a fraction of the IMU tilt
  if (now - gStart > gDur + gHold) {
    g0x = gazeX; g0y = gazeY; gStart = now;
    bool center = frand() < 0.4f;
    g1x = center ? 0 : (frand() * 2.f - 1.f) * 16.f;
    g1y = center ? 0 : (frand() * 2.f - 1.f) * 9.f;
    gDur = 260 + (uint32_t)(frand() * 280);
    gHold = 600 + (uint32_t)(frand() * 1400);
  }
  float gu = smooth(gDur ? (now - gStart) / (float)gDur : 1.f);
  float driftX = g0x + (g1x - g0x) * gu;
  float driftY = g0y + (g1y - g0y) * gu;
  float gl = clampf(cur.gazeLock, 0.f, 1.f);
  float tx = clampf(in.tiltX * 0.20f, -26.f, 26.f);
  float ty = clampf(in.tiltY * 0.20f, -18.f, 18.f);
  gazeX = clampf(driftX * (1.f - gl) + cur.lockX * gl + tx, -34.f, 34.f);
  gazeY = clampf(driftY * (1.f - gl) + cur.lockY * gl + ty, -26.f, 26.f);
  roll = clampf(in.roll, -0.22f, 0.22f);

  bool allowBlink = cur.smile < 0.35f && cur.lid < 0.3f && flash < 0.25f && target != EX_SLEEPY && target != EX_SURPRISED;
  if (!blinking && allowBlink && now > nextBlink) { blinking = true; blinkT = now; }
  if (blinking) {
    float b = (now - blinkT) / 150.f;
    if (b >= 1.f) { blinking = false; blinkSy = 1.f; nextBlink = now + 2000 + (uint32_t)(frand() * 3800); }
    else blinkSy = 1.f - 0.90f * sinf(b * kPi);
    if (blinkSy < 0.08f) blinkSy = 0.08f;
  } else blinkSy = approach(blinkSy, 1.f, dt, 0.05f);

  layout();
}

static bool consumeFull() { bool f = fullPending; fullPending = false; return f; }
static uint8_t expr() { return shown; }
static const char *exprName() { return EXPR_NAME[shown < EX_COUNT ? shown : 0]; }

// Brief expression (shake → surprised). Loses to demo mode. Returns to override or the state machine.
static void poke(uint8_t e, uint32_t ms, uint32_t now) {
  if (e >= EX_COUNT) return;
  pokeExpr = e; pokeUntil = now + ms; if (!pokeUntil) pokeUntil = 1;
}

// "auto", "demo", an expression name, or a short alias. Returns false if it wasn't recognised.
static bool command(const char *s) {
  if (!s) return false;
  while (*s == ' ' || *s == '\t') s++;
  char b[24]; int n = 0;
  for (; *s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && n < 23; s++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    b[n++] = c;
  }
  b[n] = 0;
  if (!b[0]) return false;
  if (!strcmp(b, "auto") || !strcmp(b, "clear")) { demo = false; overrideExpr = -1; pokeUntil = 0; return true; }
  if (!strcmp(b, "demo")) { demo = true; demoT0 = 0; overrideExpr = -1; return true; }
  int id = -1;
  for (int i = 0; i < EX_COUNT; i++) if (!strcmp(b, EXPR_NAME[i])) { id = i; break; }
  if (id < 0) {
    if (!strcmp(b, "listen")) id = EX_LISTENING;
    else if (!strcmp(b, "think")) id = EX_THINKING;
    else if (!strcmp(b, "speak") || !strcmp(b, "talk")) id = EX_TALKING;
    else if (!strcmp(b, "sleep")) id = EX_SLEEPY;
    else if (!strcmp(b, "surprise")) id = EX_SURPRISED;
    else if (!strcmp(b, "meh") || !strcmp(b, "unimpress")) id = EX_UNIMPRESSED;
    else if (!strcmp(b, "offline") || !strcmp(b, "amber")) id = EX_ERROR;
    else if (!strcmp(b, "wake") || !strcmp(b, "joy")) id = !strcmp(b, "joy") ? EX_HAPPY : EX_IDLE;
  }
  if (id < 0) return false;
  demo = false; overrideExpr = id; pokeUntil = 0;
  return true;
}

static bool demoOn() { return demo; }
static int overrideId() { return overrideExpr; }

}  // namespace hud
