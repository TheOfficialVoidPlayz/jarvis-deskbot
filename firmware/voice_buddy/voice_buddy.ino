// Deskbot voice firmware (phase 1) for Waveshare ESP32-S3-Touch-AMOLED-1.75.
// Servos are optional. 1 (default): probe SDA18/SCL16 for a PCA9685 and enable motion only if it answers.
// 0: never touch the servo bus. Face and voice work either way. Plug the driver in later and reboot.
#ifndef ENABLE_SERVOS
#define ENABLE_SERVOS 1
#endif
// 1 (default): Jarvis answers only when that utterance contains his name. 0: every server-VAD turn.
#ifndef REQUIRE_WAKE_WORD
#define REQUIRE_WAKE_WORD 1
#endif
// Face loop + tilt (convex-lens) + dizzy-on-shake from face_loop, plus a Grok Voice realtime session ("Jarvis")
// using the on-board ES7210 mics and ES8311 speaker. Face shows conversation states.
// Modified for the Jarvis Deskbot fork: the spoken assistant identity is Jarvis.
#include <Arduino.h>
#include <time.h>
#include "Arduino_GFX_Library.h"
#include "face.h"
#include "hud.h"
#include <Wire.h>
#include "SensorQMI8658.hpp"
#ifndef ENABLE_NTFY
#define ENABLE_NTFY 0   // optional force-on for the ntfy.sh feed. A non-empty NTFY_TOPIC_S also starts it (see README)
#endif
#ifndef TLS_PSRAM
#define TLS_PSRAM 1     // route mbedTLS allocations >= 4 KB (record buffers) to PSRAM; core is built INTERNAL_MEM_ALLOC
#endif
#include "mbedtls/platform.h"
#include "esp_heap_caps.h"
#include "voice.h"
#include "touch.h"         // CST9217 on the shared I2C bus; no-op if the controller is absent
#include "ntfy.h"          // work state + direct ntfy.sh client
#include "narrowfont.h"    // Roboto Condensed 18 px, 4-bit alpha, proportional (gen_font.py)
#include "theme.h"
#include "timer.h"
#include "idle.h"
#include "gestures.h"
#include "modes.h"
#include "keys.h"
#include "govee.h"
#include "music.h"
#include "mem.h"
SET_LOOP_TASK_STACK_SIZE(16 * 1024);   // render + overlays + long status printf exceeded the default 8 KB

// ---- IMU -> screen axis mapping (unchanged from face_loop) ----
#define AXIS_SWAP_XY 1
#define AXIS_SIGN_X  (-1)
#define AXIS_SIGN_Y  (+1)
#define SHAKE_DIZZY  1
#define SHAKE_THRESH 8.f
#define IMU_HZ       200
#define QSPI_HZ      40000000
#define TILT_LOG     0      // 1: print the old 10 Hz tilt/IMU debug line

#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 38
#define LCD_CS 12
#define LCD_RESET 39
#define LCD_WIDTH 466
#define LCD_HEIGHT 466
#define IIC_SDA 15
#define IIC_SCL 14

Arduino_DataBus *bus = new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);
Arduino_CO5300 *gfx = new Arduino_CO5300(bus, LCD_RESET, 0, LCD_WIDTH, LCD_HEIGHT, 6, 0, 0, 0);

static uint16_t *buf = nullptr;
static uint8_t *plate = nullptr;
static face::Tilt tilt;
static SensorQMI8658 qmi;
static bool imuOk = false;
static uint32_t bootMs = 0;

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Shared { float ox, oy, rot, drift; bool moving; float tx, ty, roll, tox, toy, gyro, gw[3], gb[3], acc[3], base[3]; uint32_t imuUs; volatile bool dizzy; };
static Shared sh = {};

