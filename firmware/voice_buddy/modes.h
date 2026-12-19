#pragma once
// Swipeable Stark-HUD modes for the 466x466 round AMOLED.
// Face mode stays on hud.h. Clock, timer, and visualizer paint a full RGB565 frame here.
// Text uses the existing 18 px narrowfont; clock digits are integer-scaled.
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "theme.h"
#include "timer.h"
#include "hud.h"
#include "narrowfont.h"
#include "music.h"

namespace modes {

enum Id : uint8_t { FACE = 0, CLOCK, TIMER, VIS, COUNT };
static const char *NAME[COUNT] = { "JARVIS", "CLOCK", "TIMER", "ARC REACTOR" };
static const char *KEY[COUNT]  = { "face", "clock", "timer", "visualizer" };

static Id current = FACE;
static uint32_t titleUntil = 0;
static bool fullNeed = true;
static uint32_t lastSig = 0;
static char toast[28] = "";
static uint32_t toastUntil = 0;

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

static Id id() { return current; }
static const char *key() { return KEY[current]; }
static const char *title() { return NAME[current]; }
static bool face() { return current == FACE; }
static bool consumeFull() { bool f = fullNeed; fullNeed = false; return f; }
static void invalidate() { fullNeed = true; }

static void showTitle(uint32_t now) { titleUntil = now + 1600; }
static bool titleVisible(uint32_t now) { return titleUntil && (int32_t)(now - titleUntil) < 0; }
static void showToast(const char *txt, uint32_t now) {
  if (!txt) return;
  strlcpy(toast, txt, sizeof(toast));
  toastUntil = now + 2400;
  fullNeed = true;
}
static bool toastVisible(uint32_t now) { return toastUntil && toast[0] && (int32_t)(now - toastUntil) < 0; }

static bool setId(Id n, uint32_t now) {
  if (n >= COUNT) return false;
  if (current != n) { current = n; fullNeed = true; showTitle(now); }
  else showTitle(now);
  return true;
}

static bool setName(const char *s, uint32_t now) {
  if (!s) return false;
  while (*s == ' ' || *s == '\t') s++;
  char b[20]; int n = 0;
  for (; *s && *s != ' ' && n < 19; s++) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    b[n++] = c;
  }
  b[n] = 0;
  if (!strcmp(b, "hud") || !strcmp(b, "jarvis") || !strcmp(b, "eyes")) return setId(FACE, now);
  if (!strcmp(b, "time") || !strcmp(b, "dial")) return setId(CLOCK, now);
  if (!strcmp(b, "pomodoro") || !strcmp(b, "countdown")) return setId(TIMER, now);
  if (!strcmp(b, "arc") || !strcmp(b, "reactor") || !strcmp(b, "audio") || !strcmp(b, "viz")) return setId(VIS, now);
  for (int i = 0; i < COUNT; i++) if (!strcmp(b, KEY[i]) || !strcmp(b, NAME[i])) return setId((Id)i, now);
  return false;
}

static void cycle(int dir, uint32_t now) {
  int n = (int)current + (dir >= 0 ? 1 : -1);
  if (n < 0) n = COUNT - 1;
  if (n >= COUNT) n = 0;
  setId((Id)n, now);
}

// ---- raster into a full 466x466 RGB565 frame ----
static uint16_t *dst = nullptr;
static const int S = 466;
static const float FC = 233.f;
static const float D2R = 0.0174532925f;

static inline void plot(int x, int y, uint16_t c) {
  if ((unsigned)x >= (unsigned)S || (unsigned)y >= (unsigned)S) return;
  dst[y * S + x] = c;
}
static inline void plotMix(int x, int y, uint16_t c, int a) {
  if ((unsigned)x >= (unsigned)S || (unsigned)y >= (unsigned)S || a <= 0) return;
  uint16_t *p = dst + y * S + x;
  if (a >= 15) { *p = c; return; }
  uint16_t b = *p;
  int br = (b >> 11) << 3, bg = ((b >> 5) & 63) << 2, bb = (b & 31) << 3;
  int cr = (c >> 11) << 3, cg = ((c >> 5) & 63) << 2, cb = (c & 31) << 3;
  *p = theme::rgb565(br + (cr - br) * a / 15, bg + (cg - bg) * a / 15, bb + (cb - bb) * a / 15);
}

