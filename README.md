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
2. Copy `firmware/voice_buddy/secrets.example.h` to `firmware/voice_buddy/secrets.h` and fill in Wi-Fi and an [xAI API key](https://console.x.ai). `secrets.h` is git-ignored. Optional `WIFI_SSID_2_S` / `WIFI_PASS_2_S` add a phone hotspot; see [Portable Wi-Fi and Offline Mode](#portable-wi-fi-and-offline-mode).
3. Compile and flash `firmware/voice_buddy` with the command in [Setup and flash](#setup-and-flash).

On boot the serial log says `servo: SDA18/SCL16 idle - no PCA9685 wired, face and voice only` (or `no PCA9685 on SDA18/SCL16` if the pins answer quickly). Jarvis speaks as `leo`. The HUD follows listening, thinking, and talking. The voice session does not advertise a servo tool, and the persona tells him the motors are not fitted, so he will not offer to nod or wiggle.

`firmware/face_loop` is the same face with no Wi-Fi and no key, if you only want the eyes.

When the PCA9685 and the two MG90S arrive, wire the driver to SDA 18 / SCL 16 and the servos to channels 0 and 1, then reboot the same firmware. It probes that bus once, and only then adds `move_servo` and the servo paragraph to the voice session. Set `ENABLE_SERVOS` to `0` at the top of `firmware/voice_buddy/voice_buddy.ino` if you want that probe skipped entirely. The default is `1` (detect).

`REQUIRE_WAKE_WORD` in that same file defaults to `1`. From idle, Jarvis stays silent unless the utterance contains his name. Matching is case-insensitive and accepts common mishearings (`Jarvis`, `Jarvus`, `Jarvas`, `Jervis`, and a few close spellings such as `Jarvice`). After a successful wake, a tap, or a shake, a 40-second follow-up window opens: later sentences in that window do not need the name again. The window refreshes when a valid utterance is accepted, while Jarvis is speaking, and when he finishes speaking. After 40 seconds with no speech, the name (or tap/shake) is required again. Outside the window, anything without the name produces no reply audio and no transcript turn; the face returns to idle, and the serial log prints `wake: ignored (no wake word)`. The voice socket also stays up for 40 seconds of idle so it does not drop during that window. Serial `t`, `w`, and `m`, a servo or `ask_jarvis` tool follow-up, and a spoken ntfy `SAY:` reply still speak. Set `REQUIRE_WAKE_WORD` to `0` to answer every utterance.

The voice session advertises xAI's built-in `web_search` and `x_search` tools, plus the on-device `ask_jarvis` function and the local tools in [Voice commands](#voice-commands). Mic gain, the local noise gate, and server VAD are covered in [Microphone, gate, and VAD](#microphone-gate-and-vad). Public lookups, Govee lights, timers, HUD controls, and Deskbot radio stay on the device. YouTube Music, PC media keys, accounts, calendar, email, files, finance, Discord, GitHub, reminders, and lists go to the main Jarvis assistant. Setup for that bridge is in [Transcript webhook, ask_jarvis, and ntfy](#transcript-webhook-ask_jarvis-and-ntfy). Tool follow-ups still speak when `REQUIRE_WAKE_WORD` is `1`.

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

## Screen modes

Swipe left or right on the glass to cycle four Stark-HUD modes. A short title pill appears at the top of the disc.

| Mode | Voice name | What it shows |
| --- | --- | --- |
| Jarvis Face & HUD | `face` | Animated eyes, Arc-Reactor rings, drag eye-tracking. Default. |
| Stark Clock & System Dial | `clock` | NTP time in `America/Chicago` (`CST6CDT,M3.2.0,M11.1.0`) when online, otherwise an uptime clock. Radial seconds arc, date, Wi-Fi RSSI arc, wake-word / ntfy / session dots, uptime, and `OFFLINE` / `OFFLINE - RADIO OFF` when the radio is down. |
| Countdown / Pomodoro | `timer` | Glowing circular progress, `MM:SS`, and the timer label. |
| Arc Reactor visualizer | `visualizer` | Sound-reactive radial ring driven by live mic and playback band energy. |

On the Face HUD, a running timer also draws a mini `MM:SS` indicator. Double-tap on Face cycles the colour theme: `cyan` Classic Jarvis, `gold` Iron Man, `crimson` Mark-85 Alert, `emerald` Stealth, `ice` White-Blue.

## Touch

The glass is a CST9217 on the board I2C bus (SDA 15, SCL 14, address `0x5A`, reset GPIO 40, interrupt GPIO 11), read by SensorLib's `TouchDrvCST92xx` in `firmware/voice_buddy/touch.h`. If the controller does not answer, setup logs `touch: CST9217 not found` and continues with the face and the voice.

| Gesture | Action |
| --- | --- |
| Drag or hold | Eyes follow the finger and ignore the IMU gaze until you lift it. |
| Short tap (Face / Clock / Visualizer) | Brief happy face. Reconnects the voice session when the socket is closed, and stops playback when Jarvis is talking. A tap on the Now Playing pill pauses or resumes Deskbot radio. |
| Short tap (Timer) | Start or pause a 25:00 Pomodoro if no timer is set; otherwise pause or resume the live countdown. |
| Double-tap (Face) | Cycle the HUD colour theme. |
| Double-tap (Timer) | Reset the countdown. |
| Double-tap (Clock) | Toggle Manual Offline Mode (`OFFLINE - RADIO OFF` with `WiFi.mode(WIFI_OFF)` ↔ `ONLINE / AUTO-WIFI`). |
| Horizontal swipe left / right | Next / previous screen mode. |
| Long-press (about one second) | Mute or unmute the microphone, except on the Clock dial. While muted, uplink audio stops, the listening dot goes out, and the face stays unimpressed until the next long-press. |
| Long-press about 1.5 s (Clock) | Start the `Jarvis-Setup` captive portal. The dial shows `SETUP AP: Jarvis-Setup / 192.168.4.1`. Tap to cancel. |

## IMU gestures

The QMI8658 is read on the same I2C bus. Gestures are debounced in `firmware/voice_buddy/gestures.h`.

| Gesture | Action |
| --- | --- |
| Gentle shake | Brief `surprised` expression, wakes the panel from idle dim, and wakes or reconnects the voice session if it is idle. Desk vibration alone does not fire it. |
| Face-down for more than 1.2 s | Instant privacy mute and a dimmed panel. Picking the board back upright unmutes and restores brightness, unless a long-press mute is still held. |

## Idle dim

After `IDLE_DIM_SEC` (default 300) with no speech, touch, shake, or running timer, the AMOLED dims. Any touch, shake, incoming ntfy reply, or voice activity restores the previous brightness. Night mode, user brightness, face-down privacy, and idle dim all compose into one CO5300 brightness command (`0x51`).

## Voice commands

These local function tools sit in `session.update` next to `web_search`, `x_search`, `ask_jarvis`, and (when a PCA9685 answered) `move_servo`.

| Tool | Arguments | Effect |
| --- | --- | --- |
| `set_timer` | `seconds`, optional `label` | Starts the countdown. At `00:00` the ES8311 plays a short chime, the ring flashes, and Jarvis announces it. |
| `cancel_timer` | — | Clears the live timer. |
| `set_hud_theme` | `cyan`, `gold`, `crimson`, `emerald`, `ice` | Recolours the HUD. |
| `set_brightness` | `percent` 10–100 | Sets AMOLED brightness. |
| `set_night_mode` | `enabled` true/false | Dims the panel, switches to a low-glow clock / sleepy face, and lowers volume. |
| `set_volume` | `percent` 0–100 | Sets ES8311 speaker volume on the fly. |
| `set_mode` | `face`, `clock`, `timer`, `visualizer` | Switches the round display. "Show the clock" / "Arc Reactor mode". |
| `set_expression` | `happy`, `thinking`, `surprised`, `unimpressed`, `sleepy`, `idle` | Holds that HUD mood briefly, then returns to the state machine. |
| `set_offline_mode` | `enabled` true/false | True: brief spoken sign-off, close the voice socket, `WIFI_OFF`. False: radio back on and auto-join a known network. |
| `set_mic_sensitivity` | `low`, `medium`, `high`, or 1–100 | Sets mic gain, local noise gate, and live server-VAD threshold. Saved in NVS. "Lower / raise mic sensitivity" maps to low / high. |
| `govee_list_devices` | — | Lists cached Govee lights and plugs by name. |
| `govee_power` | `device`, `on` | Turns a named device, or `all`, on or off. Fuzzy match: `desk`, `bedroom`, `lights`, `strip`. |
| `govee_brightness` | `device`, `percent` 1–100 | Sets Govee brightness. |
| `govee_color` | `device`, `color` | Common names (`red`, `blue`, `cyan`, `gold`, `warm white`, `cool white`, `purple`, `green`, `orange`, `pink`, `white`) or `#RRGGBB`. Warm/cool white use `colorTemperatureK`. |
| `play_radio` | `station_or_url` | Plays Deskbot internet radio: `lofi`, `chill`, `synthwave`, `jazz`, `classical`, `news`, or a direct MP3 URL. |
| `stop_music` | — | Stops Deskbot radio. |

**ntfy** (the work-status feed). The stream starts when `NTFY_TOPIC_S` (or `ntfy_topic.h`) is non-empty. `ENABLE_NTFY` in `voice_buddy.ino` is no longer required for that. A message may include `"expr"`. `firmware/voice_buddy/jarvis_status.sh` posts a work state, an expression, or a spoken reply:

```bash
./firmware/voice_buddy/jarvis_status.sh thinking "Checking the calendar, Sir."
./firmware/voice_buddy/jarvis_status.sh happy "As you wish."
./firmware/voice_buddy/jarvis_status.sh demo
./firmware/voice_buddy/jarvis_status.sh auto
./firmware/voice_buddy/jarvis_status.sh say "Your next meeting is at 3, Sir."
```

`thinking`, `typing`, `wait`, `done`, and `idle` are work states: they still drive the status band, and while the voice socket is closed they also pick the face (`thinking`, `wait` → sleepy, `done` → a short happy). Any other name above is a held expression. Sending `{"expr":"auto"}` clears it. A `SAY:` message, or JSON with a `"say"` field, is spoken through the voice session and briefly pulses the HUD.

`firmware/face_loop` is the same face with no keys and no network. It boots into `expr demo`.

Preview frames of every expression, rendered by the firmware's own `hud.h`, are in [docs/hud_expressions.png](docs/hud_expressions.png) and [docs/hud_demo.gif](docs/hud_demo.gif). Regenerate them with:

```bash
g++ -O2 -std=c++17 -o /tmp/hud_preview tools/hud_preview.cpp -lm
/tmp/hud_preview /tmp/hud_out
```

## Microphone, gate, and VAD

The Waveshare board captures with the ES7210 (MIC1 speech, MIC3 playback reference) and plays through the ES8311. Defaults live in `firmware/voice_buddy/config.h`.

**Hardware.** MIC1/MIC2 PGA is `MIC_GAIN_DB` 37.5 dB (the ES7210 maximum; the BSP 24 dB setting left desk speech far too quiet). The ES7210 hardware high-pass is on. ADC digital volume is pinned at 0 dB so software gain and the limiter own the headroom. MIC3 stays at `REF_GAIN_DB` 24 dB for AEC.

**Software path.** Each 16 kHz block is high-passed at about `MIC_HPF_HZ` 90 Hz (single-pole DC blocker) on both the mic and the AEC reference, then AEC, then `MIC_GAIN` (medium = 8×, about +18 dB) with a soft clip near −4 dBFS. An adaptive noise floor falls quickly and rises slowly, and it freezes while the gate is open so speech does not inflate it. The local gate opens at `max(MIC_GATE_THRESHOLD, MIC_GATE_FLOOR_X × floor)`, uses hysteresis, and holds for `MIC_GATE_HANG_MS` 300 ms so word tails are not chopped. Closed-gate audio is attenuated before it reaches xAI Realtime and the Arc Reactor visualizer, so steady room hum stays quiet. While Jarvis is speaking, the residual-echo barge-in gate still requires post-AEC RMS above `BARGE_MIN` and `BARGE_REF` of the playback reference, so the speaker does not re-trigger the mic.

**Server VAD.** `session.update` sends `turn_detection.type = server_vad` with `threshold` 0.60, `prefix_padding_ms` 360 (so the start of "Jarvis" is kept), and `silence_duration_ms` 720 (so a natural pause does not end the sentence). Wake-word mode still sets `create_response` and `interrupt_response` false.

**On the fly.** Say "Jarvis, lower mic sensitivity" or "raise mic sensitivity", or call `set_mic_sensitivity` with `low`, `medium`, `high`, or a percent from 1 to 100. That updates digital gain, the local gate, and a live `session.update` of the VAD threshold, and writes the percent to NVS namespace `jmic`. Medium is the boot default until a saved value exists. Serial at 115200 prints the active gain, adaptive floor, gate, and VAD threshold at boot, on every status line, and every `MIC_LOG_MS` (10 s).

A normal speaking voice at about 1–3 ft should come through without shouting. In a loud room, lower the sensitivity; on a quiet desk, raise it.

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
2. Copy `firmware/voice_buddy/secrets.example.h` to `firmware/voice_buddy/secrets.h` and fill in Wi-Fi and an [xAI API key](https://console.x.ai). `secrets.h` is git-ignored. Never commit it. You can also generate it with `python3 gen_secrets.py` from `WIFI_SSID`, `WIFI_PASSWORD`, and `XAI_API_KEY` (optional `WIFI_SSID_2`, `WIFI_PASSWORD_2`, `SUMMARY_WEBHOOK_URL`, `SUMMARY_WEBHOOK_KEY`, `NTFY_TOPIC`, `GOVEE_API_KEY`). For live main-Jarvis commands, set `SUMMARY_URL_S` and `SUMMARY_KEY_S`. For spoken replies on the deskbot, also set `NTFY_TOPIC_S`. For on-device lights, set `GOVEE_API_KEY_S` or paste the key later in Jarvis-Setup. Existing `secrets.h` files that only define `WIFI_SSID_S` and `WIFI_PASS_S` still compile.
3. Compile and upload:

```bash
arduino-cli compile --upload -p <port> \
  --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,CDCOnBoot=cdc" \
  --libraries <path-to-waveshare>/examples/arduino/libraries firmware/voice_buddy
```

`firmware/face_loop` is the eyes-only demo and needs no keys.

A compile of `firmware/voice_buddy` with arduino-cli, esp32 core 3.3.10, GFX Library for Arduino 1.6.5, and SensorLib 0.3.1 succeeds on this tree: 1,432,963 bytes, 45% of the 3 MB app partition, with 67,052 bytes of static RAM. The same size holds for an old-style `secrets.h` without `GOVEE_API_KEY_S` and for a new-style file that defines it. The periodic serial status line ends with `int <freeInternal> (blk <largestInternalBlock>)` so internal DRAM headroom can be checked on the board. `firmware/face_loop` is 463,530 bytes, 14%. GFX 1.6.4 does not compile against the board manager's current 3.3.10: `spiFrequencyToClockDiv` now takes the SPI bus as well as the frequency, and 1.6.5 is the first release that matches.

## Portable Wi-Fi and Offline Mode

On boot, and again if the link drops, the deskbot scans nearby 2.4 GHz networks and joins the strongest known SSID. Known networks are home Wi-Fi (`WIFI_SSID_S`), the optional hotspot (`WIFI_SSID_2_S`), and up to two extra SSIDs saved in NVS. The boot join is bounded to about 12 seconds so the face and local modes stay alive.

**Phone hotspot without reflashing.** Hold the Clock dial for about 1.5 seconds. The panel shows `SETUP AP: Jarvis-Setup / 192.168.4.1`. Join the open `Jarvis-Setup` network on your phone; the captive page (or `http://192.168.4.1`) lists nearby SSIDs and lets you type a hotspot name and password. Save writes that network into NVS and connects immediately. The same page also saves a Govee API key, Jarvis bridge webhook URL, and webhook key into NVS. Those values override `secrets.h` when non-empty and survive later firmware flashes. Saved secrets are never shown back in the form; a filled field reads `Configured (leave blank to keep)`. Tap the dial to cancel.

**Auto-Offline.** If no known network is in range, the deskbot does not hang or spin WebSocket reconnects. The Clock dial shows `OFFLINE`, and Face mode flashes a short `OFFLINE` / `ONLINE` pill when the link changes. Local features keep running: Jarvis Face and HUD, touch eye-tracking, theme double-tap, swipeable Clock, Pomodoro / countdown and chime, mic-reactive Arc Reactor visualizer, IMU shake and face-down privacy, and local servo gestures. Every 60 seconds a background check looks for a known network again, so turning on a phone hotspot or walking back home brings NTP, ntfy, and xAI Realtime Voice back without a reboot.

**Manual Offline.** Double-tap the Clock dial to switch `OFFLINE - RADIO OFF` (`WiFi.mode(WIFI_OFF)`) for LiPo battery life, and double-tap again to restore auto Wi-Fi. Saying "Jarvis, go into offline mode" calls `set_offline_mode(true)`: Jarvis gives a short sign-off, closes the socket, and turns the radio off.

## Govee lights

Deskbot talks to Govee's official Open API at `https://openapi.api.govee.com`. In the Govee Home app, open Profile, then Settings, then Apply for API Key. Paste that key into `GOVEE_API_KEY_S` in `secrets.h`, or save it once from Jarvis-Setup as `govee_key`. A non-empty NVS value wins over `secrets.h`.

On boot, and again when Wi-Fi comes back, the firmware caches the device list (SKU, device id, name, capabilities) in RAM. Named commands then go straight to `/router/api/v1/device/control` with a `Govee-API-Key` header and a UUID `requestId`. If no key is configured, Jarvis tells you to grab the free key and paste it into Jarvis-Setup or `secrets.h`.

Alexa-style examples:

- "Jarvis, turn on the desk lights."
- "Jarvis, dim the bedroom strip to 30 percent."
- "Jarvis, make the lights gold."
- "Jarvis, set the lights to warm white."
- "Jarvis, turn everything off."

## Deskbot radio and YouTube Music

The ESP32-S3 has BLE only, so Deskbot cannot be a Classic Bluetooth speaker. Instead it plays public MP3 internet radio on the ES8311 while it is on home Wi-Fi or a phone hotspot. Say "Jarvis, play lofi", "play chill", "play synthwave", "play jazz", "play classical", "play news", or give a direct stream URL. "Stop the music" calls `stop_music`. A compact Now Playing pill appears on the AMOLED; tap it to pause or resume.

Radio ducks while Jarvis is listening or speaking, and while a touch or wake-word turn is in progress, so the voice session and the HUD stay live.

YouTube Music stays on Logen's Windows PC. "Play Daft Punk on YouTube Music", "pause music", "next track", and "volume up" go through `ask_jarvis`. The main Jarvis assistant handles the PC and can speak the result back over ntfy.

## Transcript webhook, ask_jarvis, and ntfy

These optional paths are the bridge from the deskbot back to the main Jarvis assistant.

**Live command (`ask_jarvis`).** When Sir asks for Gmail, Calendar, Drive, GitHub, finance, Discord, files, or Windows PC control, the voice model calls `ask_jarvis` with a `request` string. The deskbot immediately queues an HTTPS POST on a background task so the Realtime websocket keeps streaming audio. The POST goes to `SUMMARY_URL_S` with `Authorization: Bearer <SUMMARY_KEY_S>`, `Content-Type: application/json`, and the existing `WEBHOOK_ROOT_CA` in `certs.h`. The body is:

```json
{
  "type": "command",
  "device": "deskbot",
  "request": "check whether Miss Potts replied",
  "reply_topic": "your-ntfy-topic"
}
```

`reply_topic` is `NTFY_TOPIC_S` (or the `ntfy_topic.h` override). If the topic is blank, `reply_topic` is `""` and the spoken deskbot reply channel stays off; main Jarvis can still answer in Logen's app chat. The webhook URL and key come from NVS when Jarvis-Setup has saved them, otherwise from `SUMMARY_URL_S` and `SUMMARY_KEY_S`. If the URL is empty, the tool reports that the bridge is not configured. Otherwise it returns `{"status":"dispatched","note":"Main Jarvis is handling this now and will reply shortly."}` and Jarvis says a brief acknowledgement such as "On it, Sir." That follow-up still speaks when `REQUIRE_WAKE_WORD` is `1`.

**Spoken reply (`ntfy.h`).** Main Jarvis posts the answer to `https://ntfy.sh/<NTFY_TOPIC_S>`. Prefix the body with `SAY: ` (the prefix is stripped), or send JSON with `"say":"..."`. The deskbot reconnects the voice session if it has gone idle, injects a prompt telling Jarvis to speak that result concisely to Sir, and bypasses the wake-word gate for that reply. The HUD pulses happy for a moment. Leave `NTFY_TOPIC_S` empty if you do not want this channel.

**Session transcript (`summary.h`).** When a voice websocket closes, a low-priority task POSTs the session as JSON. Set `SUMMARY_URL_S` to an `https://` URL and `SUMMARY_KEY_S` to a bearer token in `secrets.h`. Leave `SUMMARY_URL_S` empty and neither the transcript nor `ask_jarvis` is sent. The key and URL are not logged. The transcript body looks like:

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

**Work-status feed (`ntfy.h`).** Put your topic in `NTFY_TOPIC_S`, or generate `ntfy_topic.h` from `ntfy_topic.txt` with `python3 gen_topic.py` (that file wins when present). The board then keeps a long-lived `https://ntfy.sh/<topic>/json` stream open and draws `thinking`, `typing`, `wait`, `done`, or `idle` on the status band. `firmware/voice_buddy/jarvis_status.sh` posts those messages:

```bash
./firmware/voice_buddy/jarvis_status.sh thinking "Checking the calendar, Sir."
curl -d 'SAY: Your next meeting is at 3, Sir.' "https://ntfy.sh/$NTFY_TOPIC"
```

The main Jarvis assistant can publish on that topic while it works, and the deskbot shows or speaks it. `secrets.example.h` leaves `SUMMARY_URL_S`, `SUMMARY_KEY_S`, and `NTFY_TOPIC_S` empty until you fill them in.

## Layout

| Path | Contents |
| --- | --- |
| `firmware/voice_buddy` | Full firmware: face, modes, Grok Voice, Govee, Deskbot radio, servos, Wi-Fi failover / offline, optional webhook and ntfy |
| `firmware/face_loop` | HUD face only. Boots into `expr demo` |
| `firmware/servo_snippet` | PCA9685 helper and the `move_servo` tool definition |
| `firmware/ble_rssi_test` | Bluetooth RSSI test between two boards |
| `hardware/fritzing` | Wiring diagram and parts |
| `cad/` | Printable STLs and the assembly STEP. See [cad/README.md](cad/README.md) |

## Credits and license

Code, Fritzing files, and CAD are [Apache 2.0](LICENSE). Keep the [NOTICE](NOTICE) credit. Upstream is [summer-exe/deskbot](https://github.com/summer-exe/deskbot); the build series is [@summerr.exe](https://www.instagram.com/summerr.exe/), [@summer_exe](https://www.tiktok.com/@summer_exe), and [@summerrexe](https://www.youtube.com/@summerrexe). Third-party Fritzing parts keep their own licenses and credits, noted in each part file.