static void imuTask(void *) {
  const TickType_t period = pdMS_TO_TICKS(1000 / IMU_HZ);
  TickType_t last = xTaskGetTickCount();
  float gw[3] = {0, 0, 0}, shakeE = 0; uint32_t lastShake = 0, prev = micros();
  for (;;) {
    vTaskDelayUntil(&last, period ? period : 1);
    uint32_t t0 = micros(); float ax, ay, az, gx, gy, gz;
    bool gOk = qmi.getGyroscope(gx, gy, gz);
    bool aOk = qmi.getAccelerometer(ax, ay, az);
    uint32_t t1 = micros();
    if (gOk) { gw[0] = gx; gw[1] = gy; gw[2] = gz; }
    float dt = (t1 - prev) / 1e6f; prev = t1;
    bool dz = false;
    if (aOk) {
      float sx = AXIS_SWAP_XY ? ay : ax, sy = AXIS_SWAP_XY ? ax : ay;
      tilt.update(AXIS_SIGN_X * sx, AXIS_SIGN_Y * sy, az, gw[0], gw[1], gw[2], dt);
#if SHAKE_DIZZY
      float m = sqrtf(ax * ax + ay * ay + az * az) - 1.f;
      shakeE = shakeE * 0.95f + m * m;
      uint32_t ms = millis();
      if (shakeE > SHAKE_THRESH * 2 && tilt.gyro > 250.f && ms - lastShake > 3000) { dz = true; lastShake = ms; shakeE = 0; }
#endif
    }
    portENTER_CRITICAL(&mux);
    sh.ox = tilt.ox; sh.oy = tilt.oy; sh.rot = tilt.r * 0.0174533f; sh.drift = tilt.driftScale; sh.moving = tilt.moving;
    sh.tx = tilt.tx; sh.ty = tilt.ty; sh.roll = tilt.roll; sh.tox = tilt.tox; sh.toy = tilt.toy; sh.gyro = tilt.gyro;
    sh.gw[0] = gw[0]; sh.gw[1] = gw[1]; sh.gw[2] = gw[2]; sh.gb[0] = tilt.gbx; sh.gb[1] = tilt.gby; sh.gb[2] = tilt.gbz;
    if (aOk) { sh.acc[0] = ax; sh.acc[1] = ay; sh.acc[2] = az; }
    sh.base[0] = tilt.bx; sh.base[1] = tilt.by; sh.base[2] = tilt.bz; sh.imuUs = t1 - t0; if (dz) sh.dizzy = true;
    portEXIT_CRITICAL(&mux);
    static uint32_t lastTouch = 0;
    uint32_t ms = millis();
    if (aOk) gestures::feed(ax, ay, az, tilt.gyro, ms);
    if (ms - lastTouch >= 20) { lastTouch = ms; touch::poll(); }   // same task as the IMU, so Wire stays single-owner
    audio::applyVolumeIfNeeded();   // ES8311 volume shares this I2C owner
  }
}

