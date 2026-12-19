#pragma once
// Copy this file to secrets.h (git-ignored) and fill in your own values. Never commit secrets.h.
// Or generate it from environment variables with: python3 gen_secrets.py
#define WIFI_SSID_S   "your-wifi-name"
#define WIFI_PASS_S   "your-wifi-password"
// Optional second network, typically a phone hotspot. Leave undefined or empty
// if you only have home Wi-Fi. Existing secrets.h files without these macros still compile.
// You can also save a hotspot later from the Jarvis-Setup captive portal (no reflash).
// #define WIFI_SSID_2_S "your-phone-hotspot"
// #define WIFI_PASS_2_S "your-hotspot-password"
#define XAI_KEY_S     "your-xai-api-key"     // https://console.x.ai
// Optional: HTTPS webhook for the main Jarvis assistant.
// Used for (1) the session transcript POST when a voice socket closes, and
// (2) live ask_jarvis commands while a conversation is in progress.
// Leave SUMMARY_URL_S empty to disable both. ask_jarvis then reports that it is not configured.
#define SUMMARY_URL_S ""
#define SUMMARY_KEY_S ""
// Optional: ntfy.sh topic. When this is non-empty (or ntfy_topic.h is present), the board
// keeps a long-lived https://ntfy.sh/<topic>/json stream open. Work-status JSON still drives
// the HUD band. A message prefixed with "SAY: " is spoken aloud through the voice session.
// Leave empty if main Jarvis should reply only in Logen's app chat.
#define NTFY_TOPIC_S ""
// Optional: Govee Open API key from the Govee Home app (Profile -> Settings -> Apply for API Key).
// Leave empty to skip on-device light control. You can also paste the key later in Jarvis-Setup;
// a non-empty NVS govee_key overrides this value and survives firmware flashes.
#define GOVEE_API_KEY_S ""
