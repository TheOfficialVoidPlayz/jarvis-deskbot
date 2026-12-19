# Jarvis Deskbot

A Jarvis-themed build of [deskbot](https://github.com/summer-exe/deskbot) (Apache 2.0, Copyright 2026 summer-exe). The firmware is the upstream `voice_buddy` sketch: animated eyes, xAI Grok realtime voice, and optional servo motion, with the spoken assistant set to Jarvis.

Jarvis is calm, precise, and a little dry. He addresses you as "Sir" and keeps replies short enough to say out loud. The personality text is `firmware/voice_buddy/persona.txt`. `persona.h` is generated from that file and is what the voice session actually sends.

```bash
python3 firmware/voice_buddy/gen_persona.py
```

Upstream ships no generator; `gen_persona.py` reproduces the same one-literal-per-line header. It also writes two addenda: `persona_noservo.txt` (motors are not fitted) and `persona_servo.txt` (call `move_servo`). The session sends exactly one of them, chosen from whether a PCA9685 answered at boot. The spoken voice is `leo` (`XAI_VOICE` in `firmware/voice_buddy/voice.h`): the [xAI voice list](https://docs.grok.com/developers/model-capabilities/audio/voice) describes it as an authoritative, strong British accent, which is the British male match. `eve` is also British, and upbeat. Playback speed is `0.9` (`audio.output.speed`, range 0.7 to 1.5) so the delivery sits a little under normal. The realtime session has no separate style field.

## No-Servo Quick Start (Face + Voice Only)

The Waveshare board is enough. Servos and the PCA9685 are not required, and the firmware does not wait on them.

1. Power the board from USB-C, or from the LiPo if it is already in the case. The display, microphones, and speaker are on the board.
2. Copy `firmware/voice_buddy/secrets.example.h` to `firmware/voice_buddy/secrets.h` and fill in Wi-Fi and an [xAI API key](https://console.x.ai). `secrets.h` is git-ignored.
3. Compile and flash `firmware/voice_buddy` with the command in [Setup and flash](#setup-and-flash).

On boot the serial log says `servo: SDA18/SCL16 idle - no PCA9685 wired, face and voice only` (or `no PCA9685 on SDA18/SCL16` if the pins answer quickly). Jarvis speaks as `leo`. The HUD follows listening, thinking, and talking. The voice session does not advertise a servo tool, and the persona tells him the motors are not fitted, so he will not offer to nod or wiggle.

`firmware/face_loop` is the same face with no Wi-Fi and no key, if you only want the eyes.

When the PCA9685 and the two MG90S arrive, wire the driver to SDA 18 / SCL 16 and the servos to channels 0 and 1, then reboot the same firmware. It probes that bus once, and only then adds `move_servo` and the servo paragraph to the voice session. Set `ENABLE_SERVOS` to `0` at the top of `firmware/voice_buddy/voice_buddy.ino` if you want that probe skipped entirely. The default is `1` (detect).

`REQUIRE_WAKE_WORD` in that same file defaults to `1`. Jarvis stays silent unless the utterance contains his name. Matching is case-insensitive and accepts common mishearings (`Jarvis`, `Jarvus`, `Jarvas`, `Jervis`, and a few close spellings such as `Jarvice`). Anything else produces no reply audio and no transcript turn; the face returns to idle, and the serial log prints `wake: ignored (no wake word)`. Serial `t`, `w`, and `m`, and a servo tool follow-up, still speak. Set `REQUIRE_WAKE_WORD` to `0` to answer every utterance.

## Face

The round display is a J.A.R.V.I.S. HUD: a black field (so the AMOLED pixels stay off), cyan `#00E5FF` rings and tick marks, and two glowing eyes that carry the expression. The renderer is `firmware/voice_buddy/hud.h`. It keeps the static bezel as a luminance plate in PSRAM and each frame only repaints the eyes, mouth, and the arc segments that moved, so the audio tasks keep the CPU. There is no LVGL in this sketch; the panel is driven by Arduino_GFX with partial updates. Entering sleepy or error repaints the whole disc once, because the bezel itself dims or turns amber.

Expressions ease into each other. Blinks, a slow breathing glow, glancing, and the ring rotation keep running on top of that.

| Expression | When you see it | What it does |
| --- | --- | --- |
| `idle` | Voice idle, and while waking (boot / connecting, eyes scanning) | Breathing glow, random blinks, slow ring rotation, the occasional glance |
| `listening` | Server VAD hears you | Eyes widen. Side bars and the rings follow the mic level (`audio::micLevel`) |
| `thinking` | Waiting on a reply, or an ntfy `thinking` status | Eyes narrow and look up, arcs spin, three dots |
| `talking` | Speaker is playing the reply | Eyes and the mouth waveform follow playback amplitude |
| `happy` | End of a reply, or an ntfy `done` | `^ ^` eyes and a small bounce |
| `sleepy` | 45 s with nothing said (`SLEEPY_AFTER_MS`), or an ntfy `wait` | Half-lids, dim bezel |
| `surprised` | A hard shake, or set explicitly | Round eyes and a ring flash |
| `unimpressed` | Set explicitly | Flat lids, a look to the side |
| `error` | Wi-Fi, audio, or API failure. Alias `offline` | Same family of lids, amber instead of cyan, caption `OFFLINE` |

The voice state machine picks the expression. A held mood replaces that until you clear it or start demo mode. A shake still flashes `surprised` for under a second, then the held mood or the state machine returns.

**Serial** (115200), as a whole line:

```text
expr idle
expr listening
expr thinking
expr talking
expr happy
expr sleepy
expr surprised
expr unimpressed
expr error
expr demo
expr auto
```

`expr demo` cycles all nine. `expr auto` gives the face back to the state machine. `expr ?` prints the list. The single-key debug commands (`s0`, `s1`, `m`, `t`, `w`, `d`) are still there. `m` injects a motor test only when a PCA9685 was found; otherwise the serial log says the test was skipped.

## Touch

The glass is a CST9217 on the board I2C bus (SDA 15, SCL 14, address `0x5A`, reset GPIO 40, interrupt GPIO 11), read by SensorLib's `TouchDrvCST92xx` in `firmware/voice_buddy/touch.h`. If the controller does not answer, setup logs `touch: CST9217 not found` and continues with the face and the voice.

- **Drag or hold:** the eyes follow the finger and ignore the IMU gaze until you lift it.
- **Short tap:** a brief happy face. A tap reconnects the voice session when the socket is closed, and stops playback when Jarvis is talking.
- **Long-press (about one second):** mute or unmute the microphone. While muted, uplink audio stops, the listening dot goes out, and the face stays unimpressed until the next long-press.

**ntfy** (the work-status feed, `ENABLE_NTFY` in `voice_buddy.ino`). A message may include `"expr"`. `firmware/voice_buddy/jarvis_status.sh` posts either a work state or an expression:

```bash
./firmware/voice_buddy/jarvis_status.sh thinking "Checking the calendar, Sir."
./firmware/voice_buddy/jarvis_status.sh happy "As you wish."
./firmware/voice_buddy/jarvis_status.sh demo
./firmware/voice_buddy/jarvis_status.sh auto
```

`thinking`, `typing`, `wait`, `done`, and `idle` are work states: they still drive the status band, and while the voice socket is closed they also pick the face (`thinking`, `wait` → sleepy, `done` → a short happy). Any other name above is a held expression. Sending `{"expr":"auto"}` clears it.

`firmware/face_loop` is the same face with no keys and no network. It boots into `expr demo`.

Preview frames of every expression, rendered by the firmware's own `hud.h`, are in [docs/hud_expressions.png](docs/hud_expressions.png) and [docs/hud_demo.gif](docs/hud_demo.gif). Regenerate them with:

```bash
g++ -O2 -std=c++17 -o /tmp/hud_preview tools/hud_preview.cpp -lm
/tmp/hud_preview /tmp/hud_out
```

## Hardware

Per robot, same bill of materials as upstream:

| Part | Qty | Notes |
| --- | --- | --- |
| Waveshare ESP32-S3-Touch-AMOLED-1.75 (standard, no GPS) | 1 | Onboard ES7210 mics, ES8311 speaker codec, QMI8658 IMU |
| MG90S metal-gear micro servo (180°) | 2 | Optional motion |
| PCA9685 16-channel PWM servo driver | 1 | I2C; channels 0 and 1 |
| 3.7 V LiPo, about 3000 mAh, JST MX1.25 2-pin | 1 | One-cell pack |
| Fixed 5 V 3 A **boost** module | 1 | Servo power. See below. |
| SPST power switch rated for at least 5 A DC | 1 | AC ratings on cheap switches do not carry over to DC |
| 1000 µF, at least 10 V electrolytic | 1 | Across the servo V+ rail |
| JST MX1.25 2-pin pigtail | 1 | Battery lead |

**The 5 V module has to be a boost converter, not a buck.** A single 3.7 V LiPo sits at about 3.0–4.2 V. A buck converter only steps voltage down, so it cannot make a 5 V servo rail from that pack. The boost feeds the PCA9685 and the MG90S servos. Do not power the servos from the board's 3.3 V rail. Before trusting a no-name boost board, check that the 5 V rail stays at or above about 4.6 V with both servos stalled.

Prices and shop links move; the [upstream BOM](https://github.com/summer-exe/deskbot#hardware-bom) is the one to recheck. Wiring is in [docs/wiring.png](docs/wiring.png). Printable bodies are in [`cad/`](cad/) (still work in progress upstream). The STL set includes several head shapes from the original lineup. `mina_head_*.stl` is the hex head; this firmware's voice is Jarvis whichever head you print.

## Setup and flash

Tested upstream with arduino-cli 1.5.1 and the esp32 core 3.3.10.

1. Install the libraries from Waveshare's [ESP32-S3-Touch-AMOLED-1.75 examples](https://www.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75) (`examples/arduino/libraries`). `voice_buddy` needs `GFX_Library_for_Arduino` and `SensorLib`.
2. Copy `firmware/voice_buddy/secrets.example.h` to `firmware/voice_buddy/secrets.h` and fill in Wi-Fi and an [xAI API key](https://console.x.ai). `secrets.h` is git-ignored. Never commit it. You can also generate it with `python3 gen_secrets.py` from `WIFI_SSID`, `WIFI_PASSWORD`, and `XAI_API_KEY` (optional `SUMMARY_WEBHOOK_URL`, `SUMMARY_WEBHOOK_KEY`, `NTFY_TOPIC`).
3. Compile and upload:

```bash
arduino-cli compile --upload -p <port> \
  --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,CDCOnBoot=cdc" \
  --libraries <path-to-waveshare>/examples/arduino/libraries firmware/voice_buddy
```

`firmware/face_loop` is the eyes-only demo and needs no keys.

A compile of `firmware/voice_buddy` with arduino-cli 1.6.1, esp32 core 3.3.10, GFX Library for Arduino 1.6.5, and SensorLib 0.3.1 succeeds on this tree: 1,287,399 bytes, 40% of the 3 MB app partition. `firmware/face_loop` is 463,530 bytes, 14%. GFX 1.6.4 does not compile against the board manager's current 3.3.10: `spiFrequencyToClockDiv` now takes the SPI bus as well as the frequency, and 1.6.5 is the first release that matches.

## Transcript webhook and ntfy

These two optional paths are the bridge from the deskbot back to the main Jarvis assistant.

**Session transcript (`summary.h`).** When a voice websocket closes, a low-priority task POSTs the session as JSON. Set `SUMMARY_URL_S` to an `https://` URL and `SUMMARY_KEY_S` to a bearer token in `secrets.h`. Leave either empty and nothing is sent. The key and URL are not logged. The body looks like:

```json
{
  "device": "deskbot",
  "session_seconds": 42,
  "started": "2026-12-16T18:00:00+09:00",
  "turns": [
    {"user": "What time is it?", "jarvis": "A quarter past six, Sir.", "t": 3}
  ]
}
```

`jarvis` is the assistant's spoken transcript (upstream called this field `mina`). `t` is seconds from the start of the session. Point `SUMMARY_URL_S` at whatever receives transcripts for the main Jarvis assistant.

**Work-status feed (`ntfy.h`).** Off by default (`ENABLE_NTFY` is `0` in `voice_buddy.ino`). Set it to `1` and put your topic in `NTFY_TOPIC_S`. If `ntfy_topic.h` exists (from `ntfy_topic.txt` via `python3 gen_topic.py`), that topic wins instead. The board then keeps a long-lived `https://ntfy.sh/<topic>/json` stream open and draws `thinking`, `typing`, `wait`, `done`, or `idle` on the status band. `firmware/voice_buddy/jarvis_status.sh` posts those messages:

```bash
./firmware/voice_buddy/jarvis_status.sh thinking "Checking the calendar, Sir."
```

The main Jarvis assistant can publish on that topic while it works, and the deskbot shows it.

## Layout

| Path | Contents |
| --- | --- |
| `firmware/voice_buddy` | Full firmware: face, Grok Voice, servos, optional webhook and ntfy |
| `firmware/face_loop` | HUD face only. Boots into `expr demo` |
| `firmware/servo_snippet` | PCA9685 helper and the `move_servo` tool definition |
| `firmware/ble_rssi_test` | Bluetooth RSSI test between two boards |
| `hardware/fritzing` | Wiring diagram and parts |
| `cad/` | Printable STLs and the assembly STEP. See [cad/README.md](cad/README.md) |

## Credits and license

Code, Fritzing files, and CAD are [Apache 2.0](LICENSE). Keep the [NOTICE](NOTICE) credit. Upstream is [summer-exe/deskbot](https://github.com/summer-exe/deskbot); the build series is [@summerr.exe](https://www.instagram.com/summerr.exe/), [@summer_exe](https://www.tiktok.com/@summer_exe), and [@summerrexe](https://www.youtube.com/@summerrexe). Third-party Fritzing parts keep their own licenses and credits, noted in each part file.