#if TLS_PSRAM
static void *tlsCalloc(size_t n, size_t sz) {
  if (n && sz > SIZE_MAX / n) return nullptr;
  size_t t = n * sz; void *p = nullptr;
  if (t >= 4096) p = heap_caps_calloc(1, t, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_calloc(1, t, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_calloc(1, t, MALLOC_CAP_8BIT);
  return p;
}
static void tlsFree(void *p) { heap_caps_free(p); }
#endif

void setup() {
#if TLS_PSRAM
  mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);   // before any TLS session exists
#endif
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  Serial.setTxTimeoutMs(0);   // never block a task on USB serial when no host is reading
  if (!gfx->begin(QSPI_HZ)) Serial.println("gfx->begin() failed!");
  gfx->fillScreen(RGB565_BLACK);
  gfx->setBrightness(255);
  idle::begin(millis());
  buf = (uint16_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) buf = (uint16_t *)malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) { Serial.println("framebuffer alloc failed"); while (1) delay(1000); }
  plate = (uint8_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT);
  if (!plate) plate = (uint8_t *)malloc(LCD_WIDTH * LCD_HEIGHT);
  if (!plate) { Serial.println("hud plate alloc failed"); while (1) delay(1000); }
  hud::rng = esp_random();
  hud::buildPlate(plate, LCD_WIDTH);
  bootMs = millis();
  Serial.println("expr: idle listening thinking talking happy sleepy surprised unimpressed error demo auto");
  Wire.begin(IIC_SDA, IIC_SCL);
  Wire.setClock(400000);
  // audio codecs first: nothing else touches I2C yet (IMU task starts below)
  bool aok = audio::begin();
  if (!qmi.begin(Wire, QMI8658_L_SLAVE_ADDRESS, IIC_SDA, IIC_SCL)) {
    Serial.println("ERROR: QMI8658 not found - running without tilt");
  } else {
    Wire.setClock(400000);
    qmi.configAccelerometer(SensorQMI8658::ACC_RANGE_4G, SensorQMI8658::ACC_ODR_1000Hz, SensorQMI8658::LPF_MODE_0);
    qmi.enableAccelerometer();
    qmi.configGyroscope(SensorQMI8658::GYR_RANGE_512DPS, SensorQMI8658::GYR_ODR_896_8Hz, SensorQMI8658::LPF_MODE_3);
    qmi.enableGyroscope();
    imuOk = true; Serial.println("QMI8658 ok");
    sh.drift = 1.f;
  }
  touch::begin();   // after the IMU probe, before the IMU task starts sharing Wire
  if (imuOk) xTaskCreatePinnedToCore(imuTask, "imu", 6144, nullptr, 3, nullptr, 0);
  keys::begin();      // NVS Govee / bridge overrides, falling back to secrets.h
  wifi_mgr::begin();  // NVS extra SSIDs + secrets.h networks; radio join happens on the voice task
  govee::begin();     // background Open API discovery + control
  music::begin();     // Wi-Fi internet radio decoder, mixed in the audio task
  servo::begin();     // optional: one short probe of SDA18/SCL16. No task and no servo tool unless a PCA9685 answers
  if (aok) xTaskCreatePinnedToCore(audio::task, "audio", 8192, nullptr, 6, nullptr, 0);
  else { strlcpy(voice::errMsg, "audio init", sizeof(voice::errMsg)); voice::setState(VS_ERROR); }
  // prio 3 > loop()'s 1: the socket is drained as soon as data arrives (at equal prio, render+push (~30 ms/frame) delayed reads,
  // and with lwIP's fixed 5.7 KB TCP window any late read stalls the sender -> downlink fell to ~8 kB/s < 32 kB/s real time).
  // The task blocks (delay/socket waits) whenever idle, so the face still gets the rest of core 1.
  xTaskCreatePinnedToCore(voice::task, "voice", 12288, nullptr, 3, nullptr, 1);
  summary::begin();   // session transcript webhook + live ask_jarvis commands: core 1, prio 1 (never on the audio path)
  // work-status feed: core 1, prio 1 (= loop). NOT core 0: its TLS handshake (RSA chain verify, seconds of CPU) at prio 1 on core 0
  // starved IDLE0 next to the audio task and tripped the task watchdog (only IDLE0 is watched). Audio (core 0, prio 6) is untouched.
  // Starts when NTFY_TOPIC_S / ntfy_topic.h is set. ENABLE_NTFY remains as a documented flag; an empty topic still stays off.
  if (work::topicReady()) startTaskPsram(work::task, "ntfy", 8192, 1, 1);
#if ENABLE_NTFY
  else Serial.println("work: ENABLE_NTFY is 1 but the ntfy topic is empty");
#endif
  Serial.printf("voice_buddy started, heap %u psram %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
  memLog("boot");
}

// Map the voice / work-status state onto a HUD expression. A serial or ntfy "expr" override wins inside hud::tick.
static uint8_t baseExpr(uint32_t t, hud::Input &in) {
  in.hintW = 0; in.hintX = 0; in.hintY = 0;
  VState s = voice::state;
  if (audio::micMuted && s != VS_ERROR) return hud::EX_UNIMPRESSED;
  if (idle::nightOn() && (s == VS_IDLE || s == VS_DONE || s == VS_BOOT)) return hud::EX_SLEEPY;
  uint8_t e = hud::EX_IDLE;
  bool busy = false;
  switch (s) {
    case VS_BOOT: case VS_CONNECTING:   // wake: eyes open, glance sweeping the room
      e = hud::EX_IDLE; in.hintW = 0.85f; in.hintX = 22.f * sinf(t * 0.0022f); break;
    case VS_LISTENING: e = hud::EX_LISTENING; break;
    case VS_THINKING:  e = hud::EX_THINKING; break;
    case VS_TALKING:   e = hud::EX_TALKING; break;
    case VS_DONE:      e = hud::EX_HAPPY; break;
    case VS_ERROR:     e = hud::EX_ERROR; break;
    default:
      if (!voice::wsOpen) {
        work::Snap w = work::snapshot();
        if (w.st == work::W_THINKING) { e = hud::EX_THINKING; busy = true; }
        else if (w.st == work::W_TYPING) {
          e = hud::EX_IDLE; busy = true; in.hintW = 0.75f; in.hintX = 16.f * sinf(t * 0.0035f); in.hintY = 12.f;
        } else if (w.st == work::W_WAIT) { e = hud::EX_SLEEPY; busy = true; }
        else if (w.st == work::W_DONE && t - w.at < 2500) { e = hud::EX_HAPPY; busy = true; }
      }
      if (!busy && s == VS_IDLE) {
        uint32_t since = voice::lastActivity ? voice::lastActivity : bootMs;
        if (since && t - since > hud::SLEEPY_AFTER_MS) e = hud::EX_SLEEPY;
      }
      break;
  }
  return e;
}
// ---- privacy / listening dot: fixed screen-space overlay (not part of the face transform) ----
#define DOT_CX 233            // top-center; at y=44 the round panel's visible half-width is ~130 px
#define DOT_CY 44
#define DOT_R  7              // 14 px diameter
#define DOT_COLOR 0x07E0      // solid green (RGB565)
#define DOT_X0 (DOT_CX - DOT_R - 2)   // 18x18 square at even x/y/width (fill() writes 32-bit pixel pairs)
#define DOT_Y0 (DOT_CY - DOT_R - 1)
#define DOT_X1 (DOT_X0 + 18)
#define DOT_Y1 (DOT_Y0 + 18)
static bool dotShown = false; static uint32_t dotDraws = 0;
// ---- work-status text band: fixed screen-space overlay below the dot (dot ends y 46; band y 60..80), inside the circle (half-width >= 156 px there)
#define BAND_X0 80
#define BAND_W  306
#define BAND_Y0 60
#define BAND_H  (NF_H + 2)    // 21 px: 19 px glyph box + 1 px margin top/bottom
static uint8_t band[BAND_W * BAND_H] __attribute__((aligned(4)));    // alpha 0..15, 0 = transparent
static uint32_t bandSig = 0; static bool bandHas = false; static uint32_t bandDraws = 0, bandLastSeq = 0xFFFFFFFF;
static int asciiOf(const char *in, char *out, int cap) {   // UTF-8 -> printable ASCII ('?' per non-ASCII code point)
  int n = 0; for (const unsigned char *p = (const unsigned char *)in; *p && n < cap - 1; p++) {
    if (*p < 0x80) out[n++] = (*p >= 32) ? *p : ' '; else if ((*p & 0xC0) != 0x80) out[n++] = '?'; }
  out[n] = 0; return n;
}
static int textWidth(const char *txt, int len) {   // proportional width in px (pen in 1/16 px)
  int pen = 0; for (int i = 0; i < len; i++) { unsigned char ch = (unsigned char)txt[i]; if (ch < 32 || ch > 126) ch = '?'; pen += NF_GLYPH[ch - 32].adv16; }
  return (pen + 8) / 16;
}
static void bandRender(const char *txt, int len, int off) {   // off: scroll offset in px (0 = centered/static); text is pure white
  memset(band, 0, sizeof(band));
  int textW = textWidth(txt, len); bool scroll = textW > BAND_W;
  int period = textW + 40;
  for (int copy = 0; copy < (scroll ? 2 : 1); copy++) {
    int x0 = scroll ? (copy * period - off) : (BAND_W - textW) / 2;
    int pen = 0;
    for (int i = 0; i < len; i++) {
      unsigned char ch = (unsigned char)txt[i]; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = x0 + (pen + 8) / 16 + g.xo; pen += g.adv16;
      if (gx + g.w <= 0 || gx >= BAND_W || !g.w) continue;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t b = pgm_read_byte(d + r * bpr + c / 2), a = (c & 1) ? (b & 15) : (b >> 4);
        int x = gx + c; if (a && x >= 0 && x < BAND_W) { uint8_t &o = band[(1 + r) * BAND_W + x]; if (a > o) o = a; } }
    }
  }
}
static void bandFill(uint16_t *b, int w, int h, int ox, int oy) {   // composite band text on top of a face buffer region
  if (!bandHas) return;
  for (int y = max(BAND_Y0, oy); y < min(BAND_Y0 + BAND_H, oy + h); y++)
    for (int x = max(BAND_X0, ox); x < min(BAND_X0 + BAND_W, ox + w); x++) { uint8_t a = band[(y - BAND_Y0) * BAND_W + (x - BAND_X0)]; if (!a) continue;
      uint16_t &p = b[(y - oy) * w + (x - ox)];
      if (a >= 15) { p = 0xFFFF; continue; }                    // blend toward pure white (RGB565, native order)
      uint32_t r = p >> 11, g = (p >> 5) & 63, bl = p & 31;
      r += ((31 - r) * a + 7) / 15; g += ((63 - g) * a + 7) / 15; bl += ((31 - bl) * a + 7) / 15;
      p = (uint16_t)((r << 11) | (g << 5) | bl); }
}
static void dotFill(uint16_t *b, int w, int h, int ox, int oy) {   // composite the dot on top of a face buffer region
  for (int y = max(DOT_Y0, oy); y < min(DOT_Y1, oy + h); y++)
    for (int x = max(DOT_X0, ox); x < min(DOT_X1, ox + w); x++) {
      int dx = x - DOT_CX, dy = y - DOT_CY;
      if (dx * dx + dy * dy <= DOT_R * DOT_R + DOT_R) b[(y - oy) * w + (x - ox)] = DOT_COLOR;
    }
}
static uint32_t frames = 0, fpsT0 = 0, lastLog = 0, accRender = 0, accPush = 0, accArea = 0, lastStatus = 0;