static void fillDisc(float cx, float cy, float r, uint16_t c) {
  int y0 = (int)floorf(cy - r), y1 = (int)ceilf(cy + r);
  if (y0 < 0) y0 = 0;
  if (y1 >= S) y1 = S - 1;
  float r2 = r * r;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - cy;
    float t = r2 - dy * dy;
    if (t <= 0) continue;
    float xo = sqrtf(t);
    int x0 = (int)ceilf(cx - xo), x1 = (int)floorf(cx + xo);
    if (x0 < 0) x0 = 0;
    if (x1 >= S) x1 = S - 1;
    for (int x = x0; x <= x1; x++) plot(x, y, c);
  }
}

static void drawArc(float r, float width, float a0, float spanA, uint16_t c) {
  if (width < 0.4f || r < 1.f || spanA < 0.4f) return;
  if (spanA > 359.5f) spanA = 359.5f;
  float hw = width * 0.5f, r0 = r - hw, r1 = r + hw;
  if (r0 < 0) r0 = 0;
  float s0 = hud::wrap360(a0), s1 = hud::wrap360(s0 + spanA);
  int y0 = (int)floorf(FC - r1), y1 = (int)ceilf(FC + r1);
  if (y0 < 0) y0 = 0;
  if (y1 >= S) y1 = S - 1;
  for (int y = y0; y <= y1; y++) {
    float dy = (y + 0.5f) - FC;
    float d2 = dy * dy;
    if (d2 >= r1 * r1) continue;
    float xo = sqrtf(r1 * r1 - d2);
    float xi = (r0 > 0.5f && d2 < r0 * r0) ? sqrtf(r0 * r0 - d2) : -1.f;
    for (int side = 0; side < 2; side++) {
      float xa = side ? ((xi < 0) ? FC : FC + xi) : FC - xo;
      float xb = side ? FC + xo : ((xi < 0) ? FC : FC - xi);
      int a = (int)ceilf(xa), b = (int)floorf(xb) + 1;
      if (a < 0) a = 0;
      if (b > S) b = S;
      for (int x = a; x < b; x++) {
        float ang = hud::wrap360(atan2f((y + 0.5f) - FC, (x + 0.5f) - FC) * (180.f / hud::kPi));
        if (hud::angIn(ang, s0, s1)) plot(x, y, c);
      }
    }
  }
}

static void ring(float r, float w, uint16_t c) { drawArc(r, w, 0, 359.5f, c); }

static int textWidth(const char *txt, int scale) {
  int pen = 0;
  for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
    unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
    pen += NF_GLYPH[ch - 32].adv16;
  }
  return ((pen + 8) / 16) * scale;
}

static void drawText(int x, int y, const char *txt, uint16_t col, int scale) {
  if (scale < 1) scale = 1;
  int pen = 0;
  for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
    unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
    const NFGlyph &g = NF_GLYPH[ch - 32];
    int gx = x + ((pen + 8) / 16) * scale + g.xo * scale;
    pen += g.adv16;
    if (!g.w) continue;
    int bpr = (g.w + 1) / 2;
    const uint8_t *d = NF_DATA + g.off;
    for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
      uint8_t b = d[r * bpr + c / 2], a = (c & 1) ? (b & 15) : (b >> 4);
      if (!a) continue;
      for (int sy = 0; sy < scale; sy++) for (int sx = 0; sx < scale; sx++)
        plotMix(gx + c * scale + sx, y + r * scale + sy, col, a);
    }
  }
}

static void drawTextCenter(int cy, const char *txt, uint16_t col, int scale) {
  int w = textWidth(txt, scale);
  drawText((S - w) / 2, cy, txt, col, scale);
}

