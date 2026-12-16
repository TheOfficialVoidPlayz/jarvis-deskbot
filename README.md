# Jarvis Deskbot

A Jarvis-themed build of [deskbot](https://github.com/summer-exe/deskbot) (Apache 2.0, Copyright 2026 summer-exe). The firmware is the upstream `voice_buddy` sketch: animated eyes, xAI Grok realtime voice, and optional servo motion, with the spoken assistant set to Jarvis.

Jarvis is calm, precise, and a little dry. He addresses you as "Sir" and keeps replies short enough to say out loud. The personality text is `firmware/voice_buddy/persona.txt`. `persona.h` is generated from that file and is what the voice session actually sends.

```bash
python3 firmware/voice_buddy/gen_persona.py
```

Upstream ships no generator; `gen_persona.py` reproduces the same one-literal-per-line header. The spoken voice id is `eve`, set by `XAI_VOICE` in `firmware/voice_buddy/voice.h`. That is the only voice upstream names. Grok's other built-in ids (`ara`, `rex`, `sal`, `leo`, and newer ones listed in the [xAI voice docs](https://docs.grok.com/developers/model-capabilities/audio/voice)) are selected by changing that macro. `leo` is the closer British match if you want to experiment; this tree leaves upstream's `eve` in place.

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

A compile of `firmware/voice_buddy` with arduino-cli 1.5.1, esp32 core 3.3.10, and the Waveshare `GFX_Library_for_Arduino` 1.6.4 plus `SensorLib` 0.3.1 libraries succeeds on this tree: about 1.28 MB, 40% of the 3 MB app partition. The same sketch also compiles with `ENABLE_NTFY=1` (about 1.28 MB).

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

**Work-status feed (`ntfy.h`).** Off by default (`ENABLE_NTFY` is `0` in `voice_buddy.ino`). Set it to `1` and put your topic in `NTFY_TOPIC_S`. If `ntfy_topic.h` exists (from `ntfy_topic.txt` via `python3 gen_topic.py`), that topic wins instead. The board then keeps a long-lived `https://ntfy.sh/<topic>/json` stream open and draws `thinking`, `typing`, `wait`, `done`, or `idle` on the status band. `firmware/voice_buddy/mina_status.sh` posts those messages:

```bash
./firmware/voice_buddy/mina_status.sh thinking "Checking the calendar, Sir."
```

The main Jarvis assistant can publish on that topic while it works, and the deskbot shows it. The script still has its upstream filename.

## Layout

| Path | Contents |
| --- | --- |
| `firmware/voice_buddy` | Full firmware: face, Grok Voice, servos, optional webhook and ntfy |
| `firmware/face_loop` | Eye animation only |
| `firmware/servo_snippet` | PCA9685 helper and the `move_servo` tool definition |
| `firmware/ble_rssi_test` | Bluetooth RSSI test between two boards |
| `hardware/fritzing` | Wiring diagram and parts |
| `cad/` | Printable STLs and the assembly STEP. See [cad/README.md](cad/README.md) |

## Credits and license

Code, Fritzing files, and CAD are [Apache 2.0](LICENSE). Keep the [NOTICE](NOTICE) credit. Upstream is [summer-exe/deskbot](https://github.com/summer-exe/deskbot); the build series is [@summerr.exe](https://www.instagram.com/summerr.exe/), [@summer_exe](https://www.tiktok.com/@summer_exe), and [@summerrexe](https://www.youtube.com/@summerrexe). Third-party Fritzing parts keep their own licenses and credits, noted in each part file.