// Colorize a plate region, paint the HUD parts that cross it, then the dot and status band. buf is the full-frame scratch.
static void pushRegion(int x, int y, int w, int h, bool dotOn) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > LCD_WIDTH) w = LCD_WIDTH - x;
  if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;
  x &= ~1; y &= ~1; w &= ~1; h &= ~1;
  if (w < 2 || h < 2) return;
  hud::paint(buf, w, h, x, y);
  if (dotOn) dotFill(buf, w, h, x, y);
  bandFill(buf, w, h, x, y);
  modes::overlayWindow(buf, w, h, x, y, millis());
  gfx->draw16bitRGBBitmap(x, y, buf, w, h);
  accArea += (uint32_t)w * (uint32_t)h;
}

static void fillModeSnap(modes::Snap &in, uint32_t t, const touch::Snap &tp) {
  memset(&in, 0, sizeof(in));
  in.now = t;
  time_t wall = time(nullptr);
  struct tm tmv;
  if (wall > 1700000000 && localtime_r(&wall, &tmv)) {
    in.timeOk = true;
    in.hour = tmv.tm_hour; in.minute = tmv.tm_min; in.sec = tmv.tm_sec;
    in.mday = tmv.tm_mday; in.mon = tmv.tm_mon + 1; in.year = tmv.tm_year + 1900; in.wday = tmv.tm_wday;
  }
  in.uptimeSec = t / 1000;
  in.wifi = wifi_mgr::online();
  in.rssi = in.wifi ? WiFi.RSSI() : 0;
  in.radioOff = wifi_mgr::radioIsOff();
  in.setupAp = wifi_mgr::portalActive();
  in.offline = in.radioOff || wifi_mgr::inAutoOffline() || (!in.wifi && wifi_mgr::bootFinished());
  if (!in.timeOk) {
    in.hour = (int)((in.uptimeSec / 3600) % 24);
    in.minute = (int)((in.uptimeSec / 60) % 60);
    in.sec = (int)(in.uptimeSec % 60);
  }
  in.wakeWord = REQUIRE_WAKE_WORD != 0;
  in.ntfy = work::streamUp;
  in.session = voice::wsOpen && voice::sessionReady;
  in.muted = audio::micMuted;
  in.night = idle::nightOn();
  in.mic = audio::micLevel;
  in.play = audio::level;
  for (int i = 0; i < 4; i++) in.band[i] = audio::band[i];
  (void)tp;
}

