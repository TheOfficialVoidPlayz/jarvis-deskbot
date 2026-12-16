# Jarvis Deskbot 🤖

A Jarvis-themed version of the open-source [deskbot](https://github.com/summer-exe/deskbot) project.

Tiny voice-controlled desk robot built on a Waveshare ESP32-S3-Touch-AMOLED-1.75 with animated eyes, dual microphones, speaker, and optional servo motion. Speaks with a Jarvis personality.

## Personality

The voice personality is in `firmware/voice_buddy/persona.txt`. It is set to sound like Tony Stark's Jarvis (calm, precise, dry British wit, addresses the user as "Sir").

## Hardware

- Main board: Waveshare ESP32-S3-Touch-AMOLED-1.75 (~$30)
- Onboard dual mics (ES7210) + speaker path (ES8311)
- Optional: 2x MG90S servos + PCA9685 driver
- 3D-printed body (see original deskbot CAD)

## Setup

1. Clone this repo
2. Copy `firmware/voice_buddy/secrets.example.h` to `secrets.h` and fill in Wi-Fi + xAI API key
3. Flash the `voice_buddy` firmware following the original deskbot instructions
4. The little guy will listen via the onboard mics and reply as Jarvis

Original project: https://github.com/summer-exe/deskbot
