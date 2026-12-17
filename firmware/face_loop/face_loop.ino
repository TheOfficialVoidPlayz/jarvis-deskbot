// Deskbot face loop for Waveshare ESP32-S3-Touch-AMOLED-1.75 (CO5300 QSPI, 466x466).
// Display bus/pins/constructor from Waveshare examples/arduino/01_HelloWorld + Mylibrary/pin_config.h.
// IMU init from Waveshare examples/arduino/04_LVGL_QMI8658_ui (+ gyro per SensorLib QMI8658 examples).
#include <Arduino.h>
#include "Arduino_GFX_Library.h"
#include "face.h"
#include "hud.h"   // symlink to ../voice_buddy/hud.h (Arduino only compiles headers inside the sketch folder)
#include <Wire.h>
#include "SensorQMI8658.hpp"

// ---- IMU -> screen axis mapping (calibrate with Serial output) ----
// screen +X = right, +Y = down.
#define AXIS_SWAP_XY 1   // 1: use accel Y for screen X and accel X for screen Y
#define AXIS_SIGN_X  (-1)
#define AXIS_SIGN_Y  (+1)
#define SHAKE_DIZZY  1
#define SHAKE_THRESH 8.f  // accel-energy threshold; also needs corrected gyro > 250 dps
#define IMU_HZ       200
// QSPI clock: Waveshare examples use the Arduino_GFX default ESP32QSPI_FREQUENCY = 40 MHz.
// No official source for higher; try 80000000 only as an experiment.
#define QSPI_HZ      40000000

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

// ---- shared IMU -> render state (guarded by spinlock) ----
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
      shakeE = shakeE * 0.95f + m * m;   // decay tuned for 200 Hz (~same window as before)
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
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // never block the render loop if the USB serial host is not reading
  if (!gfx->begin(QSPI_HZ)) Serial.println("gfx->begin() failed!");
  gfx->fillScreen(RGB565_BLACK);
  gfx->setBrightness(255);
  buf = (uint16_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) buf = (uint16_t *)malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) { Serial.println("framebuffer alloc failed"); while (1) delay(1000); }
  plate = (uint8_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT);
  if (!plate) plate = (uint8_t *)malloc(LCD_WIDTH * LCD_HEIGHT);
  if (!plate) { Serial.println("hud plate alloc failed"); while (1) delay(1000); }
  hud::rng = esp_random();
  hud::buildPlate(plate, LCD_WIDTH);
  hud::command("demo");   // eyes-only build cycles every expression; "expr auto" holds idle
  Wire.begin(IIC_SDA, IIC_SCL);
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
    xTaskCreatePinnedToCore(imuTask, "imu", 4096, nullptr, 3, nullptr, 0);   // core 0; loop() runs on core 1
  }
  Serial.println("face_loop started — expr: idle listening thinking talking happy sleepy surprised unimpressed error demo auto");
}

static uint32_t frames = 0, fpsT0 = 0, lastLog = 0, accRender = 0, accPush = 0, accArea = 0;

static void pushRegion(int x, int y, int w, int h) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > LCD_WIDTH) w = LCD_WIDTH - x;
  if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;
  x &= ~1; y &= ~1; w &= ~1; h &= ~1;
  if (w < 2 || h < 2) return;
  hud::paint(buf, w, h, x, y);
  gfx->draw16bitRGBBitmap(x, y, buf, w, h);
  accArea += (uint32_t)w * (uint32_t)h;
}

void loop() {
  uint32_t t = millis();
  Shared s;
  portENTER_CRITICAL(&mux); s = sh; sh.dizzy = false; portEXIT_CRITICAL(&mux);
  hud::Input in;
  memset(&in, 0, sizeof(in));
  in.now = t; in.base = hud::EX_IDLE;
  if (imuOk) { in.tiltX = s.ox; in.tiltY = s.oy; in.roll = s.rot; }
  if (s.dizzy) hud::poke(hud::EX_SURPRISED, 800, t);
  uint32_t tr0 = micros();
  hud::tick(in);
  bool full = hud::consumeFull();
  hud::Rect rects[16];
  int nrect = hud::collect(rects, 16);
  uint32_t tp0 = micros();
  if (full) {
    for (int y = 0; y < LCD_HEIGHT; y += 120) {
      int bh = min(120, LCD_HEIGHT - y); bh &= ~1;
      pushRegion(0, y, LCD_WIDTH, bh);
    }
  } else {
    for (int i = 0; i < nrect; i++) pushRegion(rects[i].x, rects[i].y, rects[i].w, rects[i].h);
  }
  uint32_t tp1 = micros();
  accRender += tp0 - tr0; accPush += tp1 - tp0; frames++;
  if (Serial.available()) {
    static char line[32]; static uint8_t ln = 0;
    int ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      line[ln] = 0;
      if (ln >= 5 && !strncmp(line, "expr ", 5)) {
        const char *arg = line + 5; while (*arg == ' ') arg++;
        if (hud::command(arg)) Serial.printf("expr: %s (%s)\n", hud::demoOn() ? "demo" : (hud::overrideId() < 0 ? "auto" : hud::EXPR_NAME[hud::overrideId()]), hud::exprName());
        else Serial.println("expr: unknown (idle listening thinking talking happy sleepy surprised unimpressed error demo auto)");
      }
      ln = 0;
    } else if (ln < sizeof(line) - 1 && ch >= 32) line[ln++] = (char)ch;
  }
  if (t - lastLog >= 100) {
    float sec = (t - fpsT0) / 1000.f; float fps = sec > 0 ? frames / sec : 0;
    Serial.printf("fps %.1f expr %s render %uus push %uus area %u | %s tilt %.1f %.1f roll %.1f off %.1f %.1f rot %.1f gyro %.0f gbias %.1f %.1f %.1f acc %.2f %.2f %.2f base %.2f %.2f %.2f\n",
      fps, hud::exprName(), (unsigned)(accRender / frames), (unsigned)(accPush / frames), (unsigned)(accArea / frames),
      imuOk ? (s.moving ? "MOVING" : "STILL") : "NOIMU", s.tx, s.ty, s.roll, s.ox, s.oy, s.rot * 57.2958f,
      s.gyro, s.gb[0], s.gb[1], s.gb[2], s.acc[0], s.acc[1], s.acc[2], s.base[0], s.base[1], s.base[2]);
    lastLog = t; fpsT0 = t; frames = 0; accRender = accPush = accArea = 0;
  }
  uint32_t dt = millis() - t; if (dt < 16) delay(16 - dt);  // ~60 fps cap, as in the first flash
}