static void pill(int cx, int cy, const char *txt, uint16_t fg, uint16_t bg) {
  int tw = textWidth(txt, 1);
  int w = tw + 22, h = 24;
  int x0 = cx - w / 2, y0 = cy - h / 2;
  for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) {
    int dx = x - cx, dy = y - cy;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int hw = w / 2, hh = h / 2, rad = hh;
    bool in = (ax <= hw - rad && ay <= hh) || (ay <= hh - rad && ax <= hw);
    if (!in) {
      int cx2 = (dx < 0) ? (cx - (hw - rad)) : (cx + (hw - rad));
      int ddx = x - cx2, ddy = y - cy;
      in = ddx * ddx + ddy * ddy <= rad * rad;
    }
    if (in) plot(x, y, bg);
  }
  drawText(cx - tw / 2, cy - NF_H / 2, txt, fg, 1);
}

struct Snap {
  uint32_t now;
  bool timeOk;
  int hour, minute, sec, mday, mon, year, wday;
  int rssi;
  bool wifi, wakeWord, ntfy, session, muted, night;
  bool offline, radioOff, setupAp;
  uint32_t uptimeSec;
  float mic, play, band[4];
};

static const char *WDAY[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
static const char *MON[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };

static void paintChrome(uint16_t accent, uint16_t dim) {
  ring(224, 2.2f, accent);
  ring(216, 1.0f, dim);
  ring(200, 1.1f, dim);
}

static void paintTitle(uint32_t now, uint16_t fg) {
  if (!titleVisible(now) && current == FACE) return;
  if (!titleVisible(now)) return;
  pill(233, 46, NAME[current], fg, theme::rgb565(8, 16, 22));
}

static void paintClock(const Snap &in, uint16_t acc, uint16_t dimc, uint16_t eye) {
  paintChrome(acc, dimc);
  float secA = (in.sec / 60.f) * 360.f;
  drawArc(188, 7.5f, -90.f, 359.5f, dimc);
  if (secA > 0.8f) drawArc(188, 7.5f, -90.f, secA, acc);
  float rssiN = 0.f;
  if (in.wifi) {
    rssiN = (in.rssi + 90) / 50.f;
    rssiN = clampf(rssiN, 0.05f, 1.f);
  }
  drawArc(168, 4.0f, 140.f, 80.f, dimc);
  if (rssiN > 0.02f) drawArc(168, 4.0f, 140.f, 80.f * rssiN, eye);

  char tbuf[12], dbuf[24], ubuf[20];
  uint32_t up = in.uptimeSec;
  if (in.timeOk) snprintf(tbuf, sizeof(tbuf), "%02d:%02d", in.hour, in.minute);
  else snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu",
                (unsigned long)((up / 3600) % 24), (unsigned long)((up / 60) % 60));
  drawTextCenter(168, tbuf, eye, 4);

  if (in.timeOk) {
    int wd = in.wday; if (wd < 0 || wd > 6) wd = 0;
    int mo = in.mon; if (mo < 1 || mo > 12) mo = 1;
    snprintf(dbuf, sizeof(dbuf), "%s  %02d %s %d", WDAY[wd], in.mday, MON[mo - 1], in.year);
  } else snprintf(dbuf, sizeof(dbuf), "UPTIME CLOCK");
  drawTextCenter(252, dbuf, acc, 1);

  snprintf(ubuf, sizeof(ubuf), "UP %02lu:%02lu:%02lu",
           (unsigned long)(up / 3600), (unsigned long)((up / 60) % 60), (unsigned long)(up % 60));
  drawTextCenter(278, ubuf, dimc, 1);

  if (in.setupAp) {
    drawTextCenter(312, "SETUP AP: Jarvis-Setup", eye, 1);
    drawTextCenter(336, "192.168.4.1", acc, 1);
    drawTextCenter(368, "TAP TO CANCEL", dimc, 1);
    return;
  }

  // status dots: wake-word, ntfy, session
  const char *labs[3] = { "WAKE", "NTFY", "LINK" };
  bool on[3] = { in.wakeWord, in.ntfy, in.session };
  for (int i = 0; i < 3; i++) {
    int x = 163 + i * 70, y = 322;
    fillDisc((float)x, (float)y, 6.f, on[i] ? acc : dimc);
    drawText(x - textWidth(labs[i], 1) / 2, y + 12, labs[i], on[i] ? eye : dimc, 1);
  }
  if (in.radioOff) drawTextCenter(368, "OFFLINE - RADIO OFF", theme::accent(1.f, 0.95f), 1);
  else if (in.offline) drawTextCenter(368, "OFFLINE", theme::accent(1.f, 0.95f), 1);
  else if (in.muted) drawTextCenter(368, "MIC MUTED", theme::accent(1.f, 0.9f), 1);
  else if (in.night) drawTextCenter(368, "NIGHT MODE", dimc, 1);
}

