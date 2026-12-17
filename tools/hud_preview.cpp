// Host preview of the Jarvis HUD. Renders the same hud.h the firmware ships.
//   hud_preview <outdir>
// Writes sheet.ppm (one settled frame of every expression) and frame_XX.ppm for the demo cycle.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../firmware/voice_buddy/hud.h"

static int fail = 0;
static void expect(bool ok, const char *msg) {
  if (!ok) { fprintf(stderr, "FAIL %s\n", msg); fail++; }
  else fprintf(stderr, "ok   %s\n", msg);
}

static void writePPM(const char *path, const uint16_t *fb, int S) {
  FILE *f = fopen(path, "wb");
  if (!f) { perror(path); exit(1); }
  fprintf(f, "P6\n%d %d\n255\n", S, S);
  for (int i = 0; i < S * S; i++) {
    uint16_t c = fb[i];
    uint8_t rgb[3] = {
      (uint8_t)(((c >> 11) & 31) * 255 / 31),
      (uint8_t)(((c >> 5) & 63) * 255 / 63),
      (uint8_t)((c & 31) * 255 / 31)
    };
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

static int rectChecks = 0;
static void render(uint8_t *plate, uint16_t *fb, const hud::Input &in) {
  hud::tick(in);
  hud::Rect rects[24];
  int n = hud::collect(rects, 24);
  hud::consumeFull();
  int area = 0;
  for (int i = 0; i < n; i++) {
    bool ok = rects[i].x >= 0 && rects[i].y >= 0 && rects[i].w >= 2 && rects[i].h >= 2
      && rects[i].x + rects[i].w <= hud::FACE && rects[i].y + rects[i].h <= hud::FACE
      && (rects[i].x % 2) == 0 && (rects[i].y % 2) == 0 && (rects[i].w % 2) == 0 && (rects[i].h % 2) == 0;
    if (!ok) { expect(false, "dirty rect"); fprintf(stderr, "  rect %d,%d %dx%d\n", rects[i].x, rects[i].y, rects[i].w, rects[i].h); }
    area += rects[i].w * rects[i].h;
  }
  if (n > 0 && area > hud::FACE * hud::FACE) { expect(false, "dirty area"); }
  rectChecks++;
  // Full composite: the device only pushes the dirty rects onto a panel that already holds the plate.
  hud::paint(fb, hud::FACE, hud::FACE, 0, 0);
  (void)plate;
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "/tmp/hud_preview";
  mkdir(dir, 0755);
  const int S = hud::FACE;
  uint8_t *plate = (uint8_t *)calloc((size_t)S * S, 1);
  uint16_t *fb = (uint16_t *)calloc((size_t)S * S, 2);
  uint16_t *sheet = (uint16_t *)calloc((size_t)S * S, 2);
  if (!plate || !fb || !sheet) return 1;
  hud::buildPlate(plate, S);

  // names
  expect(hud::command("happy"), "command happy");
  expect(hud::overrideId() == hud::EX_HAPPY, "override happy");
  expect(hud::command("auto"), "command auto");
  expect(hud::overrideId() < 0 && !hud::demoOn(), "back to auto");
  expect(hud::command("demo"), "command demo");
  expect(hud::demoOn(), "demo on");
  expect(!hud::command("nope"), "reject unknown");
  expect(hud::command("auto"), "auto again");
  for (int i = 0; i < hud::EX_COUNT; i++) expect(hud::command(hud::EXPR_NAME[i]), hud::EXPR_NAME[i]);
  hud::command("auto");

  hud::Input in;
  memset(&in, 0, sizeof(in));
  in.base = hud::EX_IDLE;
  in.now = 1000;
  // settle idle and confirm the eye is bright and the corner is black
  for (int f = 0; f < 40; f++) { in.now += 33; render(plate, fb, in); }
  int eye = (215 - 24) * S + (233 - 62); // upper idle eye, left of the pupil
  uint16_t ep = fb[eye];
  expect(fb[0] == 0, "corner black");
  expect(((ep >> 5) & 63) > 20 && (ep & 31) > 10, "idle eye cyan");
  int ring = 9 * S + 233; // top of the outer bezel, r=224 → y=9
  expect(fb[ring] != 0, "outer ring lit");

  // settled frame of each expression, into a contact sheet (3x3)
  for (int e = 0; e < hud::EX_COUNT; e++) {
    memset(fb, 0, (size_t)S * S * 2);
    hud::command(hud::EXPR_NAME[e]);
    in.base = (uint8_t)e;
    in.talk = (e == hud::EX_TALKING) ? 0.8f : 0;
    in.mic = (e == hud::EX_LISTENING) ? 0.85f : 0;
    for (int f = 0; f < 24; f++) { in.now += 33; render(plate, fb, in); }
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, hud::EXPR_NAME[e]);
    writePPM(path, fb, S);
    fprintf(stderr, "wrote %s (%s)\n", path, hud::exprName());
  }

  // One real-time pass of the demo. Save 8 frames across each 3.4 s hold so the
  // GIF shows the ease in and the settled expression, including blinks and arc spin.
  hud::command("demo");
  memset(fb, 0, (size_t)S * S * 2);
  const int savesPer = 8;
  const int ticksPer = ((int)hud::DEMO_MS + 33 * savesPer - 1) / (33 * savesPer);
  int saved = 0;
  for (int e = 0; e < hud::EX_COUNT; e++) {
    for (int k = 0; k < savesPer; k++) {
      for (int s = 0; s < (ticksPer > 0 ? ticksPer : 1); s++) {
        in.now += 33;
        in.talk = 0; in.mic = 0; in.base = hud::EX_IDLE;
        render(plate, fb, in);
      }
      char path[512];
      snprintf(path, sizeof(path), "%s/frame_%03d.ppm", dir, saved);
      writePPM(path, fb, S);
      if (k == 0 || k == savesPer - 1)
        fprintf(stderr, "frame %d expr %s\n", saved, hud::exprName());
      saved++;
    }
  }
  fprintf(stderr, "demo frames %d, failures %d\n", saved, fail);
  free(plate); free(fb); free(sheet);
  return fail ? 1 : 0;
}
