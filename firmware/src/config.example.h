#pragma once

// Template for src/config.h. The first `pio run` copies it to config.h if that
// file does not exist yet; enter your WiFi/MQTT settings there, not here.

// ----------------------------------------------------------------------------
// WiFi
// ----------------------------------------------------------------------------
// Leave empty: the ESP32 opens the setup hotspot "Berbel-Setup" and WiFi,
// MQTT etc. are set in the web UI (http://192.168.4.1). Values here are only
// the defaults; settings saved in the web UI take precedence.
#define WIFI_SSID ""
#define WIFI_PASS ""

// ----------------------------------------------------------------------------
// MQTT (Mosquitto add-on in Home Assistant OS)
// ----------------------------------------------------------------------------
#define MQTT_HOST "192.168.1.x"   // IP of the Home Assistant host
#define MQTT_PORT 1883
#define MQTT_USER "mqtt-user"
#define MQTT_PASS "mqtt-passwort"

// ----------------------------------------------------------------------------
// BLE address
// ----------------------------------------------------------------------------
// The 751A uses a public Texas Instruments address (F0:45:DA:...). Newer berbel
// hoods only accept TI OUIs; whether the 2018 hood checks it is unknown, so the
// ESP32 uses the same OUI. The lower three bytes are taken from the chip's own
// MAC so they are unique. To pick them yourself, uncomment and set them here.
// Do NOT use A9:99:91 - that is the original remote, and two devices with the
// same address confuse the hood.
// #define BLE_MAC_SUFFIX 0x12, 0x34, 0x56
#define BLE_MAC_OUI 0xF0, 0x45, 0xDA

// ----------------------------------------------------------------------------
// Pairing
// ----------------------------------------------------------------------------
// How long the pairing mode lasts (the original remote: about 2 minutes).
#define PAIRING_MODE_MS 120000

// Hold the BOOT button (GPIO 0) this long to start the pairing mode.
#define PAIRING_BUTTON_PIN 0
#define PAIRING_BUTTON_HOLD_MS 3000

// The hood connects with a 500 ms supervision timeout, too short for a radio
// shared with WiFi. WiFi (and MQTT) therefore pause during the pairing mode and
// come back 20 s after it ends.
#define PAIRING_WIFI_OFF true

// The TI remote protects the HID characteristics with encryption, which makes
// the hood pair before it reads them. Set to false only if the hood never
// pairs and the log shows "insufficient authentication" errors.
#define HID_REQUIRE_ENCRYPTION true

// ----------------------------------------------------------------------------
// Buttons
// ----------------------------------------------------------------------------
// How long a key is held down (ms). The debug topic can override it per press.
#define BTN_HOLD_MS 100

// ----------------------------------------------------------------------------
// Misc
// ----------------------------------------------------------------------------
// Status LED, GPIO 2 on most ESP32-WROOM-32 dev boards.
// #define LED_PIN 2

// Mirror the firmware log to MQTT topic berbel/751a/log at boot. Can also be
// switched at runtime with the "Remote Log" switch in Home Assistant.
#define REMOTE_LOG_DEFAULT false

// Ask the hood for a longer supervision timeout after connecting (10 ms units,
// 0 = don't ask). Helps when WiFi and BLE share the ESP32 radio.
// #define BLE_SUPERVISION_TIMEOUT 600