static void paintTimer(const Snap &in, uint16_t acc, uint16_t dimc, uint16_t eye) {
  paintChrome(acc, dimc);
  bool flash = timer::flashing(in.now);
  uint16_t ringC = flash ? eye : acc;
  drawArc(188, 10.f, -90.f, 359.5f, dimc);
  float p = timer::progress(in.now);
  if (timer::state() == timer::IDLE) p = 0.f;
  if (p > 0.004f) drawArc(188, 10.f, -90.f, 359.5f * (timer::state() == timer::DONE ? 1.f : p), ringC);
  char tb[12];
  if (timer::state() == timer::IDLE) snprintf(tb, sizeof(tb), "25:00");
  else timer::formatRemain(in.now, tb, sizeof(tb));
  drawTextCenter(176, tb, flash ? eye : eye, 4);
  const char *cap = timer::state() == timer::IDLE ? "TAP FOR POMODORO" : timer::caption();
  drawTextCenter(268, cap, acc, 1);
  const char *st = "READY";
  if (timer::state() == timer::RUNNING) st = "RUNNING";
  else if (timer::state() == timer::PAUSED) st = "PAUSED";
  else if (timer::state() == timer::DONE) st = "DONE";
  drawTextCenter(300, st, dimc, 1);
  drawTextCenter(348, "TAP PAUSE   DOUBLE-TAP RESET", dimc, 1);
}

static void paintVis(const Snap &in, uint16_t acc, uint16_t dimc, uint16_t eye) {
  paintChrome(acc, dimc);
  float energy = in.play > in.mic ? in.play : in.mic;
  energy = clampf(energy, 0.f, 1.f);
  float core = 28.f + 18.f * energy;
  fillDisc(FC, FC, core + 16.f, theme::accent(0.f, 0.10f + 0.18f * energy));
  fillDisc(FC, FC, core, eye);
  fillDisc(FC, FC, core * 0.42f, theme::rgb565(4, 10, 14));
  ring(78.f + 10.f * energy, 3.2f, acc);
  ring(108.f + 8.f * in.band[1], 2.0f, dimc);
  const int BARS = 36;
  for (int i = 0; i < BARS; i++) {
    float a = -90.f + i * (360.f / BARS);
    int bi = i % 4;
    float e = clampf(in.band[bi] * 0.75f + energy * 0.45f, 0.04f, 1.f);
    float inner = 128.f;
    float outer = inner + 18.f + 52.f * e;
    float rad = a * D2R;
    float x0 = FC + inner * cosf(rad), y0 = FC + inner * sinf(rad);
    float x1 = FC + outer * cosf(rad), y1 = FC + outer * sinf(rad);
    int steps = (int)(outer - inner) + 1;
    uint16_t c = (i & 1) ? acc : eye;
    for (int s = 0; s <= steps; s++) {
      float t = steps ? (float)s / (float)steps : 0;
      fillDisc(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, 2.1f, c);
    }
  }
  drawTextCenter(400, "ARC REACTOR", acc, 1);
}

static void paint(uint16_t *fb, const Snap &in) {
  dst = fb;
  memset(fb, 0, (size_t)S * S * 2);
  uint16_t acc = theme::accent(0.f, in.night ? 0.55f : 0.95f);
  uint16_t dimc = theme::accent(0.f, in.night ? 0.22f : 0.38f);
  uint16_t eye = theme::eye(0.f, in.night ? 0.7f : 1.05f);
  if (current == CLOCK) paintClock(in, acc, dimc, eye);
  else if (current == TIMER) paintTimer(in, acc, dimc, eye);
  else if (current == VIS) paintVis(in, acc, dimc, eye);
  paintTitle(in.now, eye);
  if (toastVisible(in.now) && current != FACE) pill(233, 78, toast, eye, theme::rgb565(8, 16, 22));
  if (music::pillVisible()) {
    char line[28];
    snprintf(line, sizeof(line), "%s  %s", music::statusWord(), music::title());
    pill(233, 412, line, eye, theme::rgb565(8, 16, 22));
  }
}