static void applyPanel(uint32_t t) {
  uint8_t hw = 255;
  if (idle::hwByte(t, timer::running(), hw) || voice::panelDirty) {
    voice::panelDirty = false;
    gfx->setBrightness(hw);
  }
}

void loop() {
  uint32_t t = millis();
  if (!imuOk) { touch::poll(); audio::applyVolumeIfNeeded(); }   // IMU task owns Wire while it is running
  Shared s;
  portENTER_CRITICAL(&mux); s = sh; sh.dizzy = false; portEXIT_CRITICAL(&mux);
  timer::tick(t);
  if (timer::takeChime()) audio::requestChime();
  if (timer::takeAnnounce()) {
    const char *lab = timer::caption();
    if (lab && lab[0] && strcmp(lab, "TIMER") && strcmp(lab, "POMODORO"))
      snprintf(voice::timerSay, sizeof(voice::timerSay), "Sir, the %s timer is complete.", lab);
    else strlcpy(voice::timerSay, "Sir, the timer is complete.", sizeof(voice::timerSay));
    voice::timerSayWait = true;
    idle::poke(t);
    modes::invalidate();
  }
  bool down = gestures::isFaceDown();
  static bool wasDown = false;
  if (down != wasDown) {
    wasDown = down;
    idle::setFaceDown(down);
    voice::panelDirty = true;
    Serial.printf("imu: face-%s, privacy %s\n", down ? "down" : "up", down ? "mute" : "restore");
  }
  static bool userMute = false;
  audio::micMuted = userMute || down;
  if (gestures::takeShake()) {
    hud::poke(hud::EX_SURPRISED, 800, t);
    idle::poke(t); voice::panelDirty = true;
    voice::shakeWakeReq = true;
    Serial.println("imu: shake wake");
  }
  if (voice::state == VS_LISTENING || voice::state == VS_TALKING || audio::playing) idle::poke(t);
  static uint32_t lastNtfy = 0;
  work::Snap early = work::snapshot();
  if (early.seq != lastNtfy) { lastNtfy = early.seq; idle::poke(t); voice::panelDirty = true; }
  if (sayq::waiting()) { idle::poke(t); voice::panelDirty = true; }
  // work-status band: rebuild when the message, state or scroll position changes; clear 10 s after "done"
  work::Snap ws = work::snapshot();
  if (ws.st == work::W_DONE && t - ws.at > 10000) { work::clearIfSeq(ws.seq); ws.st = work::W_NONE; ws.text[0] = 0; }
  char atxt[128]; int alen = (ws.st != work::W_NONE) ? asciiOf(ws.text, atxt, sizeof(atxt)) : 0;
  static bool errShown = false;   // voice error (e.g. xAI 403) overrides the work text until a connect succeeds
  bool errBand = voice::errMsg[0] && !voice::wsOpen;
  if (errBand) { alen = asciiOf(voice::errMsg, atxt, sizeof(atxt)); }
  if (errBand != errShown) { errShown = errBand; Serial.printf("error band: %s\n", errBand ? "shown" : "cleared"); }
  int atw = textWidth(atxt, alen);
  int boff = (atw > BAND_W) ? (int)((t / 25) % (uint32_t)(atw + 40)) : 0;   // ~40 px/s marquee
  uint32_t sig = ws.seq * 1000003u + (uint32_t)boff * 31u + (uint32_t)ws.st + (errBand ? 0x80000000u + (uint32_t)alen * 7919u : 0);
  bool bandChange = (sig != bandSig);
  if (bandChange) {
    bandSig = sig; bandHas = alen > 0;
    if (bandHas) bandRender(atxt, alen, boff); else memset(band, 0, sizeof(band));
  }
  bool wantDot = voice::sendingMic();
  bool dotChange = wantDot != dotShown;
  hud::Input in;
  memset(&in, 0, sizeof(in));
  in.now = t;
  in.talk = audio::level;
  in.mic = audio::micLevel;
  if (imuOk) { in.tiltX = s.ox; in.tiltY = s.oy; in.roll = s.rot; }
  if (s.dizzy) hud::poke(hud::EX_SURPRISED, 800, t);   // a shake still startles him
  if (sayq::takePulse()) hud::poke(hud::EX_HAPPY, 900, t);   // brief HUD pulse when a spoken ntfy reply arrives
  in.base = baseExpr(t, in);
  touch::Snap tp = touch::snapshot();
  if (tp.down) {                       // finger wins over the IMU gaze until it lifts
    in.tiltX = 0; in.tiltY = 0; in.hintW = 1.f; in.hintX = tp.gx; in.hintY = tp.gy;
  }
  if (tp.down) idle::poke(t);
  int sw = touch::takeSwipe();
  if (sw) {
    modes::cycle(sw < 0 ? 1 : -1, t);   // swipe left -> next mode
    idle::poke(t); voice::panelDirty = true;
    Serial.printf("touch: swipe %s -> %s\n", sw < 0 ? "left" : "right", modes::key());
  }
  if (touch::takeDouble()) {
    idle::poke(t);
    if (wifi_mgr::portalActive()) {
      wifi_mgr::requestPortalCancel(); modes::invalidate();
      Serial.println("touch: double-tap cancels setup AP");
    } else if (modes::face()) {
      theme::cycle(); hud::invalidate(); modes::showTitle(t);
      Serial.printf("touch: double-tap theme %s\n", theme::name());
    } else if (modes::id() == modes::TIMER) {
      timer::reset(); modes::invalidate();
      Serial.println("touch: double-tap timer reset");
    } else if (modes::id() == modes::CLOCK) {
      wifi_mgr::toggleManualOffline(); modes::invalidate();
      Serial.println("touch: double-tap clock, toggle manual offline");
    }
  }
  if (touch::takeTap()) {
    idle::poke(t);
    if (wifi_mgr::portalActive()) {
      wifi_mgr::requestPortalCancel(); modes::invalidate();
      Serial.println("touch: tap cancels setup AP");
    } else if (music::pillHit(tp.x, tp.y)) {
      music::togglePause(); modes::invalidate();
      Serial.println("touch: tap now-playing pill");
    } else if (modes::id() == modes::TIMER) {
      timer::toggle(t); modes::invalidate();
      Serial.println("touch: tap timer toggle");
    } else {
      if (music::audible()) music::setDuck(true);
      voice::touchTapReq = true; hud::poke(hud::EX_HAPPY, 700, t);
    }
  }
  if (touch::takeClockLong()) {
    idle::poke(t);
    if (modes::id() == modes::CLOCK && !wifi_mgr::portalActive()) {
      wifi_mgr::requestPortal();
      modes::invalidate();
      Serial.println("touch: clock long-press, starting Jarvis-Setup AP");
    }
  }
  if (touch::takeLong()) {
    if (modes::id() == modes::CLOCK || wifi_mgr::portalActive()) {
      // Clock uses the 1.5 s hold for Wi-Fi setup; do not mute on the 1 s mark.
    } else {
      userMute = !userMute;
      audio::micMuted = userMute || down;
      idle::poke(t);
      Serial.printf("touch: long-press, mic %s\n", audio::micMuted ? "muted" : "live");
      if (!audio::micMuted) hud::poke(hud::EX_HAPPY, 600, t);
    }
  }
  {
    uint8_t ev = wifi_mgr::takeEvent();
    if (ev == wifi_mgr::EV_OFFLINE) { modes::showToast("OFFLINE", t); voice::panelDirty = true; }
    else if (ev == wifi_mgr::EV_ONLINE) { modes::showToast("ONLINE", t); voice::panelDirty = true; }
    else if (ev == wifi_mgr::EV_RADIO_OFF) { modes::showToast("RADIO OFF", t); voice::panelDirty = true; }
    else if (ev == wifi_mgr::EV_SETUP) { modes::showToast("SETUP AP", t); modes::setId(modes::CLOCK, t); voice::panelDirty = true; }
    if (ev == wifi_mgr::EV_ONLINE) govee::requestDiscover();
  }
  {
    bool duck = voice::state == VS_LISTENING || voice::state == VS_THINKING || voice::state == VS_TALKING || audio::playing;
    music::setDuck(duck);
    if (wifi_mgr::portalActive() || wifi_mgr::radioIsOff()) {
      if (music::active()) music::stop();
    }
    if (music::takeDirty()) { modes::invalidate(); voice::panelDirty = true; }
  }
  applyPanel(t);
  uint32_t tr0 = micros();
  hud::tick(in);
  modes::Snap ms;
  fillModeSnap(ms, t, tp);
  uint32_t tp0 = micros();
  if (!modes::face()) {
    static uint32_t lastModePaint = 0;
    bool need = modes::consumeFull() || modes::dirty(ms) || modes::titleVisible(t);
    if (need && (modes::id() != modes::VIS || t - lastModePaint >= 28)) {
      modes::paint(buf, ms);
      lastModePaint = t;
      for (int y = 0; y < LCD_HEIGHT; y += 120) {
        int bh = min(120, LCD_HEIGHT - y); bh &= ~1;
        gfx->draw16bitRGBBitmap(0, y, buf + y * LCD_WIDTH, LCD_WIDTH, bh);
        accArea += (uint32_t)LCD_WIDTH * (uint32_t)bh;
      }
    }
  } else {
    bool full = hud::consumeFull() || modes::consumeFull();
    hud::Rect rects[16];
    int nrect = hud::collect(rects, 16);
    if (full) {
      for (int y = 0; y < LCD_HEIGHT; y += 120) {
        int bh = min(120, LCD_HEIGHT - y); bh &= ~1;
        pushRegion(0, y, LCD_WIDTH, bh, wantDot);
      }
    } else {
      for (int i = 0; i < nrect; i++) pushRegion(rects[i].x, rects[i].y, rects[i].w, rects[i].h, wantDot);
      if (modes::titleVisible(t)) pushRegion(140, 32, 186, 28, wantDot);
      if (timer::active()) pushRegion(80, 388, 306, 24, wantDot);
      if (music::pillVisible()) pushRegion(70, 396, 326, 32, wantDot);
      if (modes::toastVisible(t)) pushRegion(120, 64, 226, 28, wantDot);
    }
  }
  uint32_t tp1 = micros();
  if (modes::face() && dotChange) {
    pushRegion(DOT_X0, DOT_Y0, DOT_X1 - DOT_X0, DOT_Y1 - DOT_Y0, wantDot);
    dotShown = wantDot; dotDraws++;
    Serial.printf("dot: %s (ws %s session %s uplink %d)\n", wantDot ? "on" : "off",
                  voice::wsOpen ? "open" : "closed", voice::sessionReady ? "ready" : "-", (int)audio::uplinkEnabled);
  } else if (dotChange) {
    dotShown = wantDot;
  }
  if (modes::face() && bandChange) {
    int x = BAND_X0 & ~1, y = BAND_Y0 & ~1;
    int w = ((BAND_X0 + BAND_W + 1) & ~1) - x;
    int h = ((BAND_Y0 + BAND_H + 1) & ~1) - y;
    pushRegion(x, y, w, h, wantDot);
    bandDraws++;
    if (ws.seq != bandLastSeq) {
      bandLastSeq = ws.seq; int lit = 0; for (int i = 0; i < BAND_W * BAND_H; i++) lit += band[i] != 0;
      Serial.printf("work: drew status band state=%s chars=%d scroll=%d text_px=%d face=%s expr=%s\n", work::W_NAME[ws.st], alen, atw > BAND_W, lit,
                    voice::wsOpen ? "voice" : (ws.st == work::W_NONE ? "idle" : work::W_NAME[ws.st]), hud::exprName());
    }
  }
  accRender += tp0 - tr0; accPush += tp1 - tp0; frames++;
#if TILT_LOG
  if (t - lastLog >= 100) {
    Serial.printf("tilt %s %.1f %.1f roll %.1f gyro %.0f\n", imuOk ? (s.moving ? "MOVING" : "STILL") : "NOIMU", s.tx, s.ty, s.roll, s.gyro);
    lastLog = t;
  }
#endif
  // serial: single-key debug (s0/s1, m, t, w, d) and "expr <name>" lines for the face
  if (Serial.available()) {
    int ch = Serial.read();
    static bool sPrefix = false;   // 's0' / 's1' = wiggle servo 0/1 locally (no voice session)
    static char eline[32]; static uint8_t eln = 0;
    if (sPrefix) { sPrefix = false;
      if (ch == '0' || ch == '1') { const char *e = servo::request(ch - '0', servo::A_WIGGLE); Serial.printf("serial: s%c wiggle -> %s\n", ch, e ? e : "queued"); } }
    else if (eln == 0 && ch == 's') sPrefix = true;
    else if (eln == 0 && ch == 'm') { voice::testMotor = true; voice::testReq = true; }   // injects "모터 0번 움직여봐"
    else if (eln == 0 && ch == 't') voice::testReq = true;
    else if (eln == 0 && ch == 'w') { voice::testShort = true; voice::testReq = true; }
    else if (eln == 0 && ch == 'd' && !audio::dumpWant) {
      if (!audio::dumpBuf) audio::dumpBuf = (int16_t *)heap_caps_malloc(16000 * 3 * 8, MALLOC_CAP_SPIRAM);
      if (audio::dumpBuf) { audio::dumpFrames = 0; audio::dumpWant = 16000 * 3; Serial.println("dump: capturing 3 s"); }
    } else if (ch == '\n' || ch == '\r') {
      eline[eln] = 0;
      if (eln >= 5 && !strncmp(eline, "expr ", 5)) {
        const char *arg = eline + 5;
        while (*arg == ' ') arg++;
        if (!strcmp(arg, "?") || !strcmp(arg, "help"))
          Serial.println("expr: idle listening thinking talking happy sleepy surprised unimpressed error demo auto");
        else if (hud::command(arg))
          Serial.printf("expr: %s (%s)\n", hud::demoOn() ? "demo" : (hud::overrideId() < 0 ? "auto" : hud::EXPR_NAME[hud::overrideId()]), hud::exprName());
        else Serial.println("expr: unknown name");
      }
      eln = 0;
    } else if (eln < sizeof(eline) - 1 && ch >= 32) eline[eln++] = (char)ch;
  }
  if (audio::dumpBuf && !audio::dumpWant && audio::dumpFrames) {
    Serial.setTxTimeoutMs(200);
    Serial.printf("DUMP_BEGIN %u\n", (unsigned)audio::dumpFrames);
    const uint8_t *p = (const uint8_t *)audio::dumpBuf; size_t n = audio::dumpFrames * 8; char line[4200]; size_t ol;
    for (size_t i = 0; i < n; i += 3072) { mbedtls_base64_encode((unsigned char *)line, sizeof(line), &ol, p + i, min((size_t)3072, n - i)); line[ol] = 0; Serial.println(line); }
    Serial.println("DUMP_END"); Serial.setTxTimeoutMs(0); audio::dumpFrames = 0;
  }
  static uint32_t lastMicLog = 0;
  if (t - lastMicLog >= MIC_LOG_MS) {
    lastMicLog = t;
    audio::logMic("periodic");
  }
  if (t - lastStatus >= 2000) {
    float sec = (t - fpsT0) / 1000.f; float fps = sec > 0 ? frames / sec : 0;
    Serial.printf("status: %s expr %s/%s fps %.0f render %uus push %uus | wifi %s rssi %d | ws %s session %s reconnects %u connected %us wakes %u gate %u%% dot %d mute %d touch %s es8311 %s ntfy %s/%u/%u | up %.1f kB/s (skip %u B) down %.1f kB/s play %u ms | underrun %u (tot %u) gap %ums (tot %ums) minbuf %dms netgap %ums sendmax %ums audloop %uus wr %uus late %u (tot %u) | "
                  "mic %.0f ref %.0f aec %.0f floor %.0f pass %u%% refclip %d updrop %d aec %uus/%dsmp | sens %s/%u gain %.2f gate %.0f vad %.2f | heap %u (min %u) psram %u | int %u (blk %u)\n",
      VS_NAME[voice::state], hud::exprName(), hud::demoOn() ? "demo" : (hud::overrideId() < 0 ? "auto" : "hold"),
      fps, frames ? (unsigned)(accRender / frames) : 0, frames ? (unsigned)(accPush / frames) : 0,
      wifi_mgr::radioIsOff() ? "off" : (wifi_mgr::online() ? "up" : (wifi_mgr::portalActive() ? "ap" : "down")), wifi_mgr::online() ? WiFi.RSSI() : 0,
      voice::wsOpen ? "open" : "closed", voice::sessionReady ? "ready" : "-",
      (unsigned)voice::reconnects, (unsigned)voice::connectedSec(), (unsigned)audio::wakes, audio::stChunks ? (unsigned)(audio::stGate * 100 / audio::stChunks) : 0, (int)dotShown, (int)audio::micMuted, !touch::ready() ? "off" : (tp.down ? "down" : "up"), audio::codecAttempt ? (audio::codecAttempt == 1 ? "ok@1" : audio::codecAttempt == 2 ? "ok@2" : audio::codecAttempt == 3 ? "ok@3" : audio::codecAttempt == 4 ? "ok@4" : "ok@5") : "FAIL", work::streamUp ? "up" : "down", (unsigned)work::rxMsgs, (unsigned)work::reconnects,
      voice::stUp / 1024.f / sec, (unsigned)voice::stUpSkip, voice::stDown / 1024.f / sec, (unsigned)(audio::play.used() / 32),
      (unsigned)audio::stUnderrun, (unsigned)audio::totUnderrun, (unsigned)audio::stStarveMs, (unsigned)audio::totStarveMs,
      audio::stPlayMinMs == 0xFFFFFFFF ? -1 : (int)audio::stPlayMinMs, (unsigned)voice::stDownGapMax, (unsigned)voice::stSendMaxMs,
      (unsigned)audio::stLoopMaxUs, (unsigned)audio::stWrMaxUs, (unsigned)audio::stI2sLate, (unsigned)audio::totI2sLate,
      audio::stMic, audio::stRef, audio::stOut, (float)audio::floorRms, audio::stChunks ? (unsigned)(audio::stPass * 100 / audio::stChunks) : 0, audio::stRefClip, audio::stUpDrop, (unsigned)audio::stAecUs, audio::chunk,
      audio::sensName(), (unsigned)audio::sensitivity(), audio::micGain(), audio::gateThreshold(), audio::vadThreshold(),
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getFreePsram(),
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    voice::stUp = voice::stDown = voice::stUpSkip = 0; audio::stMic = audio::stRef = audio::stOut = 0; audio::stRefClip = audio::stUnderrun = audio::stUpDrop = 0; audio::stPass = audio::stChunks = audio::stGate = 0;
    audio::stStarveMs = audio::stLoopMaxUs = audio::stWrMaxUs = audio::stI2sLate = 0; audio::stPlayMinMs = 0xFFFFFFFF; voice::stDownGapMax = voice::stSendMaxMs = 0;
    lastStatus = t; fpsT0 = t; frames = 0; accRender = accPush = accArea = 0;
  }
  uint32_t dt = millis() - t; if (dt < 16) delay(16 - dt);
}
