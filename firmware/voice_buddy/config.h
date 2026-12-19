#pragma once
// Mic, gate, and server-VAD defaults for the Waveshare ES7210 path.
// Sensitivity presets scale MIC_GAIN / MIC_GATE_THRESHOLD / VAD_THRESHOLD at runtime
// and persist as 1..100 in NVS. Rebuild is not required to change rooms.

// Optional Govee Open API key. Existing secrets.h files without this macro still compile.
// A non-empty NVS govee_key saved from Jarvis-Setup overrides this value.
#if defined(__has_include)
#  if __has_include("secrets.h")
#    include "secrets.h"
#  endif
#endif
#ifndef GOVEE_API_KEY_S
#define GOVEE_API_KEY_S ""
#endif
#ifndef SUMMARY_URL_S
#define SUMMARY_URL_S ""
#endif
#ifndef SUMMARY_KEY_S
#define SUMMARY_KEY_S ""
#endif
#ifndef NTFY_TOPIC_S
#define NTFY_TOPIC_S ""
#endif

// ES7210 analog PGA. Hardware max is 37.5 dB (BSP 24 dB was far too quiet).
#ifndef MIC_GAIN_DB
#define MIC_GAIN_DB          37.5f
#endif
#ifndef REF_GAIN_DB
#define REF_GAIN_DB          24.0f
#endif
// ES7210 ADC digital volume. 0xBF = 0 dB; leave headroom for the software limiter.
#ifndef MIC_ADC_DB
#define MIC_ADC_DB           0.0f
#endif

// Software gain after AEC at medium sensitivity (~+18 dB). Limiter holds peaks near -4 dBFS.
#ifndef MIC_GAIN
#define MIC_GAIN             8.0f
#endif
#ifndef UPLINK_GAIN
#define UPLINK_GAIN          MIC_GAIN
#endif

// Single-pole DC blocker / high-pass on the ES7210 mic (and matching AEC reference).
#ifndef MIC_HPF_HZ
#define MIC_HPF_HZ           90
#endif
// R ~= 1 - 2*pi*fc/fs at 16 kHz. 90 Hz -> ~0.965.
#ifndef MIC_HPF_R
#define MIC_HPF_R            0.965f
#endif

// Local noise gate on post-AEC, pre-gain RMS. Adaptive floor can raise this.
#ifndef MIC_GATE_THRESHOLD
#define MIC_GATE_THRESHOLD   150
#endif
#ifndef MIC_GATE_FLOOR_X
#define MIC_GATE_FLOOR_X     3.4f
#endif
#ifndef MIC_GATE_HYST
#define MIC_GATE_HYST        0.68f    // close when RMS falls below open * hyst
#endif
#ifndef MIC_GATE_OPEN_CH
#define MIC_GATE_OPEN_CH     2        // ~32 ms of 16 ms chunks
#endif
#ifndef MIC_GATE_HANG_MS
#define MIC_GATE_HANG_MS     300      // keep word tails; 250-350 ms
#endif
#ifndef MIC_GATE_ATTEN
#define MIC_GATE_ATTEN       0.05f    // ~-26 dB when closed so room hum stays quiet
#endif
#ifndef MIC_GATE_ATTACK
#define MIC_GATE_ATTACK      0.55f    // envelope toward 1 when opening
#endif
#ifndef MIC_GATE_RELEASE
#define MIC_GATE_RELEASE     0.18f    // envelope toward closed attenuation
#endif

// Speaker barge-in: post-AEC RMS must beat residual echo while Jarvis is talking.
#ifndef BARGE_MIN
#define BARGE_MIN            400
#endif
#ifndef BARGE_REF
#define BARGE_REF            0.08f
#endif

#ifndef WAKE_MIN_RMS
#define WAKE_MIN_RMS         280
#endif
#ifndef WAKE_FLOOR_X
#define WAKE_FLOOR_X         7.5f
#endif
#ifndef WAKE_SUSTAIN_MS
#define WAKE_SUSTAIN_MS      280
#endif

// xAI Realtime server_vad. Official docs list type + idle_timeout_ms; SDKs also
// send threshold / prefix / silence, and a live session.update uses the same fields.
#ifndef VAD_THRESHOLD
#define VAD_THRESHOLD        0.60f    // 0.55-0.65 once DC is removed and gain is clean
#endif
#ifndef VAD_PREFIX_MS
#define VAD_PREFIX_MS        360      // keep the start of "Jarvis"
#endif
#ifndef VAD_SILENCE_MS
#define VAD_SILENCE_MS       720      // natural pauses should not cut the sentence
#endif

#ifndef MIC_SENS_DEFAULT
#define MIC_SENS_DEFAULT     50       // medium
#endif
#ifndef MIC_SENS_LOW
#define MIC_SENS_LOW         25
#endif
#ifndef MIC_SENS_MED
#define MIC_SENS_MED         50
#endif
#ifndef MIC_SENS_HIGH
#define MIC_SENS_HIGH        80
#endif

#ifndef MIC_LOG_MS
#define MIC_LOG_MS           10000    // periodic serial line while debugging
#endif
