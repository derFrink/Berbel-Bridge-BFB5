/**
 * Berbel remote "Model 751A" - pure protocol data and logic (no Arduino/NimBLE).
 *
 * Everything here was measured on a real 751A (F0:45:DA:A9:99:91), see
 * PROTOKOLL_751A.md in the project root. The LED fields for fan step, power
 * step, lights, Nachlauf and lift position were confirmed with the running
 * hood. The hood never sets the Umluft LED, so `recirc` stays false (see
 * column "Quelle" in PROTOKOLL_751A.md).
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>

namespace r751a {

// ----------------------------------------------------------------------------
// Identity
// ----------------------------------------------------------------------------
static const char DEVICE_NAME[] = "Hood BLE";
static const uint16_t APPEARANCE = 0x0180;  // Generic Remote Control

// PnP ID: vendor source USB (0x02), VID 0x119B (ruwido), PID 0x2129, version 0x0001
static const uint8_t PNP_ID[7] = {0x02, 0x9B, 0x11, 0x29, 0x21, 0x01, 0x00};

// HID 1.11, country 0, flags 0x02 (normally connectable)
static const uint8_t HID_INFO[4] = {0x11, 0x01, 0x00, 0x02};

// Battery Level report reference (report ID 4, input), as on the original
static const uint8_t BATTERY_REPORT_REF[2] = {0x04, 0x01};

// ----------------------------------------------------------------------------
// Report Map, byte for byte as read from the 751A (handle 0x1D)
// ----------------------------------------------------------------------------
static const uint8_t REPORT_MAP[] = {
  0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x02, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
  0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x75, 0x08,
  0x95, 0x06, 0x15, 0x00, 0x25, 0xFF, 0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x81, 0x00, 0x15, 0x01,
  0x25, 0x03, 0x75, 0x02, 0x05, 0x08, 0x09, 0x3C, 0xA1, 0x02, 0x05, 0x07, 0x19, 0x3A, 0x29, 0x41,
  0xA1, 0x02, 0x05, 0x08, 0x09, 0x41, 0x09, 0x3D, 0x09, 0x3F, 0x95, 0x08, 0x91, 0x00, 0xC0, 0x95,
  0x01, 0x05, 0x07, 0x09, 0x4B, 0xA1, 0x02, 0x09, 0x41, 0x09, 0x3D, 0x09, 0x3F, 0x91, 0x00, 0xC0,
  0x05, 0x07, 0x09, 0x4E, 0xA1, 0x02, 0x09, 0x41, 0x09, 0x3D, 0x09, 0x3F, 0x91, 0x00, 0xC0, 0x05,
  0x07, 0x09, 0x52, 0xA1, 0x02, 0x09, 0x41, 0x09, 0x3D, 0x09, 0x3F, 0x91, 0x00, 0xC0, 0x05, 0x07,
  0x09, 0x51, 0xA1, 0x02, 0x09, 0x41, 0x09, 0x3D, 0x09, 0x3F, 0x91, 0x00, 0xC0, 0xC0, 0xC0, 0x05,
  0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03, 0x75, 0x10, 0x95, 0x01,
  0x15, 0x00, 0x26, 0xFF, 0x03, 0x81, 0x00, 0xC0, 0x06, 0x00, 0xFF, 0x09, 0x00, 0xA1, 0x01, 0x85,
  0x0F, 0x15, 0x00, 0x25, 0xFF, 0x75, 0x08, 0x95, 0x14, 0x09, 0x00, 0x81, 0x02, 0x09, 0x00, 0x91,
  0x02, 0xC0,
};
static_assert(sizeof(REPORT_MAP) == 194, "Report Map must be the 194 bytes read from the 751A");

// ----------------------------------------------------------------------------
// Report IDs and sizes
// ----------------------------------------------------------------------------
static const uint8_t RID_KEYBOARD = 0x02;  // input 8 bytes (keys), output 3 bytes (LEDs)
static const uint8_t RID_CONSUMER = 0x03;  // input 2 bytes, never seen in use
static const uint8_t RID_VENDOR   = 0x0F;  // input/output 20 bytes, never seen in use

static const size_t KEY_REPORT_LEN    = 8;
static const size_t LED_REPORT_LEN    = 3;
static const size_t CONSUMER_REPORT_LEN = 2;
static const size_t VENDOR_REPORT_LEN = 20;

// Report reference descriptor type values
static const uint8_t REPORT_TYPE_INPUT  = 0x01;
static const uint8_t REPORT_TYPE_OUTPUT = 0x02;

// ----------------------------------------------------------------------------
// Key codes (HID keyboard usages, sent in byte 2 of the input report)
// ----------------------------------------------------------------------------
static const uint8_t KEY_POWER      = 0x66;  // Keyboard Power
static const uint8_t KEY_FAN_1      = 0x3A;  // F1
static const uint8_t KEY_FAN_2      = 0x3B;  // F2
static const uint8_t KEY_FAN_3      = 0x3C;  // F3
static const uint8_t KEY_FAN_P      = 0x3D;  // F4, Power-Stufe
static const uint8_t KEY_SYNC       = 0x3E;  // F5
static const uint8_t KEY_RECIRC     = 0x3F;  // F6, Umluft
static const uint8_t KEY_MULTI      = 0x40;  // F7
static const uint8_t KEY_NACHLAUF   = 0x41;  // F8
static const uint8_t KEY_LIGHT_UP   = 0x4B;  // Page Up, Licht oben (Effekt)
static const uint8_t KEY_LIGHT_DOWN = 0x4E;  // Page Down, Licht unten (Kochfeld)
static const uint8_t KEY_LIFT_UP    = 0x52;  // Up Arrow
static const uint8_t KEY_LIFT_DOWN  = 0x51;  // Down Arrow

// Input report for a pressed key: modifier, reserved, 6 key slots.
inline void buildKeyReport(uint8_t code, uint8_t out[KEY_REPORT_LEN]) {
  memset(out, 0, KEY_REPORT_LEN);
  out[2] = code;
}

// ----------------------------------------------------------------------------
// LED output report (report ID 2, 3 bytes = 12 fields of 2 bits, LSB first)
// ----------------------------------------------------------------------------
enum LedField : uint8_t {
  LED_F1 = 0, LED_F2, LED_F3, LED_F4, LED_F5, LED_F6, LED_F7, LED_F8,
  LED_PGUP, LED_PGDN, LED_UP, LED_DOWN,
  LED_COUNT
};

// Field values as declared in the Report Map (logical 1..3)
static const uint8_t LED_OFF   = 1;  // usage 0x41 Indicator Off
static const uint8_t LED_ON    = 2;  // usage 0x3D Indicator On
static const uint8_t LED_BLINK = 3;  // usage 0x3F Indicator Slow Blink

// Short names for the LED fields, in report order, as the keys they light.
static const char* const LED_NAMES[LED_COUNT] = {
  "Stufe1", "Stufe2", "Stufe3", "P", "Sync", "Umluft", "Multi", "Nachlauf",
  "LichtOben", "LichtUnten", "Hoch", "Runter",
};

inline uint8_t ledField(const uint8_t report[LED_REPORT_LEN], uint8_t field) {
  return (report[field / 4] >> ((field % 4) * 2)) & 0x03;
}

inline const char* ledValueName(uint8_t v) {
  switch (v) {
    case LED_OFF:   return "aus";
    case LED_ON:    return "an";
    case LED_BLINK: return "blinkt";
    default:        return "0";  // 0 is not a declared value
  }
}

// "Active" means lit or blinking.
inline bool ledActive(const uint8_t report[LED_REPORT_LEN], uint8_t field) {
  uint8_t v = ledField(report, field);
  return v == LED_ON || v == LED_BLINK;
}

// Hood state derived from the LED report.
// Seen with the running hood: the key of the active fan step, the light keys
// while the lights are on, Nachlauf while the afterrun runs and the lift key of
// the current position or travel direction. The Umluft LED stays off even
// while Umluft is active, so `recirc` is kept only in case another hood sets it.
struct DecodedLeds {
  uint8_t fanSpeed = 0;  // 0=off, 1-3=Stufe, 4=Power
  bool lightUp = false;
  bool lightDown = false;
  bool nachlauf = false;
  bool recirc = false;
  bool liftUp = false;
  bool liftDown = false;
};

inline DecodedLeds decodeLeds(const uint8_t report[LED_REPORT_LEN]) {
  DecodedLeds d;
  if (ledActive(report, LED_F4))      d.fanSpeed = 4;
  else if (ledActive(report, LED_F3)) d.fanSpeed = 3;
  else if (ledActive(report, LED_F2)) d.fanSpeed = 2;
  else if (ledActive(report, LED_F1)) d.fanSpeed = 1;
  d.lightUp   = ledActive(report, LED_PGUP);
  d.lightDown = ledActive(report, LED_PGDN);
  d.nachlauf  = ledActive(report, LED_F8);
  d.recirc    = ledActive(report, LED_F6);
  d.liftUp    = ledActive(report, LED_UP);
  d.liftDown  = ledActive(report, LED_DOWN);
  return d;
}

// Human-readable list of all lit/blinking LEDs, e.g. "Stufe2:an LichtOben:an".
// "alle aus" when nothing is lit.
inline void formatLeds(const uint8_t report[LED_REPORT_LEN], char* out, size_t outLen) {
  if (outLen == 0) return;
  size_t pos = 0;
  out[0] = '\0';
  for (uint8_t i = 0; i < LED_COUNT; i++) {
    uint8_t v = ledField(report, i);
    if (v == LED_OFF) continue;
    int n = snprintf(out + pos, outLen - pos, "%s%s:%s",
                     pos ? " " : "", LED_NAMES[i], ledValueName(v));
    if (n < 0 || (size_t)n >= outLen - pos) break;
    pos += n;
  }
  if (pos == 0) snprintf(out, outLen, "alle aus");
}

// ----------------------------------------------------------------------------
// Helpers shared with the berbel-remote firmware
// ----------------------------------------------------------------------------
inline const char* fanPresetName(uint8_t speed) {
  switch (speed) {
    case 1: return "Stufe 1";
    case 2: return "Stufe 2";
    case 3: return "Stufe 3";
    case 4: return "Power";
    default: return "Aus";
  }
}

inline uint8_t fanPresetToSpeed(const char* preset) {
  if (strcmp(preset, "Stufe 1") == 0) return 1;
  if (strcmp(preset, "Stufe 2") == 0) return 2;
  if (strcmp(preset, "Stufe 3") == 0) return 3;
  if (strcmp(preset, "Power") == 0)   return 4;
  return 0;
}

// Parse a debug/send payload: hex key code 01-FF, optionally ":<hold ms>".
// "3A" and "3A:2000" are valid. Outputs are only written on success.
inline bool parseDebugCommand(const char* s, uint16_t maxHoldMs,
                              uint8_t* code, uint16_t* holdMs) {
  char* end = nullptr;
  long parsedCode = strtol(s, &end, 16);
  if (end == s || parsedCode < 0x01 || parsedCode > 0xFF) return false;

  long parsedHold = -1;
  if (*end == ':') {
    const char* holdStart = end + 1;
    parsedHold = strtol(holdStart, &end, 10);
    if (end == holdStart || parsedHold < 1 || parsedHold > maxHoldMs) return false;
  }
  if (*end != '\0') return false;

  *code = (uint8_t)parsedCode;
  if (parsedHold >= 0) *holdMs = (uint16_t)parsedHold;
  return true;
}

// Extract a string value for `key` from a flat `"key":"value"` JSON object.
inline bool jsonGetValue(const char* json, const char* key, char* out, size_t outLen) {
  char search[32];
  snprintf(search, sizeof(search), "\"%s\":\"", key);
  const char* start = strstr(json, search);
  if (!start) return false;
  start += strlen(search);
  const char* end = strchr(start, '"');
  if (!end || (size_t)(end - start) >= outLen) return false;
  memcpy(out, start, end - start);
  out[end - start] = '\0';
  return true;
}

// Bytes as space-separated hex ("55 55 55"). Needs len * 3 bytes in `out`.
inline void formatHex(const uint8_t* data, size_t len, char* out, size_t outLen) {
  if (outLen == 0) return;
  size_t pos = 0;
  out[0] = '\0';
  for (size_t i = 0; i < len && pos + 3 < outLen; i++) {
    pos += snprintf(out + pos, outLen - pos, i == 0 ? "%02X" : " %02X", data[i]);
  }
  out[pos] = '\0';
}

// Parse "55 55 55" back into exactly `len` bytes. Returns false if malformed.
inline bool parseHex(const char* s, uint8_t* out, size_t len) {
  auto hexVal = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  uint8_t tmp[32];
  if (len > sizeof(tmp)) return false;
  const char* p = s;
  for (size_t i = 0; i < len; i++) {
    if (i > 0 && *p++ != ' ') return false;
    int hi = hexVal(p[0]);
    if (hi < 0) return false;
    int lo = hexVal(p[1]);
    if (lo < 0) return false;
    tmp[i] = (uint8_t)((hi << 4) | lo);
    p += 2;
  }
  if (*p != '\0') return false;
  memcpy(out, tmp, len);
  return true;
}

}  // namespace r751a