// Face-mode overlays: mode pill, mini countdown. Writes into a window of the HUD scratch.
static void overlayWindow(uint16_t *b, int w, int h, int ox, int oy, uint32_t now) {
  uint16_t fg = theme::eye(0.f, 1.f);
  uint16_t acc = theme::accent(0.f, 0.95f);
  if (titleVisible(now)) {
    const char *txt = NAME[current];
    int tw = textWidth(txt, 1);
    int cx = 233, cy = 46;
    int x0 = cx - (tw + 22) / 2, y0 = cy - 12;
    for (int y = y0; y < y0 + 24; y++) for (int x = x0; x < x0 + tw + 22; x++) {
      if (x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
      b[(y - oy) * w + (x - ox)] = theme::rgb565(8, 16, 22);
    }
    // cheap text: plot into full-screen temporarily is heavy; draw glyph pixels clipped
    int pen = 0, tx = cx - tw / 2, ty = cy - NF_H / 2;
    for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
      unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = tx + (pen + 8) / 16 + g.xo; pen += g.adv16;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t bb = d[r * bpr + c / 2], a = (c & 1) ? (bb & 15) : (bb >> 4);
        int x = gx + c, y = ty + r;
        if (!a || x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
        uint16_t *px = b + (y - oy) * w + (x - ox);
        if (a >= 15) *px = fg;
        else {
          uint16_t src = *px;
          int br = (src >> 11) << 3, bg = ((src >> 5) & 63) << 2, bb2 = (src & 31) << 3;
          int cr = (fg >> 11) << 3, cg = ((fg >> 5) & 63) << 2, cb = (fg & 31) << 3;
          *px = theme::rgb565(br + (cr - br) * a / 15, bg + (cg - bg) * a / 15, bb2 + (cb - bb2) * a / 15);
        }
      }
    }
  }
  if (timer::active()) {
    char tb[20];
    timer::formatRemain(now, tb, sizeof(tb));
    char line[40];
    snprintf(line, sizeof(line), "%s  %s", tb, timer::caption());
    int tw = textWidth(line, 1);
    int tx = (S - tw) / 2, ty = 392;
    int pen = 0;
    uint16_t col = timer::flashing(now) ? fg : acc;
    for (const unsigned char *p = (const unsigned char *)line; *p; p++) {
      unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = tx + (pen + 8) / 16 + g.xo; pen += g.adv16;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t bb = d[r * bpr + c / 2], a = (c & 1) ? (bb & 15) : (bb >> 4);
        int x = gx + c, y = ty + r;
        if (!a || x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
        uint16_t *px = b + (y - oy) * w + (x - ox);
        if (a >= 15) *px = col;
        else {
          uint16_t src = *px;
          int br = (src >> 11) << 3, bg = ((src >> 5) & 63) << 2, bb2 = (src & 31) << 3;
          int cr = (col >> 11) << 3, cg = ((col >> 5) & 63) << 2, cb = (col & 31) << 3;
          *px = theme::rgb565(br + (cr - br) * a / 15, bg + (cg - bg) * a / 15, bb2 + (cb - bb2) * a / 15);
        }
      }
    }
  }
  if (music::pillVisible()) {
    char line[28];
    snprintf(line, sizeof(line), "%s  %s", music::statusWord(), music::title());
    const char *txt = line;
    int tw = textWidth(txt, 1);
    int cx = 233, cy = 412;
    int x0 = cx - (tw + 22) / 2, y0 = cy - 12;
    for (int y = y0; y < y0 + 24; y++) for (int x = x0; x < x0 + tw + 22; x++) {
      if (x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
      b[(y - oy) * w + (x - ox)] = theme::rgb565(8, 16, 22);
    }
    int pen = 0, tx = cx - tw / 2, ty = cy - NF_H / 2;
    for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
      unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = tx + (pen + 8) / 16 + g.xo; pen += g.adv16;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t bb = d[r * bpr + c / 2], a = (c & 1) ? (bb & 15) : (bb >> 4);
        int x = gx + c, y = ty + r;
        if (!a || x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
        uint16_t *px = b + (y - oy) * w + (x - ox);
        if (a >= 15) *px = fg;
        else {
          uint16_t src = *px;
          int br = (src >> 11) << 3, bg = ((src >> 5) & 63) << 2, bb2 = (src & 31) << 3;
          int cr = (fg >> 11) << 3, cg = ((fg >> 5) & 63) << 2, cb = (fg & 31) << 3;
          *px = theme::rgb565(br + (cr - br) * a / 15, bg + (cg - bg) * a / 15, bb2 + (cb - bb2) * a / 15);
        }
      }
    }
  }
  if (toastVisible(now)) {
    const char *txt = toast;
    int tw = textWidth(txt, 1);
    int cx = 233, cy = 78;
    int x0 = cx - (tw + 22) / 2, y0 = cy - 12;
    for (int y = y0; y < y0 + 24; y++) for (int x = x0; x < x0 + tw + 22; x++) {
      if (x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
      b[(y - oy) * w + (x - ox)] = theme::rgb565(8, 16, 22);
    }
    int pen = 0, tx = cx - tw / 2, ty = cy - NF_H / 2;
    for (const unsigned char *p = (const unsigned char *)txt; *p; p++) {
      unsigned char ch = *p; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = tx + (pen + 8) / 16 + g.xo; pen += g.adv16;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t bb = d[r * bpr + c / 2], a = (c & 1) ? (bb & 15) : (bb >> 4);
        int x = gx + c, y = ty + r;
        if (!a || x < ox || y < oy || x >= ox + w || y >= oy + h) continue;
        uint16_t *px = b + (y - oy) * w + (x - ox);
        if (a >= 15) *px = fg;
        else {
          uint16_t src = *px;
          int br = (src >> 11) << 3, bg = ((src >> 5) & 63) << 2, bb2 = (src & 31) << 3;
          int cr = (fg >> 11) << 3, cg = ((fg >> 5) & 63) << 2, cb = (fg & 31) << 3;
          *px = theme::rgb565(br + (cr - br) * a / 15, bg + (cg - bg) * a / 15, bb2 + (cb - bb2) * a / 15);
        }
      }
    }
  }
}

static uint32_t signature(const Snap &in) {
  uint32_t s = (uint32_t)current * 131u + theme::id() * 17u + (titleVisible(in.now) ? 1u : 0u);
  s = s * 33u + (uint32_t)in.sec + (uint32_t)in.minute * 61u;
  s = s * 33u + timer::remainSec(in.now) + (uint32_t)timer::state() * 91u;
  s = s * 33u + (uint32_t)(in.band[0] * 20) + (uint32_t)(in.mic * 20) + (uint32_t)(in.play * 20);
  s = s * 33u + (in.wifi ? 1 : 0) + (in.session ? 2 : 0) + (in.ntfy ? 4 : 0) + (in.muted ? 8 : 0);
  s = s * 33u + (in.offline ? 1 : 0) + (in.radioOff ? 2 : 0) + (in.setupAp ? 4 : 0);
  s = s * 33u + (toastVisible(in.now) ? 1u : 0u);
  s = s * 33u + (music::pillVisible() ? 1u : 0u) + (music::audible() ? 2u : 0u);
  return s;
}

static bool dirty(const Snap &in) {
  uint32_t sig = signature(in);
  if (fullNeed || sig != lastSig) { lastSig = sig; return true; }
  if (current == VIS) return true;          // visualizer is live
  if (current == TIMER && timer::running()) return (in.now % 80) < 20;
  if (titleVisible(in.now) || toastVisible(in.now) || music::pillVisible()) return true;
  return false;
}

}  // namespace modes
