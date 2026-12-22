/**
 * ============================================================================
 * Berbel remote "Model 751A" - Emulator + Home Assistant Bridge (ESP32, NimBLE)
 * ============================================================================
 *
 * Emulates the BLE remote of a Berbel Skyline Edge hood from 2018 (Model 751A,
 * ruwido platform, TI BLE chip) and bridges it to Home Assistant over MQTT with
 * auto-discovery.
 *
 * Based on berbel-remote by Thorben Fohlmeister (MIT, see ../LICENSE):
 * WiFi/MQTT/OTA, TI MAC spoofing, security setup, HA discovery, command queue,
 * remote logging and the debug/send topic come from there. Advertising, GATT
 * table and status decoding are new, because the 751A is a plain BLE HID
 * keyboard without the f004 berbel service. Protocol: ../../PROTOKOLL_751A.md
 *
 * BLE protocol (measured on a real 751A):
 * - The hood is the BLE central, the remote advertises and gets connected.
 * - Advertising: name "Hood BLE", 16-bit UUIDs 0x1812 + 0x180F, appearance 0x0180.
 * - Key press:   input report ID 2, 8 bytes "00 00 <code> 00 00 00 00 00",
 *   release:     8 zero bytes.
 * - Hood status: output report ID 2 (3 bytes) written by the hood, 12 LED
 *   fields of 2 bits (1=off, 2=on, 3=blink), one per key.
 *
 * The GATT table is registered through the NimBLE host API rather than
 * NimBLEServer so that the attribute handles match the original remote one to
 * one (including the "included service" in the HID service, which NimBLEServer
 * cannot create). A hood that cached handles at pairing time finds everything
 * where it expects it.
 *
 * The hood state comes from the LED report; which fields are confirmed and
 * which are assumptions is listed in PROTOKOLL_751A.md. Every output report is published raw to berbel/751a/status/raw so it can be
 * checked against the hood.
 * ============================================================================
 */

#include <NimBLEDevice.h>
#include "nimble/nimble/host/services/gap/include/services/gap/ble_svc_gap.h"
#include "nimble/nimble/host/services/gatt/include/services/gatt/ble_svc_gatt.h"
#include <esp_mac.h>
#include <esp_coexist.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoOTA.h>
#include <esp_wifi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <DNSServer.h>
#include <Update.h>

// Created from config.example.h by scripts/create_config.py on the first build.
#include "config.h"

#include "protocol_751a.h"
#include "remote_link.h"
#include "web_ui.h"

using namespace r751a;

// ============================================================================
// Config defaults (for a config.h that leaves something out)
// ============================================================================
#ifndef BLE_MAC_OUI
#define BLE_MAC_OUI 0xF0, 0x45, 0xDA
#endif
#ifndef PAIRING_MODE_MS
#define PAIRING_MODE_MS 120000
#endif
#ifndef PAIRING_BUTTON_PIN
#define PAIRING_BUTTON_PIN 0
#endif
#ifndef PAIRING_BUTTON_HOLD_MS
#define PAIRING_BUTTON_HOLD_MS 3000
#endif
#ifndef HID_REQUIRE_ENCRYPTION
#define HID_REQUIRE_ENCRYPTION true
#endif
#ifndef PAIRING_WIFI_OFF
#define PAIRING_WIFI_OFF true
#endif
// After pairing, WiFi comes back only after the hood has had time to read
// the GATT table and subscribe.
#ifndef WIFI_RESUME_DELAY_MS
#define WIFI_RESUME_DELAY_MS 20000
#endif
#ifndef BTN_HOLD_MS
#define BTN_HOLD_MS 100
#endif
#define BTN_HOLD_MAX_MS 5000
#ifndef LED_PIN
#define LED_PIN 2
#endif
#ifndef REMOTE_LOG_DEFAULT
#define REMOTE_LOG_DEFAULT false
#endif
#ifndef BLE_SUPERVISION_TIMEOUT
#define BLE_SUPERVISION_TIMEOUT 600
#endif
// The hood drops the connection after about 100 s without activity (measured:
// drop 100 s after the last LED report, always 0x22). A zero key report every
// BLE_KEEPALIVE_MS keeps it busy. 0 = off.
#ifndef BLE_KEEPALIVE_MS
#define BLE_KEEPALIVE_MS 40000
#endif
// Periodic re-publishing of availability and state, only needed with a broker
// that echoes old messages back (ioBroker's MQTT adapter did). Every WiFi
// transmission competes with the BLE link for the shared radio, so a regular
// broker (Mosquitto) gets none of it.
#ifndef MQTT_ECHO_WORKAROUND
#define MQTT_ECHO_WORKAROUND false
#endif
static_assert(BLE_SUPERVISION_TIMEOUT == 0 ||
              (BLE_SUPERVISION_TIMEOUT >= 10 && BLE_SUPERVISION_TIMEOUT <= 3200),
              "BLE_SUPERVISION_TIMEOUT is in 10 ms units, the spec allows 10 to 3200");

#define HOSTNAME "berbel-751a"

#ifndef FW_VERSION
#define FW_VERSION "2026.12.22.2"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif
#define AP_NAME "Berbel-Setup"
#define AP_START_DELAY_MS 60000   // station not connected this long after boot -> setup hotspot
#define FACTORY_RESET_HOLD_MS 10000

#define LED_BLINK_MS          500  // disconnected
#define LED_BLINK_PAIRING_MS  100  // pairing mode

// ============================================================================
// MQTT Topics
// ============================================================================
#define MQTT_BASE             "berbel/751a"
#define MQTT_AVAIL            MQTT_BASE "/available"
#define MQTT_STATE            MQTT_BASE "/state"
#define MQTT_STATUS_RAW       MQTT_BASE "/status/raw"   // every LED output report, not retained
#define MQTT_RX               MQTT_BASE "/rx"           // every other write from the hood
#define MQTT_CMD_LIGHT_UP     MQTT_BASE "/light_up/set"
#define MQTT_CMD_LIGHT_DOWN   MQTT_BASE "/light_down/set"
#define MQTT_CMD_FAN_PRESET   MQTT_BASE "/fan/preset/set"
#define MQTT_CMD_NACHLAUF     MQTT_BASE "/nachlauf/set"
#define MQTT_CMD_POWER        MQTT_BASE "/power/set"
#define MQTT_CMD_LIFT_UP      MQTT_BASE "/lift_up/set"
#define MQTT_CMD_LIFT_DOWN    MQTT_BASE "/lift_down/set"
#define MQTT_CMD_MULTI        MQTT_BASE "/multi/set"
#define MQTT_CMD_SYNC         MQTT_BASE "/sync/set"
#define MQTT_CMD_RECIRC       MQTT_BASE "/recirc/set"
#define MQTT_CMD_PAIRING      MQTT_BASE "/pairing/set"
#define MQTT_CMD_UNPAIR       MQTT_BASE "/unpair/set"
#define MQTT_CMD_DEBUG        MQTT_BASE "/debug/send"
#define MQTT_LOG              MQTT_BASE "/log"
#define MQTT_LOG_STATE        MQTT_BASE "/log/state"
#define MQTT_CMD_LOG          MQTT_BASE "/log/set"
// Original remote (remote_link.cpp)
#define MQTT_REMOTE_STATE     MQTT_BASE "/remote/state"     // connected + battery, retained
#define MQTT_REMOTE_KEY       MQTT_BASE "/remote/key"       // every key press, not retained
#define MQTT_CMD_REMOTE_PAIR  MQTT_BASE "/remote/pairing/set"

// ============================================================================
// Hood State
// ============================================================================
struct HoodState {
  uint8_t leds[LED_REPORT_LEN] = {0x55, 0x55, 0x55};  // all off
  DecodedLeds decoded;
  bool bleConnected = false;
};

// ============================================================================
// Globals
// ============================================================================
// BLE
volatile bool deviceConnected = false;
bool oldDeviceConnected = false;
volatile uint16_t hoodConnHandle = BLE_HS_CONN_HANDLE_NONE;
volatile bool keySubscribed = false;

volatile bool pairingMode = false;
unsigned long pairingUntil = 0;
bool advertisingPairing = false;  // which payload the running advertising carries
volatile unsigned long lastAdvCheck = 0;  // 0 = check now (set from the host task)

// The hood starts every connection with a 500 ms supervision timeout, which a
// radio shared with WiFi does not survive. So the longer timeout is requested
// at once (retried in case the hood ignores an early request) and WiFi pauses
// until the hood has applied it - see "connection guard" in loop().
#define CONN_PARAM_DELAY_MS 300
#define CONN_PARAM_MAX_TRIES 6
#define CONN_GUARD_MAX_MS 15000   // WiFi comes back after this at the latest
#define CONN_GUARD_SETTLE_MS 2000 // ... or this long after the timeout was raised
volatile bool connGuardNew = false;  // set by the CONNECT event

// After 30 s without encrypted data from the hood the ESP32 controller sends an
// LE Ping, which the hood never answers: the link then dies 40 s later with
// HCI 0x22. The longest allowed authenticated payload timeout (655 s) keeps the
// controller quiet for a lot longer.
volatile bool raisePayloadTimeout = false;
volatile unsigned long connectedAt = 0;
volatile uint8_t connParamTries = 0;
volatile unsigned long linkUpAt = 0;  // for the connection duration in the log

// Disconnect statistics for the web page, so a long unattended run can be
// judged afterwards: how often, why, how long the link had lasted, and how long
// the hood had been silent (no LED report) before it dropped.
volatile uint16_t dropCount = 0;
volatile int dropReason = 0;
volatile unsigned long dropAt = 0;
volatile unsigned long dropLinkMs = 0;
volatile unsigned long dropSilenceMs = 0;
volatile unsigned long lastLedAt = 0;
volatile unsigned long lastTxAt = 0;  // last key report / keep-alive to the hood
// Link quality, sampled while connected: the link is gone by the time the
// DISCONNECT event arrives, so the record takes the last samples from here.
// 0 = no sample yet.
#define LINK_SAMPLE_MS 5000
#define RSSI_HIST 12  // minimum over the last minute
volatile int8_t bleRssiLast = 0;
volatile int8_t bleRssiMin = 0;
volatile int8_t wifiRssiLast = 0;
// The last DROP_RING disconnects, for reading the result of an unattended run
// without polling the ESP32 (WiFi traffic itself can disturb the BLE link).
#define DROP_RING 12
struct DropRec {
  uint32_t at; uint8_t code; uint32_t linkS; uint32_t silenceS;
  int8_t bleRssi; int8_t bleRssiMin; int8_t wifiRssi;
  uint32_t txS;                  // seconds since our last key report / keep-alive
  uint8_t leds[LED_REPORT_LEN];  // last LED report from the hood
};
static DropRec dropRing[DROP_RING];
// How long the hood took to come back after each disconnect, and through which
// advertising (to judge advertising mode 4).
#define RECONN_RING 12
struct ReconnRec { uint32_t at; uint32_t gapMs; uint8_t mode; bool burst; };
static ReconnRec reconnRing[RECONN_RING];
static volatile uint16_t reconnCount = 0;
uint32_t keepAliveCount = 0;
// Keep-alive method, switchable from the web page for experiments:
//   0 off | 1 zero key report as notification | 2 connection parameter request
// (An indication as keep-alive was tried: the hood never confirms it, and the
// unanswered ATT transaction makes the host close the link after 30 s.)
volatile uint8_t keepAliveMode = 1;

// WiFi/MQTT
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
HoodState hood;
unsigned long lastMqttReconnect = 0;
// MQTT can be switched off from the web page to test the ESP32 on its own;
// the choice is kept in NVS across reboots.
bool mqttEnabled = true;
Preferences prefs;
WebServer web(80);
bool wifiStarted = false;       // false while paused for pairing
unsigned long wifiResumeAt = 0;  // 0 = no resume pending
bool otaReady = false;
bool hoodStateValid = false;  // true after the first LED report (or restored state)

// Command queue (prevents presses from overlapping when scenes send several)
struct CmdEntry {
  uint8_t code;
  char name[16];
  uint16_t holdMs;
  unsigned long queuedAt;
};
// A press that could not be sent in time is dropped rather than fired later.
// Lift keys move the hood, so they only get a short window. Everything else is
// held back through a link drop: the hood needs ~45 s to reconnect.
#define CMD_MAX_AGE_MS 10000       // lift keys
#define CMD_MAX_AGE_HELD_MS 90000  // all other keys while the hood is away
#define MQTT_STALE_CMD_MS 3000  // commands this soon after an MQTT connect are stale
#define MQTT_DUPLICATE_MS 15000 // same topic + payload again within this = copy
#define CMD_QUEUE_SIZE 16
#define CMD_DELAY_MS 300  // minimum ms between key presses
CmdEntry cmdQueue[CMD_QUEUE_SIZE];
int cmdQueueHead = 0;
int cmdQueueTail = 0;
unsigned long lastCmdSent = 0;

// Target states for fan, lights and Nachlauf (see "Target states" below).
enum GoalId : uint8_t { GOAL_FAN, GOAL_LIGHT_UP, GOAL_LIGHT_DOWN, GOAL_NACHLAUF, GOAL_COUNT };
struct Goal {
  bool active;
  uint8_t want;             // fan: 0-4, the others 0/1
  uint8_t tries;
  uint8_t before;           // state when the last press went out
  bool nachlaufAtStart;     // fan "Aus": Nachlauf was already running before
  unsigned long setAt;
  unsigned long pressedAt;  // 0 = no press waiting for an answer
  uint32_t reportsAtPress;
};
Goal goals[GOAL_COUNT];
uint32_t ledReportCount = 0;    // real LED reports from the hood (not the lamp test)
uint32_t reportsAtConnect = 0;
char lastCmdResult[72] = "";

// ============================================================================
// Logging (from berbel-remote): serial, plus MQTT when remote logging is on.
// Lines from the NimBLE host task are queued, PubSubClient is only touched
// from loop().
// ============================================================================
#define LOG_LINE_MAX 240
#define LOG_QUEUE_SIZE 24

volatile bool remoteLogEnabled = REMOTE_LOG_DEFAULT;
bool logStateRestored = false;
unsigned long mqttConnectedAt = 0;

static char logLines[LOG_QUEUE_SIZE][LOG_LINE_MAX];
static volatile uint8_t logHead = 0;
static volatile uint8_t logTail = 0;
static volatile uint16_t logDropped = 0;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;

// Ring of the last log lines for the web page; webLogSeq counts every line
// ever written, so the page can ask for "everything after N".
#define WEB_LOG_LINES 60
#define WEB_LOG_LEN 160
static char webLogLines[WEB_LOG_LINES][WEB_LOG_LEN];
static volatile uint32_t webLogSeq = 0;

class LogStream : public Print {
public:
  size_t write(uint8_t c) override { return write(&c, 1); }

  size_t write(const uint8_t* data, size_t len) override {
    Serial.write(data, len);

    TaskHandle_t writer = xTaskGetCurrentTaskHandle();

    portENTER_CRITICAL(&logMux);
    if (m_partialLen > 0 && writer != m_owner) queueLine();
    m_owner = writer;

    for (size_t i = 0; i < len; i++) {
      char c = (char)data[i];
      if (c == '\n' || c == '\r') {
        queueLine();
      } else if (m_partialLen < LOG_LINE_MAX - 1) {
        m_partial[m_partialLen++] = c;
      }
    }
    portEXIT_CRITICAL(&logMux);
    return len;
  }

  void discardPartial() { m_partialLen = 0; }

private:
  char m_partial[LOG_LINE_MAX];
  size_t m_partialLen = 0;
  TaskHandle_t m_owner = nullptr;

  void queueLine() {
    if (m_partialLen == 0) return;
    m_partial[m_partialLen] = '\0';

    // Web page log: always, the last WEB_LOG_LINES lines, with uptime seconds.
    char* slot = webLogLines[webLogSeq % WEB_LOG_LINES];
    unsigned long ms = millis();
    int pre = snprintf(slot, WEB_LOG_LEN, "%lu.%01lu ", ms / 1000, (ms % 1000) / 100);
    size_t n = m_partialLen < (size_t)(WEB_LOG_LEN - 1 - pre) ? m_partialLen : (size_t)(WEB_LOG_LEN - 1 - pre);
    memcpy(slot + pre, m_partial, n);
    slot[pre + n] = '\0';
    webLogSeq++;

    if (!remoteLogEnabled) {
      m_partialLen = 0;
      return;
    }
    uint8_t next = (logHead + 1) % LOG_QUEUE_SIZE;
    if (next == logTail) {
      logDropped++;
    } else {
      memcpy(logLines[logHead], m_partial, m_partialLen + 1);
      logHead = next;
    }
    m_partialLen = 0;
  }
};

LogStream Log;

void publishPendingLogs() {
  if (!mqtt.connected()) return;

  for (int i = 0; i < LOG_QUEUE_SIZE && logTail != logHead; i++) {
    char line[LOG_LINE_MAX];
    portENTER_CRITICAL(&logMux);
    memcpy(line, logLines[logTail], LOG_LINE_MAX);
    logTail = (logTail + 1) % LOG_QUEUE_SIZE;
    portEXIT_CRITICAL(&logMux);
    mqtt.publish(MQTT_LOG, line);
  }

  if (logDropped > 0) {
    char note[64];
    portENTER_CRITICAL(&logMux);
    uint16_t n = logDropped;
    logDropped = 0;
    portEXIT_CRITICAL(&logMux);
    snprintf(note, sizeof(note), "[LOG] %u lines dropped, queue was full", n);
    mqtt.publish(MQTT_LOG, note);
  }
}

void stopLogStateRestore() {
  if (logStateRestored) return;
  logStateRestored = true;
  mqtt.unsubscribe(MQTT_LOG_STATE);
}

void setRemoteLog(bool on) {
  if (!on) {
    remoteLogEnabled = false;
    publishPendingLogs();
    portENTER_CRITICAL(&logMux);
    Log.discardPartial();
    portEXIT_CRITICAL(&logMux);
  } else {
    remoteLogEnabled = true;
  }
  if (mqtt.connected()) mqtt.publish(MQTT_LOG_STATE, on ? "ON" : "OFF", true);
}

// ============================================================================
// Writes from the hood: queued in the NimBLE host task, handled in loop()
// ============================================================================
enum RxSource : uint8_t {
  RX_NONE = 0,  // read-only attribute
  RX_LED_REPORT,
  RX_VENDOR_OUT,
  RX_PROTOCOL_MODE,
  RX_CONTROL_POINT,
  RX_REMOTE_KEY,  // key report of the original remote: 8 bytes + "sent to the hood"
};

static const char* rxSourceName(uint8_t id) {
  switch (id) {
    case RX_LED_REPORT:    return "LED-Report (ID 2)";
    case RX_VENDOR_OUT:    return "Vendor-Output (ID 0x0F)";
    case RX_PROTOCOL_MODE: return "Protocol Mode";
    case RX_CONTROL_POINT: return "HID Control Point";
    case RX_REMOTE_KEY:    return "FB-Taste";
    default:               return "?";
  }
}

struct RxEvent {
  uint8_t source;
  uint8_t len;
  uint8_t data[VENDOR_REPORT_LEN];
};
#define RX_QUEUE_SIZE 16
static RxEvent rxQueue[RX_QUEUE_SIZE];
static volatile uint8_t rxHead = 0;
static volatile uint8_t rxTail = 0;
static volatile uint16_t rxDropped = 0;
static portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;

static void pushRx(uint8_t source, const uint8_t* data, uint16_t len) {
  if (len > VENDOR_REPORT_LEN) len = VENDOR_REPORT_LEN;
  portENTER_CRITICAL(&rxMux);
  uint8_t next = (rxHead + 1) % RX_QUEUE_SIZE;
  if (next == rxTail) {
    rxDropped++;
  } else {
    rxQueue[rxHead].source = source;
    rxQueue[rxHead].len = (uint8_t)len;
    memcpy(rxQueue[rxHead].data, data, len);
    rxHead = next;
  }
  portEXIT_CRITICAL(&rxMux);
}

static bool popRx(RxEvent* out) {
  bool got = false;
  portENTER_CRITICAL(&rxMux);
  if (rxTail != rxHead) {
    *out = rxQueue[rxTail];
    rxTail = (rxTail + 1) % RX_QUEUE_SIZE;
    got = true;
  }
  portEXIT_CRITICAL(&rxMux);
  return got;
}

// ============================================================================
// GATT table (handles as on the 751A, see PROTOKOLL_751A.md)
// ============================================================================
// One readable/writable attribute value. Reads return `data`, writes replace
// it and are queued for loop() under `rxSource`.
struct GattValue {
  uint8_t* data;
  uint16_t len;
  uint16_t maxLen;
  uint8_t rxSource;
};

static uint8_t pnpIdValue[7];
static uint8_t batteryLevelValue[1] = {100};
static uint8_t batteryRefValue[2];
static uint8_t hidInfoValue[4];
static uint8_t controlPointValue[1] = {0};
static uint8_t protocolModeValue[1] = {0x01};  // Report Mode
static uint8_t reportMapValue[sizeof(REPORT_MAP)];
static uint8_t extReportRefValue[2] = {0x19, 0x2A};  // Battery Level 0x2A19

static uint8_t consumerInValue[CONSUMER_REPORT_LEN] = {0};
static uint8_t keyInValue[KEY_REPORT_LEN] = {0};
static uint8_t ledOutValue[LED_REPORT_LEN] = {0x55, 0x55, 0x55};
static uint8_t vendorInValue[VENDOR_REPORT_LEN] = {0};
static uint8_t vendorOutValue[VENDOR_REPORT_LEN] = {0};

static uint8_t consumerInRef[2] = {RID_CONSUMER, REPORT_TYPE_INPUT};
static uint8_t keyInRef[2]      = {RID_KEYBOARD, REPORT_TYPE_INPUT};
static uint8_t ledOutRef[2]     = {RID_KEYBOARD, REPORT_TYPE_OUTPUT};
static uint8_t vendorInRef[2]   = {RID_VENDOR,   REPORT_TYPE_INPUT};
static uint8_t vendorOutRef[2]  = {RID_VENDOR,   REPORT_TYPE_OUTPUT};

static GattValue gvPnpId        = {pnpIdValue, sizeof(pnpIdValue), sizeof(pnpIdValue), RX_NONE};
static GattValue gvBattery      = {batteryLevelValue, 1, 1, RX_NONE};
static GattValue gvBatteryRef   = {batteryRefValue, 2, 2, RX_NONE};
static GattValue gvHidInfo      = {hidInfoValue, 4, 4, RX_NONE};
static GattValue gvControlPoint = {controlPointValue, 1, 1, RX_CONTROL_POINT};
static GattValue gvProtocolMode = {protocolModeValue, 1, 1, RX_PROTOCOL_MODE};
static GattValue gvReportMap    = {reportMapValue, sizeof(reportMapValue), sizeof(reportMapValue), RX_NONE};
static GattValue gvExtReportRef = {extReportRefValue, 2, 2, RX_NONE};
static GattValue gvConsumerIn   = {consumerInValue, sizeof(consumerInValue), sizeof(consumerInValue), RX_NONE};
static GattValue gvKeyIn        = {keyInValue, sizeof(keyInValue), sizeof(keyInValue), RX_NONE};
static GattValue gvLedOut       = {ledOutValue, sizeof(ledOutValue), sizeof(ledOutValue), RX_LED_REPORT};
static GattValue gvVendorIn     = {vendorInValue, sizeof(vendorInValue), sizeof(vendorInValue), RX_NONE};
static GattValue gvVendorOut    = {vendorOutValue, sizeof(vendorOutValue), sizeof(vendorOutValue), RX_VENDOR_OUT};
static GattValue gvConsumerInRef = {consumerInRef, 2, 2, RX_NONE};
static GattValue gvKeyInRef      = {keyInRef, 2, 2, RX_NONE};
static GattValue gvLedOutRef     = {ledOutRef, 2, 2, RX_NONE};
static GattValue gvVendorInRef   = {vendorInRef, 2, 2, RX_NONE};
static GattValue gvVendorOutRef  = {vendorOutRef, 2, 2, RX_NONE};

static int gattAccess(uint16_t connHandle, uint16_t attrHandle,
                      ble_gatt_access_ctxt* ctxt, void* arg) {
  GattValue* v = static_cast<GattValue*>(arg);
  static const char* const OPS[] = {"read chr", "write chr", "read dsc", "write dsc"};
  Log.printf("[GATT] Haube: %s 0x%02X\n", ctxt->op < 4 ? OPS[ctxt->op] : "?", attrHandle);
  switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
    case BLE_GATT_ACCESS_OP_READ_DSC:
      return os_mbuf_append(ctxt->om, v->data, v->len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;

    case BLE_GATT_ACCESS_OP_WRITE_CHR:
    case BLE_GATT_ACCESS_OP_WRITE_DSC: {
      if (v->rxSource == RX_NONE) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
      uint16_t pktLen = OS_MBUF_PKTLEN(ctxt->om);
      if (pktLen > v->maxLen) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
      uint8_t buf[VENDOR_REPORT_LEN];
      uint16_t outLen = 0;
      if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &outLen) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
      }
      memcpy(v->data, buf, outLen);
      v->len = outLen;
      pushRx(v->rxSource, buf, outLen);
      return 0;
    }
  }
  return BLE_ATT_ERR_UNLIKELY;
}

#if HID_REQUIRE_ENCRYPTION
#define HID_READ_ENC  BLE_GATT_CHR_F_READ_ENC
#define HID_WRITE_ENC BLE_GATT_CHR_F_WRITE_ENC
#else
#define HID_READ_ENC  0
#define HID_WRITE_ENC 0
#endif

#define UUID16(v) {{BLE_UUID_TYPE_16}, (v)}
static const ble_uuid16_t UUID_DEVINFO       = UUID16(0x180A);
static const ble_uuid16_t UUID_PNP_ID        = UUID16(0x2A50);
static const ble_uuid16_t UUID_BATTERY       = UUID16(0x180F);
static const ble_uuid16_t UUID_BATTERY_LEVEL = UUID16(0x2A19);
static const ble_uuid16_t UUID_HID           = UUID16(0x1812);
static const ble_uuid16_t UUID_HID_INFO      = UUID16(0x2A4A);
static const ble_uuid16_t UUID_CONTROL_POINT = UUID16(0x2A4C);
static const ble_uuid16_t UUID_PROTOCOL_MODE = UUID16(0x2A4E);
static const ble_uuid16_t UUID_REPORT_MAP    = UUID16(0x2A4B);
static const ble_uuid16_t UUID_REPORT        = UUID16(0x2A4D);
static const ble_uuid16_t UUID_EXT_REPORT_REF = UUID16(0x2907);
static const ble_uuid16_t UUID_REPORT_REF    = UUID16(0x2908);

static uint16_t batteryValHandle = 0;
static uint16_t keyInValHandle = 0;
static uint16_t ledOutValHandle = 0;
static uint16_t reportMapValHandle = 0;
static uint16_t vendorOutValHandle = 0;

// --- 0x180A Device Information: only the PnP ID ---
static const ble_gatt_chr_def devInfoChrs[] = {
  {&UUID_PNP_ID.u, gattAccess, &gvPnpId, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr},
  {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr},
};

// --- 0x180F Battery ---
static ble_gatt_dsc_def batteryDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvBatteryRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static const ble_gatt_chr_def batteryChrs[] = {
  {&UUID_BATTERY_LEVEL.u, gattAccess, &gvBattery, batteryDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, 0, &batteryValHandle},
  {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr},
};

// --- 0x1812 HID ---
static ble_gatt_dsc_def reportMapDscs[] = {
  {&UUID_EXT_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvExtReportRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static ble_gatt_dsc_def consumerInDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvConsumerInRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static ble_gatt_dsc_def keyInDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvKeyInRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static ble_gatt_dsc_def ledOutDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvLedOutRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static ble_gatt_dsc_def vendorInDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvVendorInRef},
  {nullptr, 0, 0, nullptr, nullptr},
};
static ble_gatt_dsc_def vendorOutDscs[] = {
  {&UUID_REPORT_REF.u, BLE_ATT_F_READ, 0, gattAccess, &gvVendorOutRef},
  {nullptr, 0, 0, nullptr, nullptr},
};

static const ble_gatt_chr_def hidChrs[] = {
  {&UUID_HID_INFO.u, gattAccess, &gvHidInfo, nullptr,
   BLE_GATT_CHR_F_READ | HID_READ_ENC, 0, nullptr},
  {&UUID_CONTROL_POINT.u, gattAccess, &gvControlPoint, nullptr,
   BLE_GATT_CHR_F_WRITE_NO_RSP | HID_WRITE_ENC, 0, nullptr},
  {&UUID_PROTOCOL_MODE.u, gattAccess, &gvProtocolMode, nullptr,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP | HID_READ_ENC | HID_WRITE_ENC, 0, nullptr},
  {&UUID_REPORT_MAP.u, gattAccess, &gvReportMap, reportMapDscs,
   BLE_GATT_CHR_F_READ | HID_READ_ENC, 0, &reportMapValHandle},
  // Input, report ID 3 (Consumer Control) - created but unused
  {&UUID_REPORT.u, gattAccess, &gvConsumerIn, consumerInDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | HID_READ_ENC, 0, nullptr},
  // Input, report ID 2 (keyboard) - the keys go here
  {&UUID_REPORT.u, gattAccess, &gvKeyIn, keyInDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | HID_READ_ENC, 0, &keyInValHandle},
  // Output, report ID 2 (LEDs = hood status)
  {&UUID_REPORT.u, gattAccess, &gvLedOut, ledOutDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE |
   HID_READ_ENC | HID_WRITE_ENC, 0, &ledOutValHandle},
  // Input, report ID 0x0F (vendor) - created but unused
  {&UUID_REPORT.u, gattAccess, &gvVendorIn, vendorInDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | HID_READ_ENC, 0, nullptr},
  // Output, report ID 0x0F (vendor) - writes are only logged
  {&UUID_REPORT.u, gattAccess, &gvVendorOut, vendorOutDscs,
   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE |
   HID_READ_ENC | HID_WRITE_ENC, 0, &vendorOutValHandle},
  {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr},
};

// The HID service includes the battery service (handle 0x15 on the original),
// as HOGP asks for when the Report Map references the battery level.
extern const ble_gatt_svc_def gattSvcs[];
static const ble_gatt_svc_def* hidIncludes[] = {&gattSvcs[1], nullptr};

// Order matters: NimBLE puts 0x1800 and 0x1801 first, then these in sequence.
const ble_gatt_svc_def gattSvcs[] = {
  {BLE_GATT_SVC_TYPE_PRIMARY, &UUID_DEVINFO.u, nullptr, devInfoChrs},
  {BLE_GATT_SVC_TYPE_PRIMARY, &UUID_BATTERY.u, nullptr, batteryChrs},
  {BLE_GATT_SVC_TYPE_PRIMARY, &UUID_HID.u, hidIncludes, hidChrs},
  {0, nullptr, nullptr, nullptr},
};

// Value handles of the original 751A (declaration handle + 1).
#define EXPECTED_BATTERY_HANDLE    0x11
#define EXPECTED_REPORT_MAP_HANDLE 0x1D
#define EXPECTED_KEY_IN_HANDLE     0x24
#define EXPECTED_LED_OUT_HANDLE    0x28
#define EXPECTED_VENDOR_OUT_HANDLE 0x2F

// ============================================================================
// Advertising
// ============================================================================
// Byte for byte what the 751A sends in pairing mode (btmon capture of
// 2026-10-19, orig_751a.btsnoop): Flags, Appearance, *incomplete* 16-bit UUID
// list, Class of Device 0x00050C, name - and the name again as scan response.
// Normal mode differs only in the flags (not discoverable); what the original
// sends there has not been captured.
static const uint8_t ADV_TEMPLATE[] = {
  0x02, 0x01, 0x05,                                    // Flags (byte 2 patched)
  0x03, 0x19, 0x80, 0x01,                              // Appearance 0x0180
  0x05, 0x02, 0x12, 0x18, 0x0F, 0x18,                  // Incomplete 16-bit UUIDs 0x1812, 0x180F
  0x04, 0x0D, 0x0C, 0x05, 0x00,                        // Class of Device 0x00050C
  0x09, 0x09, 'H', 'o', 'o', 'd', ' ', 'B', 'L', 'E',  // Complete name
};
static const uint8_t SCAN_RSP[] = {
  0x09, 0x09, 'H', 'o', 'o', 'd', ' ', 'B', 'L', 'E',
};
static_assert(sizeof(ADV_TEMPLATE) <= 31, "advertising payload too long");

static void buildAdvData(bool pairing, uint8_t* out, uint8_t* outLen) {
  memcpy(out, ADV_TEMPLATE, sizeof(ADV_TEMPLATE));
  out[2] = pairing ? 0x05 : 0x04;
  *outLen = sizeof(ADV_TEMPLATE);
}

static int gapEvent(ble_gap_event* event, void* arg);
#if BLE_SUPERVISION_TIMEOUT
static bool requestLongerSupervisionTimeout();
#endif

extern "C" int ble_hs_hci_cmd_tx(uint16_t opcode, const void* cmd, uint8_t cmd_len,
                                 void* rsp, uint8_t rsp_len);

static void writeAuthPayloadTimeout(uint16_t connHandle, uint16_t timeout10ms) {
  uint8_t cmd[4] = {(uint8_t)(connHandle & 0xFF), (uint8_t)(connHandle >> 8),
                    (uint8_t)(timeout10ms & 0xFF), (uint8_t)(timeout10ms >> 8)};
  uint8_t rsp[2];
  // HCI_Write_Authenticated_Payload_Timeout, OGF 0x03 OCF 0x07C
  int rc = ble_hs_hci_cmd_tx((0x03 << 10) | 0x07C, cmd, sizeof(cmd), rsp, sizeof(rsp));
  Log.printf("[BLE] Authenticated payload timeout %u ms: %s (rc=%d)\n",
             (unsigned)timeout10ms * 10, rc == 0 ? "gesetzt" : "fehlgeschlagen", rc);
}

// Advertising experiments for the reconnect after the hood's idle disconnect
// (switchable at runtime from the web page, not stored):
//   0  undirected, flags 0x04 (default)
//   1  undirected, flags 0x06 (general discoverable, as newer remotes send)
//   2  directed advertising to the bonded hood (HOGP reconnection style),
//      falls back to 0 after ADV_DIRECT_FALLBACK_MS without a connection
//   3  undirected, flags 0x05 (as in pairing mode)
//   4  quick call as the original remote does it after a key press (seen on
//      2026-10-24 with the ESP32 as its central): high duty directed
//      advertising to the bonded hood - the controller stops it after 1.28 s -
//      then undirected as mode 0. A burst right after a disconnect, again
//      every ADV_BURST_PERIOD_MS, and at once when a command waits.
// The choice is kept in NVS (prefs "advmode").
volatile uint8_t advMode = 0;
static uint8_t advRunningMode = 255;
static unsigned long directSince = 0;
#define ADV_DIRECT_FALLBACK_MS 60000
#define ADV_BURST_PERIOD_MS 5000
static bool advBurst = false;              // the high duty burst is running
static unsigned long lastBurstAt = 0;
volatile bool burstRequested = false;      // a command waits for the hood

// The bond store also holds the original remote (remote_link.cpp); these only
// look at the hood's bonds.
static int hoodBonds(ble_addr_t* out, int max) {
  ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
  int n = 0, found = 0;
  if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0) return 0;
  for (int i = 0; i < n; i++) {
    if (rlink::isRemote(peers[i])) continue;
    if (out && found < max) out[found] = peers[i];
    found++;
  }
  return found;
}

static bool getBondedPeer(ble_addr_t* out) {
  return hoodBonds(out, 1) > 0;
}

static void deleteHoodBonds(const char* via) {
  ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
  int n = hoodBonds(peers, MYNEWT_VAL(BLE_STORE_MAX_BONDS));
  Log.printf("[BLE] Loesche %d Kopplung(en) der Haube%s\n", n, via);
  if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(hoodConnHandle, BLE_ERR_REM_USER_CONN_TERM);
  }
  for (int i = 0; i < n; i++) ble_store_util_delete_peer(&peers[i]);
}

void startAdvertising() {
  if (!ble_hs_synced()) return;
  if (ble_gap_adv_active()) ble_gap_adv_stop();

  bool pairing = pairingMode;
  uint8_t mode = pairing ? 0 : advMode;
  ble_addr_t peer;
  if ((mode == 2 || mode == 4) && !getBondedPeer(&peer)) mode = 0;

  advBurst = false;
  if (mode == 4 && (burstRequested || lastBurstAt == 0 ||
                    millis() - lastBurstAt >= ADV_BURST_PERIOD_MS)) {
    rlink::stopScan();  // the scanner hangs if it overlaps the burst
    ble_gap_adv_params hp = {};
    hp.conn_mode = BLE_GAP_CONN_MODE_DIR;
    hp.disc_mode = BLE_GAP_DISC_MODE_NON;
    hp.high_duty_cycle = 1;  // interval <= 3.75 ms, ended by the controller after 1.28 s
    int hrc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, &peer, BLE_HS_FOREVER, &hp, gapEvent, nullptr);
    lastBurstAt = millis();
    if (lastBurstAt == 0) lastBurstAt = 1;
    burstRequested = false;
    if (hrc == 0) {
      advertisingPairing = false;
      advRunningMode = 4;
      advBurst = true;
      Log.println("[BLE] Schnellruf an die Haube (High Duty, 1,28 s)");
      return;
    }
    Log.printf("[BLE] Schnellruf fehlgeschlagen, rc=%d - normal\n", hrc);
  }

  if (mode == 2) {
    ble_gap_adv_params dp = {};
    dp.conn_mode = BLE_GAP_CONN_MODE_DIR;
    dp.disc_mode = BLE_GAP_DISC_MODE_NON;
    dp.high_duty_cycle = 0;
    dp.itvl_min = 0x20;
    dp.itvl_max = 0x40;
    int drc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, &peer, BLE_HS_FOREVER, &dp, gapEvent, nullptr);
    if (drc == 0) {
      advertisingPairing = false;
      advRunningMode = 2;
      directSince = millis();
      Log.printf("[BLE] Advertising gerichtet an %02X:%02X:%02X:%02X:%02X:%02X\n",
                 peer.val[5], peer.val[4], peer.val[3], peer.val[2], peer.val[1], peer.val[0]);
      return;
    }
    Log.printf("[BLE] Gerichtetes Advertising fehlgeschlagen, rc=%d - normal\n", drc);
    mode = 0;
  }

  uint8_t adv[31];
  uint8_t advLen = 0;
  buildAdvData(pairing, adv, &advLen);
  if (!pairing && mode == 1) adv[2] = 0x06;
  if (!pairing && mode == 3) adv[2] = 0x05;

  int rc = ble_gap_adv_set_data(adv, advLen);
  if (rc != 0) {
    Log.printf("[BLE] Setting advertising data failed, rc=%d\n", rc);
    return;
  }
  rc = ble_gap_adv_rsp_set_data(SCAN_RSP, sizeof(SCAN_RSP));
  if (rc != 0) Log.printf("[BLE] Setting scan response failed, rc=%d\n", rc);

  ble_gap_adv_params params = {};
  params.conn_mode = BLE_GAP_CONN_MODE_UND;
  params.disc_mode = pairing ? BLE_GAP_DISC_MODE_LTD : BLE_GAP_DISC_MODE_NON;
  params.itvl_min = 0x20;  // 20 ms
  params.itvl_max = 0x40;  // 40 ms

  rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER, &params, gapEvent, nullptr);
  if (rc == 0) {
    advertisingPairing = pairing;
    advRunningMode = mode;
    // Between bursts mode 4 advertises like mode 0; the 5 s refresh is not logged.
    if (mode != 4) {
      Log.printf("[BLE] Advertising started (%s, Modus %u)\n", pairing ? "Kopplungsmodus" : "normal", mode);
    }
  } else {
    Log.printf("[BLE] Advertising start failed, rc=%d\n", rc);
  }
}

void enterPairingMode() {
  pairingMode = true;
  pairingUntil = millis() + PAIRING_MODE_MS;
  Log.printf("[BLE] Kopplungsmodus fuer %u s\n", (unsigned)(PAIRING_MODE_MS / 1000));
  if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE) {
    // Only one connection is possible, so drop the current one to be found.
    Log.println("[BLE] Trenne bestehende Verbindung fuer die Kopplung");
    ble_gap_terminate(hoodConnHandle, BLE_ERR_REM_USER_CONN_TERM);
  } else {
    startAdvertising();
  }
}

// ============================================================================
// GAP events (from berbel-remote's logger, extended to own the connection)
// ============================================================================
static const char* hciReasonName(int code) {
  switch (code) {
    case BLE_ERR_AUTH_FAIL:          return "authentication failure";
    case BLE_ERR_PINKEY_MISSING:     return "key missing, bond lost";
    case BLE_ERR_CONN_SPVN_TMO:      return "supervision timeout, link lost";
    case BLE_ERR_REM_USER_CONN_TERM: return "closed by the peer";
    case BLE_ERR_CONN_TERM_LOCAL:    return "closed locally";
    case BLE_ERR_CONN_ESTABLISHMENT: return "connection establishment failed";
    case BLE_ERR_LMP_LL_RSP_TMO:     return "LL response timeout";
    default:                         return "see BLE_ERR_* in NimBLE ble.h";
  }
}

static void logGapStatus(const char* what, int status) {
  if (status >= BLE_HS_ERR_HCI_BASE && status < BLE_HS_ERR_L2C_BASE) {
    int code = status - BLE_HS_ERR_HCI_BASE;
    Log.printf("[BLE] %s: HCI 0x%02X - %s\n", what, code, hciReasonName(code));
  } else if (status >= BLE_HS_ERR_SM_US_BASE && status < BLE_HS_ERR_SM_PEER_BASE) {
    Log.printf("[BLE] %s: local pairing error 0x%02X\n", what, status - BLE_HS_ERR_SM_US_BASE);
  } else if (status >= BLE_HS_ERR_SM_PEER_BASE && status < BLE_HS_ERR_HW_BASE) {
    Log.printf("[BLE] %s: pairing rejected by the hood, error 0x%02X\n",
               what, status - BLE_HS_ERR_SM_PEER_BASE);
  } else {
    Log.printf("[BLE] %s: host status %d\n", what, status);
  }
}

static void logConnParams(const char* what, const ble_gap_conn_desc& desc) {
  Log.printf("[BLE] %s: interval %u ms, latency %u, supervision timeout %u ms\n", what,
             (unsigned)desc.conn_itvl * 5 / 4, (unsigned)desc.conn_latency,
             (unsigned)desc.supervision_timeout * 10);
}

static int gapEvent(ble_gap_event* event, void* arg) {
  ble_gap_conn_desc desc;

  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status != 0) {
        logGapStatus("Connect failed", event->connect.status);
        lastAdvCheck = 0;  // loop() restarts advertising
        break;
      }
      connectedAt = millis();
      linkUpAt = connectedAt;
      connGuardNew = true;
      connParamTries = 0;
      keySubscribed = false;
      bleRssiLast = 0;
      bleRssiMin = 0;
      hoodConnHandle = event->connect.conn_handle;
      deviceConnected = true;
      if (dropAt != 0) {
        ReconnRec& rr = reconnRing[reconnCount % RECONN_RING];
        rr.at = connectedAt / 1000;
        rr.gapMs = connectedAt - dropAt;
        rr.mode = advRunningMode;
        rr.burst = advBurst;
        reconnCount++;
        Log.printf("[BLE] Haube nach %lu ms wieder da (Advertising-Modus %u%s)\n",
                   (unsigned long)rr.gapMs, rr.mode, rr.burst ? ", Schnellruf" : "");
      }
      advBurst = false;
#if BLE_SUPERVISION_TIMEOUT
      // Right away: the hood's 500 ms leave no time for the loop to get here.
      connParamTries = 1;
      requestLongerSupervisionTimeout();
#endif
      if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
        Log.printf("[BLE] Haube verbunden: %s (Typ %u), encrypted=%d bonded=%d\n",
                   NimBLEAddress(desc.peer_ota_addr).toString().c_str(),
                   desc.peer_ota_addr.type, desc.sec_state.encrypted, desc.sec_state.bonded);
        logConnParams("Conn params", desc);
      }
      break;

    case BLE_GAP_EVENT_DISCONNECT:
      logGapStatus("Getrennt", event->disconnect.reason);
      Log.printf("[BLE] Verbindung bestand %lu ms\n", millis() - linkUpAt);
      dropReason = event->disconnect.reason;
      dropAt = millis();
      dropLinkMs = millis() - linkUpAt;
      dropSilenceMs = millis() - lastLedAt;
      {
        DropRec& r = dropRing[dropCount % DROP_RING];
        r.at = dropAt / 1000;
        r.code = (uint8_t)(dropReason - BLE_HS_ERR_HCI_BASE);
        r.linkS = dropLinkMs / 1000;
        r.silenceS = dropSilenceMs / 1000;
        r.bleRssi = bleRssiLast;
        r.bleRssiMin = bleRssiMin;
        r.wifiRssi = wifiRssiLast;
        r.txS = (millis() - lastTxAt) / 1000;
        memcpy(r.leds, hood.leds, LED_REPORT_LEN);
        Log.printf("[BLE] Vor dem Abbruch: RSSI %d dBm (min %d), WLAN %d dBm, "
                   "letzte Sendung vor %lu s, LED %02X %02X %02X\n",
                   r.bleRssi, r.bleRssiMin, r.wifiRssi, (unsigned long)r.txS,
                   r.leds[0], r.leds[1], r.leds[2]);
      }
      dropCount++;
      deviceConnected = false;
      keySubscribed = false;
      hoodConnHandle = BLE_HS_CONN_HANDLE_NONE;
      lastBurstAt = 0;   // mode 4: quick call right away
      lastAdvCheck = 0;  // loop() restarts advertising
      break;

    case BLE_GAP_EVENT_ENC_CHANGE:
      if (event->enc_change.status != 0) {
        logGapStatus("Verschluesselung fehlgeschlagen", event->enc_change.status);
      } else if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
        Log.printf("[BLE] Verschluesselt: bonded=%d, key size %u\n",
                   desc.sec_state.bonded, desc.sec_state.key_size);
        raisePayloadTimeout = true;
        if (desc.sec_state.bonded && pairingMode) {
          pairingMode = false;
          Log.println("[BLE] Kopplung erfolgreich, Kopplungsmodus beendet");
        }
      }
      break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
      // The hood pairs again although a bond exists (it lost its keys, or the
      // user re-paired). Drop the old bond and let the new pairing through.
      if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
        Log.println("[BLE] Haube koppelt erneut, alte Kopplung wird ersetzt");
        ble_store_util_delete_peer(&desc.peer_id_addr);
      }
      return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_SUBSCRIBE:
      Log.printf("[BLE] Subscribe handle 0x%02X: notify=%d indicate=%d\n",
                 event->subscribe.attr_handle, event->subscribe.cur_notify,
                 event->subscribe.cur_indicate);
      if (event->subscribe.attr_handle == keyInValHandle) {
        keySubscribed = event->subscribe.cur_notify;
      }
      break;

    case BLE_GAP_EVENT_MTU:
      Log.printf("[BLE] MTU %u\n", event->mtu.value);
      break;

    case BLE_GAP_EVENT_CONN_UPDATE:
      if (event->conn_update.status != 0) {
        logGapStatus("Conn update rejected", event->conn_update.status);
      } else if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0) {
        logConnParams("Conn params now", desc);
      }
      break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
      lastAdvCheck = 0;
      break;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
      // Just Works never asks; anything else is unexpected.
      Log.printf("[BLE] Passkey action %u requested - not supported\n", event->passkey.params.action);
      break;

    case BLE_GAP_EVENT_NOTIFY_TX:
      break;

    case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:
    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
      Log.printf("[BLE] Haube will Conn params: interval %u-%u, latency %u, timeout %u ms\n",
                 event->conn_update_req.peer_params->itvl_min,
                 event->conn_update_req.peer_params->itvl_max,
                 event->conn_update_req.peer_params->latency,
                 event->conn_update_req.peer_params->supervision_timeout * 10);
      break;

    default:
      Log.printf("[BLE] GAP event %u\n", event->type);
      break;
  }
  return 0;
}

#if BLE_SUPERVISION_TIMEOUT
// Only the supervision timeout is raised; interval and latency stay as the hood
// set them. Returns false only when the request could not be handed to the stack.
static bool requestLongerSupervisionTimeout() {
  ble_gap_conn_desc desc;
  if (ble_gap_conn_find(hoodConnHandle, &desc) != 0) return true;
  if (desc.supervision_timeout >= BLE_SUPERVISION_TIMEOUT) return true;

  ble_gap_upd_params params = {};
  params.itvl_min = desc.conn_itvl;
  params.itvl_max = desc.conn_itvl;
  params.latency = desc.conn_latency;
  params.supervision_timeout = BLE_SUPERVISION_TIMEOUT;
  params.min_ce_len = BLE_GAP_INITIAL_CONN_MIN_CE_LEN;
  params.max_ce_len = BLE_GAP_INITIAL_CONN_MAX_CE_LEN;

  int rc = ble_gap_update_params(hoodConnHandle, &params);
  if (rc == 0) {
    Log.printf("[BLE] Asking for a supervision timeout of %u ms\n",
               (unsigned)BLE_SUPERVISION_TIMEOUT * 10);
    return true;
  }
  Log.printf("[BLE] Supervision timeout request failed, rc=%d\n", rc);
  return false;
}
#endif

// ============================================================================
// Forward Declarations
// ============================================================================
void sendKey(uint8_t code, const char* name, uint16_t holdMs = BTN_HOLD_MS);
void queueButton(uint8_t code, const char* name, uint16_t holdMs = BTN_HOLD_MS);
void processRx();
void publishState();

// ============================================================================
// Send a key press/release as HID input report ID 2
// ============================================================================
static bool notifyKeyReport() {
  if (hoodConnHandle == BLE_HS_CONN_HANDLE_NONE) return false;
  os_mbuf* om = ble_hs_mbuf_from_flat(keyInValue, sizeof(keyInValue));
  if (!om) return false;
  int rc = ble_gattc_notify_custom(hoodConnHandle, keyInValHandle, om);
  if (rc != 0) {
    Log.printf("[BTN] Notify failed, rc=%d\n", rc);
    return false;
  }
  lastTxAt = millis();
  return true;
}

void sendKey(uint8_t code, const char* name, uint16_t holdMs) {
  if (!deviceConnected) {
    Log.printf("[BTN] Cannot send %s - not connected\n", name);
    return;
  }
  if (!keySubscribed) {
    Log.println("[BTN] Warning: hood has not enabled notifications on the key report");
  }

  Log.printf("[BTN] Sending: %s (0x%02X), holding %u ms\n", name, code, holdMs);

  buildKeyReport(code, keyInValue);
  notifyKeyReport();

  // Blocks the loop for the hold time; writes from the hood are drained
  // meanwhile so a long press does not swallow the LED changes it causes.
  unsigned long holdUntil = millis() + holdMs;
  while ((long)(millis() - holdUntil) < 0) {
    delay(10);
    processRx();
    publishPendingLogs();
  }

  memset(keyInValue, 0, sizeof(keyInValue));
  notifyKeyReport();
}

// ============================================================================
// Keys of the original remote (remote_link.cpp)
// ============================================================================
// Called in the NimBLE host task. With the hood connected the report goes on
// unchanged and at once, so holding a key and key combinations behave as with
// the remote paired to the hood directly. loop() learns about it through the
// rx queue (logging, goals, or queueing the press while the hood is away).
volatile bool remoteKeyDown = false;  // a key of the remote is held at the hood

static void forwardRemoteKey(const uint8_t* report, uint16_t len) {
  bool sent = false;
  if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE) {
    os_mbuf* om = ble_hs_mbuf_from_flat(report, len);
    if (om && ble_gattc_notify_custom(hoodConnHandle, keyInValHandle, om) == 0) {
      sent = true;
      lastTxAt = millis();
    }
  }
  bool pressed = false;
  for (uint16_t i = 2; i < len; i++) pressed |= report[i] != 0;
  remoteKeyDown = sent && pressed;
  uint8_t ev[KEY_REPORT_LEN + 1] = {};
  memcpy(ev, report, len < KEY_REPORT_LEN ? len : KEY_REPORT_LEN);
  ev[KEY_REPORT_LEN] = sent;
  pushRx(RX_REMOTE_KEY, ev, sizeof(ev));
}
// Not every press changes an LED (Nachlauf with the hood off, for one), so
// after a press the current state is sent once more a little later; see loop().
static unsigned long republishStateAt = 0;

// ============================================================================
// Command Queue (space out key presses for reliability)
// ============================================================================
static bool isLiftKey(uint8_t code) {
  return code == KEY_LIFT_UP || code == KEY_LIFT_DOWN;
}

static unsigned long cmdMaxAge(uint8_t code) {
  return isLiftKey(code) ? CMD_MAX_AGE_MS : CMD_MAX_AGE_HELD_MS;
}

// Drops entries for which `drop` returns true, keeping the order of the rest.
template <typename F>
static void cmdQueueRemoveIf(F drop, const char* why) {
  CmdEntry kept[CMD_QUEUE_SIZE];
  int n = 0;
  for (int i = cmdQueueTail; i != cmdQueueHead; i = (i + 1) % CMD_QUEUE_SIZE) {
    if (drop(cmdQueue[i])) {
      Log.printf("[CMD] Verworfen (%s): %s\n", why, cmdQueue[i].name);
    } else {
      kept[n++] = cmdQueue[i];
    }
  }
  for (int i = 0; i < n; i++) cmdQueue[i] = kept[i];
  cmdQueueTail = 0;
  cmdQueueHead = n;
}

void queueButton(uint8_t code, const char* name, uint16_t holdMs) {
  // While the hood is away a second press of the same key is a retry, not a
  // second toggle: remember it once.
  if (!deviceConnected) {
    for (int i = cmdQueueTail; i != cmdQueueHead; i = (i + 1) % CMD_QUEUE_SIZE) {
      if (cmdQueue[i].code == code) {
        Log.printf("[CMD] Schon vorgemerkt, ignoriert: %s\n", name);
        return;
      }
    }
  }
  int next = (cmdQueueHead + 1) % CMD_QUEUE_SIZE;
  if (next == cmdQueueTail) {
    Log.printf("[CMD] Queue full, dropping: %s\n", name);
    return;
  }
  if (!deviceConnected) burstRequested = true;  // advertising mode 4: call the hood now
  cmdQueue[cmdQueueHead].code = code;
  strncpy(cmdQueue[cmdQueueHead].name, name, sizeof(cmdQueue[cmdQueueHead].name) - 1);
  cmdQueue[cmdQueueHead].name[sizeof(cmdQueue[cmdQueueHead].name) - 1] = '\0';
  cmdQueue[cmdQueueHead].holdMs = holdMs;
  cmdQueue[cmdQueueHead].queuedAt = millis();
  cmdQueueHead = next;
  int pending = (cmdQueueHead - cmdQueueTail + CMD_QUEUE_SIZE) % CMD_QUEUE_SIZE;
  Log.printf("[CMD] Queued: %s (0x%02X), pending: %d\n", name, code, pending);
}

void processCmdQueue() {
  if (cmdQueueHead == cmdQueueTail) return;
  cmdQueueRemoveIf([](const CmdEntry& e) {
    return millis() - e.queuedAt > cmdMaxAge(e.code);
  }, "zu alt");
  if (cmdQueueHead == cmdQueueTail) return;
  if (!deviceConnected) return;

  unsigned long now = millis();
  if (now - lastCmdSent < CMD_DELAY_MS) return;
  if (remoteKeyDown) return;  // no press of ours in the middle of the remote's

  CmdEntry& cmd = cmdQueue[cmdQueueTail];
  sendKey(cmd.code, cmd.name, cmd.holdMs);
#if MQTT_ECHO_WORKAROUND
  // After ioBroker's delayed echo (~7 s), so the real state wins in HA.
  republishStateAt = millis() + 9000;
  if (republishStateAt == 0) republishStateAt = 1;
#endif
  cmdQueueTail = (cmdQueueTail + 1) % CMD_QUEUE_SIZE;
  lastCmdSent = millis();
}

// ============================================================================
// Writes from the hood
// ============================================================================
static void applyLedReport(const uint8_t* leds) {
  lastLedAt = millis();
  memcpy(hood.leds, leds, LED_REPORT_LEN);
  hood.decoded = decodeLeds(hood.leds);
  hoodStateValid = true;
}

void cancelGoal(uint8_t id, const char* why);

// Goal a key of the remote works on (GOAL_COUNT = none): pressing it by hand
// overrides what Home Assistant asked for.
static uint8_t remoteKeyGoal(uint8_t code) {
  switch (code) {
    case KEY_POWER: case KEY_FAN_1: case KEY_FAN_2: case KEY_FAN_3: case KEY_FAN_P:
      return GOAL_FAN;
    case KEY_LIGHT_UP:   return GOAL_LIGHT_UP;
    case KEY_LIGHT_DOWN: return GOAL_LIGHT_DOWN;
    case KEY_NACHLAUF:   return GOAL_NACHLAUF;
    default:             return GOAL_COUNT;
  }
}

// Event type of a key in Home Assistant (the "Fernbedienung Taste" event).
static const struct { uint8_t code; const char* type; } REMOTE_EVENTS[] = {
  {KEY_POWER, "ein_aus"},   {KEY_FAN_1, "stufe_1"},   {KEY_FAN_2, "stufe_2"},
  {KEY_FAN_3, "stufe_3"},   {KEY_FAN_P, "power_stufe"}, {KEY_SYNC, "synchronisation"},
  {KEY_RECIRC, "umluft"},   {KEY_MULTI, "multifunktion"}, {KEY_NACHLAUF, "nachlauf"},
  {KEY_LIGHT_UP, "licht_oben"}, {KEY_LIGHT_DOWN, "licht_unten"},
  {KEY_LIFT_UP, "hoch"},    {KEY_LIFT_DOWN, "runter"},
};

static const char* remoteEventType(uint8_t code) {
  for (const auto& e : REMOTE_EVENTS) {
    if (e.code == code) return e.type;
  }
  return "andere";
}

static void publishRemoteKey(const uint8_t* report, bool sent) {
  if (!mqtt.connected()) return;
  uint8_t keys = 0;
  for (uint8_t i = 2; i < KEY_REPORT_LEN; i++) keys += report[i] != 0;
  char hex[KEY_REPORT_LEN * 3];
  formatHex(report + 2, keys, hex, sizeof(hex));
  char json[128];
  snprintf(json, sizeof(json), "{\"event_type\":\"%s\",\"code\":\"%s\",\"an_haube\":%s}",
           keys > 1 ? "kombination" : remoteEventType(report[2]), hex,
           sent ? "true" : "false");
  mqtt.publish(MQTT_REMOTE_KEY, json);
}

// Connected flag and battery of the remote, retained; only sent on a change.
void publishRemoteState(bool force) {
  static int8_t lastConn = -1;
  static int lastBattery = -2;
  int8_t conn = rlink::ready() ? 1 : 0;
  int battery = rlink::battery();
  if (!force && conn == lastConn && battery == lastBattery) return;
  if (!mqtt.connected()) return;
  char json[64];
  if (battery >= 0) {
    snprintf(json, sizeof(json), "{\"conn\":\"%s\",\"battery\":%d}", conn ? "ON" : "OFF", battery);
  } else {
    snprintf(json, sizeof(json), "{\"conn\":\"%s\",\"battery\":null}", conn ? "ON" : "OFF");
  }
  if (mqtt.publish(MQTT_REMOTE_STATE, json, true)) {
    lastConn = conn;
    lastBattery = battery;
  }
}

static void handleRemoteKey(const uint8_t* ev) {
  uint8_t code = ev[2];
  bool sent = ev[KEY_REPORT_LEN];
  if (code == 0) return;  // release: went out with the report already
  publishRemoteKey(ev, sent);
  uint8_t goal = remoteKeyGoal(code);
  if (goal != GOAL_COUNT) cancelGoal(goal, "Fernbedienung");
  if (sent) {
    Log.printf("[FB] Taste 0x%02X an die Haube weitergegeben\n", code);
    return;
  }
  // Hood away (idle drop or link loss): remembered like a command from Home
  // Assistant, lift keys only briefly (see queueButton()).
  char name[16];
  snprintf(name, sizeof(name), "FB 0x%02X", code);
  queueButton(code, name);
}

void processRx() {
  RxEvent ev;
  while (popRx(&ev)) {
    if (ev.source == RX_REMOTE_KEY) {
      handleRemoteKey(ev.data);
      continue;
    }
    char hex[VENDOR_REPORT_LEN * 3 + 1];
    formatHex(ev.data, ev.len, hex, sizeof(hex));
    Log.printf("[HOOD] %s (%u Byte): %s\n", rxSourceName(ev.source), ev.len, hex);

    if (ev.source == RX_LED_REPORT) {
      if (mqtt.connected()) mqtt.publish(MQTT_STATUS_RAW, hex);
      if (ev.len == LED_REPORT_LEN) rlink::sendLeds(ev.data);  // lamp test included
      if (ev.len == LED_REPORT_LEN && ev.data[0] == 0xAA && ev.data[1] == 0xAA && ev.data[2] == 0xAA) {
        // Lamp test right after connecting: every LED on, says nothing about the hood.
        Log.println("[HOOD] Lampentest, Status unveraendert");
      } else if (ev.len == LED_REPORT_LEN) {
        applyLedReport(ev.data);
        ledReportCount++;
        char leds[160];
        formatLeds(hood.leds, leds, sizeof(leds));
        Log.printf("[HOOD] LEDs: %s\n", leds);
        publishState();
      } else {
        Log.println("[HOOD] Unexpected LED report length, not decoded");
      }
    } else if (mqtt.connected()) {
      char msg[VENDOR_REPORT_LEN * 3 + 40];
      snprintf(msg, sizeof(msg), "%s: %s", rxSourceName(ev.source), hex);
      mqtt.publish(MQTT_RX, msg);
    }
  }

  if (rxDropped > 0) {
    portENTER_CRITICAL(&rxMux);
    uint16_t n = rxDropped;
    rxDropped = 0;
    portEXIT_CRITICAL(&rxMux);
    Log.printf("[HOOD] %u writes dropped, queue was full\n", n);
  }
}

// ============================================================================
// MQTT State Publishing
// ============================================================================
// Measured: the Down LED stays on while the hood is lowered, the Up LED while
// it is (moving) up.
static const char* liftState(const DecodedLeds& d) {
  if (d.liftUp && !d.liftDown) return "oben";
  if (d.liftDown && !d.liftUp) return "unten";
  if (d.liftUp && d.liftDown) return "beide";
  return "unbekannt";
}

void publishState() {
  if (!mqtt.connected()) return;

  // Before the first status, only the BLE state: do not overwrite the retained
  // state with zeros after a reboot.
  if (!hoodStateValid) {
    char json[96];
    snprintf(json, sizeof(json), "{\"ble\":\"%s\",\"pairing\":\"%s\"}",
             hood.bleConnected ? "ON" : "OFF", pairingMode ? "ON" : "OFF");
    mqtt.publish(MQTT_STATE, json, true);
    return;
  }

  char rawHex[LED_REPORT_LEN * 3];
  formatHex(hood.leds, LED_REPORT_LEN, rawHex, sizeof(rawHex));
  char leds[160];
  formatLeds(hood.leds, leds, sizeof(leds));
  const DecodedLeds& d = hood.decoded;

  char json[768];
  snprintf(json, sizeof(json),
    "{"
    "\"light_up\":\"%s\","
    "\"light_down\":\"%s\","
    "\"fan_preset\":\"%s\","
    "\"nachlauf\":\"%s\","
    "\"recirc\":\"%s\","
    "\"lift\":\"%s\","
    "\"ble\":\"%s\","
    "\"pairing\":\"%s\","
    "\"status_raw\":\"%s\","
    "\"status_leds\":\"%s\","
    "\"cmd_result\":\"%s\""
    "}",
    d.lightUp ? "ON" : "OFF",
    d.lightDown ? "ON" : "OFF",
    fanPresetName(d.fanSpeed),
    d.nachlauf ? "ON" : "OFF",
    d.recirc ? "ON" : "OFF",
    liftState(d),
    hood.bleConnected ? "ON" : "OFF",
    pairingMode ? "ON" : "OFF",
    rawHex,
    leds,
    lastCmdResult);

  mqtt.publish(MQTT_STATE, json, true);
}

// ============================================================================
// Target states (fan, lights, Nachlauf)
// ============================================================================
// Home Assistant asks for a state, not a key. The key is pressed only while the
// hood's LED report differs from it, and the reports after the press show
// whether it worked. Fan steps 1-4 are direct keys and may simply be pressed
// again. Lights, Nachlauf and Power toggle: they are pressed a second time only
// when the hood answered and its report showed that nothing changed.
// Measured: the LED report follows a key within ~0.1 s (lift keys, 2026-10-23).
#define GOAL_REPLY_MS 1500
#define GOAL_MAX_TRIES 2
#define GOAL_MAX_AGE_MS CMD_MAX_AGE_HELD_MS
#define GOAL_FRESH_FALLBACK_MS 2500  // no LED report after a reconnect: trust the last known state

static const char* const GOAL_NAMES[GOAL_COUNT] = {"Luefter", "Oberlicht", "Unterlicht", "Nachlauf"};

static uint8_t goalCurrent(uint8_t id) {
  const DecodedLeds& d = hood.decoded;
  switch (id) {
    case GOAL_FAN:        return d.fanSpeed;
    case GOAL_LIGHT_UP:   return d.lightUp;
    case GOAL_LIGHT_DOWN: return d.lightDown;
    default:              return d.nachlauf;
  }
}

static bool goalReached(uint8_t id, const Goal& g) {
  if (goalCurrent(id) == g.want) return true;
  // "Aus" with the Nachlauf automatic on: the hood runs on in step 1 by design.
  return id == GOAL_FAN && g.want == 0 && g.tries > 0 && !g.nachlaufAtStart && hood.decoded.nachlauf;
}

static bool goalIsToggle(uint8_t id, const Goal& g) {
  return id != GOAL_FAN || g.want == 0;  // fan "Aus" presses Power
}

// Power switches a running fan or afterrun off, but a hood that is off on.
static bool goalUsesPower(uint8_t id, const Goal& g) {
  return (id == GOAL_FAN || id == GOAL_NACHLAUF) && g.want == 0;
}

static uint8_t goalKey(uint8_t id, const Goal& g) {
  static const uint8_t FAN_KEYS[] = {KEY_POWER, KEY_FAN_1, KEY_FAN_2, KEY_FAN_3, KEY_FAN_P};
  switch (id) {
    case GOAL_FAN:        return FAN_KEYS[g.want];
    case GOAL_LIGHT_UP:   return KEY_LIGHT_UP;
    case GOAL_LIGHT_DOWN: return KEY_LIGHT_DOWN;
    // The hood ignores F8 while the afterrun runs, only Power ends it
    // (measured 2026-12-21).
    default:              return g.want ? KEY_NACHLAUF : KEY_POWER;
  }
}

static const char* goalValueName(uint8_t id, uint8_t v) {
  if (id == GOAL_FAN) return fanPresetName(v);
  return v ? "an" : "aus";
}

static void finishGoal(uint8_t id, const char* result) {
  Goal& g = goals[id];
  snprintf(lastCmdResult, sizeof(lastCmdResult), "%s %s: %s",
           GOAL_NAMES[id], goalValueName(id, g.want), result);
  Log.printf("[SOLL] %s\n", lastCmdResult);
  g.active = false;
  publishState();
}

void setGoal(uint8_t id, uint8_t want) {
  Goal& g = goals[id];
  if (g.active) Log.printf("[SOLL] %s: neuer Sollwert ersetzt den alten\n", GOAL_NAMES[id]);
  g = Goal{};
  g.active = true;
  g.want = want;
  g.setAt = millis();
  if (!deviceConnected) burstRequested = true;  // advertising mode 4: call the hood now
  Log.printf("[SOLL] %s -> %s\n", GOAL_NAMES[id], goalValueName(id, want));
}

void cancelGoal(uint8_t id, const char* why) {
  if (!goals[id].active) return;
  goals[id].active = false;
  Log.printf("[SOLL] %s verworfen (%s)\n", GOAL_NAMES[id], why);
}

// After a reconnect the state is judged by the hood's first report, or by the
// last known one if no report comes.
static bool hoodStateFresh() {
  // oldDeviceConnected is loop()'s view: reportsAtConnect is set when it flips.
  if (!deviceConnected || !oldDeviceConnected) return false;
  return ledReportCount != reportsAtConnect || millis() - linkUpAt > GOAL_FRESH_FALLBACK_MS;
}

void processGoals() {
  if (remoteKeyDown) return;
  unsigned long now = millis();
  bool fresh = hoodStateFresh();
  for (uint8_t id = 0; id < GOAL_COUNT; id++) {
    Goal& g = goals[id];
    if (!g.active) continue;

    if (g.pressedAt != 0) {
      if (goalReached(id, g)) {
        char res[32];
        snprintf(res, sizeof(res), "ok (%lu ms, %u. Versuch)", now - g.pressedAt, g.tries);
        finishGoal(id, res);
        continue;
      }
      if (now - g.pressedAt < GOAL_REPLY_MS) continue;
      if (goalIsToggle(id, g)) {
        // A second press is only safe when the hood demonstrably ignored the first.
        if (ledReportCount == g.reportsAtPress) {
          finishGoal(id, "keine Rueckmeldung, nicht wiederholt");
          continue;
        }
        if (goalCurrent(id) != g.before) {
          finishGoal(id, "Haube hat anders reagiert");
          continue;
        }
      }
      g.pressedAt = 0;  // press again below, or give up
    }

    if (now - g.setAt > GOAL_MAX_AGE_MS) {
      finishGoal(id, "Haube nicht erreichbar, verworfen");
      continue;
    }
    if (!fresh) continue;
    if (goalReached(id, g)) {
      finishGoal(id, "war schon so");
      continue;
    }
    if (id == GOAL_FAN && g.want == 0 && !hoodStateValid) {
      // Power toggles: with an unknown state it could just as well switch on.
      finishGoal(id, "Zustand unbekannt, Power nicht gedrueckt");
      continue;
    }
    if (id == GOAL_NACHLAUF && g.want == 0 && ledReportCount == reportsAtConnect) {
      // No report since the reconnect: the afterrun may be over by now, and
      // Power would switch the hood on.
      finishGoal(id, "Zustand unbekannt, Power nicht gedrueckt");
      continue;
    }
    if (g.tries >= GOAL_MAX_TRIES) {
      finishGoal(id, "nach 2 Versuchen nicht erreicht");
      continue;
    }
    // "Aus" for fan and Nachlauf together: wait for the answer to the first
    // Power, a second one could switch the hood on again.
    if (goalUsesPower(id, g)) {
      const uint8_t other = id == GOAL_FAN ? GOAL_NACHLAUF : GOAL_FAN;
      if (goals[other].active && goals[other].pressedAt != 0 && goalUsesPower(other, goals[other])) continue;
    }
    // One key at a time: after the plain key queue, with the usual spacing.
    if (cmdQueueHead != cmdQueueTail || now - lastCmdSent < CMD_DELAY_MS) return;
    if (g.tries == 0) g.nachlaufAtStart = hood.decoded.nachlauf;
    g.before = goalCurrent(id);
    g.reportsAtPress = ledReportCount;
    g.tries++;
    g.pressedAt = now ? now : 1;
    char name[16];
    snprintf(name, sizeof(name), "Soll %s", GOAL_NAMES[id]);
    sendKey(goalKey(id, g), name);
    lastCmdSent = millis();
    return;  // the answer is judged on a later pass
  }
}

// ============================================================================
// HA MQTT Discovery
// ============================================================================
static const char DISCOVERY_DEVICE[] =
  ",\"avty_t\":\"" MQTT_AVAIL "\""
  ",\"dev\":{\"ids\":[\"berbel_751a\"]"
  ",\"name\":\"Berbel Haube\""
  ",\"mf\":\"Berbel\",\"mdl\":\"Fernbedienung BFB 5 / 751A (ESP32)\"}}";

#define DISC(component, object) "homeassistant/" component "/berbel_751a/" object "/config"

void publishDiscoveryMsg(const char* topic, const char* fields) {
  char buf[768];
  snprintf(buf, sizeof(buf), "{%s%s", fields, DISCOVERY_DEVICE);
  mqtt.publish(topic, buf, true);
  delay(20);
}

// Plain key press without state.
static void publishButton(const char* object, const char* name, const char* cmdTopic,
                          const char* icon, const char* extra = "") {
  char topic[96];
  snprintf(topic, sizeof(topic), "homeassistant/button/berbel_751a/%s/config", object);
  char fields[384];
  snprintf(fields, sizeof(fields),
           "\"name\":\"%s\",\"uniq_id\":\"berbel_751a_%s\",\"cmd_t\":\"%s\",\"ic\":\"%s\"%s",
           name, object, cmdTopic, icon, extra);
  publishDiscoveryMsg(topic, fields);
}

void publishDiscovery() {
  Log.println("[MQTT] Publishing HA discovery...");

  publishDiscoveryMsg(DISC("light", "light_up"),
    "\"name\":\"Oberlicht\","
    "\"uniq_id\":\"berbel_751a_light_up\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"cmd_t\":\"" MQTT_CMD_LIGHT_UP "\","
    "\"stat_val_tpl\":\"{{ value_json.light_up }}\","
    "\"ic\":\"mdi:ceiling-light\"");

  publishDiscoveryMsg(DISC("light", "light_down"),
    "\"name\":\"Unterlicht\","
    "\"uniq_id\":\"berbel_751a_light_down\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"cmd_t\":\"" MQTT_CMD_LIGHT_DOWN "\","
    "\"stat_val_tpl\":\"{{ value_json.light_down }}\","
    "\"ic\":\"mdi:desk-lamp\"");

  publishDiscoveryMsg(DISC("select", "fan"),
    "\"name\":\"L\\u00fcfter\","
    "\"uniq_id\":\"berbel_751a_fan\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.fan_preset }}\","
    "\"cmd_t\":\"" MQTT_CMD_FAN_PRESET "\","
    "\"ops\":[\"Aus\",\"Stufe 1\",\"Stufe 2\",\"Stufe 3\",\"Power\"],"
    "\"ic\":\"mdi:fan\"");

  publishDiscoveryMsg(DISC("switch", "nachlauf"),
    "\"name\":\"Nachlauf\","
    "\"uniq_id\":\"berbel_751a_nachlauf\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.nachlauf }}\","
    "\"cmd_t\":\"" MQTT_CMD_NACHLAUF "\","
    "\"ic\":\"mdi:timer-sand\"");

  publishButton("power", "Ein/Aus", MQTT_CMD_POWER, "mdi:power");
  publishButton("lift_up", "Hochfahren", MQTT_CMD_LIFT_UP, "mdi:arrow-up");
  publishButton("lift_down", "Herunterfahren", MQTT_CMD_LIFT_DOWN, "mdi:arrow-down");
  publishButton("multi", "Multifunktion", MQTT_CMD_MULTI, "mdi:gesture-tap-button");
  publishButton("sync", "Synchronisation", MQTT_CMD_SYNC, "mdi:sync");
  publishButton("recirc", "Umluft", MQTT_CMD_RECIRC, "mdi:air-filter");
  publishButton("pairing", "Kopplungsmodus", MQTT_CMD_PAIRING, "mdi:bluetooth-connect",
                ",\"ent_cat\":\"config\"");
  // Disabled by default: after this the hood must be paired again.
  publishButton("unpair", "Kopplungen l\\u00f6schen", MQTT_CMD_UNPAIR, "mdi:bluetooth-off",
                ",\"ent_cat\":\"config\",\"en\":false");

  publishDiscoveryMsg(DISC("binary_sensor", "ble"),
    "\"name\":\"BLE Verbindung\","
    "\"uniq_id\":\"berbel_751a_ble\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.ble }}\","
    "\"dev_cla\":\"connectivity\","
    "\"ent_cat\":\"diagnostic\"");

  publishDiscoveryMsg(DISC("binary_sensor", "pairing"),
    "\"name\":\"Kopplungsmodus aktiv\","
    "\"uniq_id\":\"berbel_751a_pairing_active\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.pairing }}\","
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:bluetooth-settings\"");

  publishDiscoveryMsg(DISC("sensor", "status_raw"),
    "\"name\":\"Status Raw\","
    "\"uniq_id\":\"berbel_751a_status_raw\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.status_raw }}\","
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:bug\"");

  publishDiscoveryMsg(DISC("sensor", "status_leds"),
    "\"name\":\"Status LEDs\","
    "\"uniq_id\":\"berbel_751a_status_leds\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.status_leds }}\","
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:led-on\"");

  publishDiscoveryMsg(DISC("sensor", "cmd_result"),
    "\"name\":\"Letzter Befehl\","
    "\"uniq_id\":\"berbel_751a_cmd_result\","
    "\"stat_t\":\"" MQTT_STATE "\","
    "\"val_tpl\":\"{{ value_json.cmd_result | default('') }}\","
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:check-circle-outline\"");

  // --- Original remote ---
  publishDiscoveryMsg(DISC("event", "remote_key"),
    "\"name\":\"Fernbedienung Taste\","
    "\"uniq_id\":\"berbel_751a_remote_key\","
    "\"stat_t\":\"" MQTT_REMOTE_KEY "\","
    "\"evt_typ\":[\"ein_aus\",\"stufe_1\",\"stufe_2\",\"stufe_3\",\"power_stufe\","
    "\"synchronisation\",\"umluft\",\"multifunktion\",\"nachlauf\",\"licht_oben\","
    "\"licht_unten\",\"hoch\",\"runter\",\"kombination\",\"andere\"],"
    "\"dev_cla\":\"button\","
    "\"ic\":\"mdi:remote\"");

  publishDiscoveryMsg(DISC("sensor", "remote_battery"),
    "\"name\":\"Fernbedienung Akku\","
    "\"uniq_id\":\"berbel_751a_remote_battery\","
    "\"stat_t\":\"" MQTT_REMOTE_STATE "\","
    "\"val_tpl\":\"{{ value_json.battery }}\","
    "\"unit_of_meas\":\"%\","
    "\"dev_cla\":\"battery\","
    "\"stat_cla\":\"measurement\","
    "\"ent_cat\":\"diagnostic\"");

  publishDiscoveryMsg(DISC("binary_sensor", "remote_conn"),
    "\"name\":\"Fernbedienung verbunden\","
    "\"uniq_id\":\"berbel_751a_remote_conn\","
    "\"stat_t\":\"" MQTT_REMOTE_STATE "\","
    "\"val_tpl\":\"{{ value_json.conn }}\","
    "\"dev_cla\":\"connectivity\","
    "\"ent_cat\":\"diagnostic\"");

  publishButton("remote_pairing", "Fernbedienung koppeln", MQTT_CMD_REMOTE_PAIR,
                "mdi:remote", ",\"ent_cat\":\"config\"");

  publishDiscoveryMsg(DISC("sensor", "log"),
    "\"name\":\"Log\","
    "\"uniq_id\":\"berbel_751a_log\","
    "\"stat_t\":\"" MQTT_LOG "\","
    "\"frc_upd\":true,"
    "\"en\":false,"
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:text-box-outline\"");

  publishDiscoveryMsg(DISC("switch", "remote_log"),
    "\"name\":\"Remote Log\","
    "\"uniq_id\":\"berbel_751a_remote_log\","
    "\"stat_t\":\"" MQTT_LOG_STATE "\","
    "\"cmd_t\":\"" MQTT_CMD_LOG "\","
    "\"ent_cat\":\"diagnostic\","
    "\"ic\":\"mdi:text-box-search-outline\"");

  Log.println("[MQTT] Discovery published!");
}

// ============================================================================
// Restore hood state from the retained MQTT state
// ============================================================================
void restoreStateFromMqtt(const char* json) {
  char val[LED_REPORT_LEN * 3 + 1];
  uint8_t leds[LED_REPORT_LEN];
  mqtt.unsubscribe(MQTT_STATE);
  if (jsonGetValue(json, "status_raw", val, sizeof(val)) && parseHex(val, leds, LED_REPORT_LEN)) {
    applyLedReport(leds);
    Log.printf("[MQTT] State restored from status_raw %s\n", val);
  }
}

// ============================================================================
// MQTT Command Callback
// ============================================================================
// ON/OFF payload of a light or switch as a target state; false if neither.
static bool parseOnOff(const char* msg, const char* what, uint8_t* on) {
  if (strcmp(msg, "ON") != 0 && strcmp(msg, "OFF") != 0) {
    Log.printf("[MQTT] %s: ignoring '%s', expected ON or OFF\n", what, msg);
    return false;
  }
  *on = strcmp(msg, "ON") == 0;
  return true;
}

static bool isButtonTopic(const String& t) {
  return t == MQTT_CMD_POWER || t == MQTT_CMD_LIFT_UP || t == MQTT_CMD_LIFT_DOWN ||
         t == MQTT_CMD_MULTI || t == MQTT_CMD_SYNC || t == MQTT_CMD_RECIRC ||
         t == MQTT_CMD_PAIRING || t == MQTT_CMD_UNPAIR;
}

void mqttCallback(char* rawTopic, byte* payload, unsigned int length) {
  char msg[384];
  unsigned int copyLen = length < sizeof(msg) - 1 ? length : sizeof(msg) - 1;
  memcpy(msg, payload, copyLen);
  msg[copyLen] = '\0';
  // The topic points into PubSubClient's buffer, which a publish from in here
  // overwrites. Keep a copy.
  char topic[128];
  strncpy(topic, rawTopic, sizeof(topic) - 1);
  topic[sizeof(topic) - 1] = '\0';

  Log.printf("[MQTT] %s = %s\n", topic, msg);

  String t(topic);

  if (t == MQTT_STATE) {
    if (!hoodStateValid) restoreStateFromMqtt(msg);
    return;
  }

  if (t == MQTT_LOG_STATE) {
    if (!logStateRestored) {
      stopLogStateRestore();
      setRemoteLog(strcmp(msg, "ON") == 0);
      Log.printf("[LOG] Remote logging restored: %s\n", remoteLogEnabled ? "on" : "off");
    }
    return;
  }

  // Commands that arrive in a burst right after (re)connecting to the broker
  // are clicks made while the ESP32 was offline. Firing them late moved the
  // lift unexpectedly, so they are dropped.
  if (t.startsWith(MQTT_BASE "/") && (t.endsWith("/set") || t == MQTT_CMD_DEBUG) &&
      millis() - mqttConnectedAt < MQTT_STALE_CMD_MS) {
    if (length > 0) Log.printf("[MQTT] Verworfen (kam beim Verbinden, veraltet): %s = %s\n", topic, msg);
    return;
  }

  // The same command again within a few seconds is a copy, not a click: on
  // this broker something republishes every command (retained) about 7 s
  // later, which pressed the lift keys twice.
  if (t.startsWith(MQTT_BASE "/") && (t.endsWith("/set") || t == MQTT_CMD_DEBUG)) {
    static String lastTopic, lastMsg;
    static unsigned long lastAt = 0;
    if (t == lastTopic && lastMsg == msg && millis() - lastAt < MQTT_DUPLICATE_MS) {
      Log.printf("[MQTT] Duplikat ignoriert: %s = %s\n", topic, msg);
      return;
    }
    lastTopic = t;
    lastMsg = msg;
    lastAt = millis();

    // Overwrite the command on the broker so its retained copy cannot fire
    // again on the next reconnect. The empty (or "NaN") echo is ignored below.
    if (length > 0) mqtt.publish(topic, "", true);
  }

  // Lights, Nachlauf and fan are target states: processGoals() presses the key
  // only if the hood is not there already and checks the result.
  uint8_t on = 0;
  if (t == MQTT_CMD_LIGHT_UP) {
    if (parseOnOff(msg, "Oberlicht", &on)) setGoal(GOAL_LIGHT_UP, on);
  }
  else if (t == MQTT_CMD_LIGHT_DOWN) {
    if (parseOnOff(msg, "Unterlicht", &on)) setGoal(GOAL_LIGHT_DOWN, on);
  }
  else if (t == MQTT_CMD_NACHLAUF) {
    if (parseOnOff(msg, "Nachlauf", &on)) setGoal(GOAL_NACHLAUF, on);
  }
  else if (t == MQTT_CMD_FAN_PRESET) {
    if (strcmp(msg, "Aus") != 0 && fanPresetToSpeed(msg) == 0) {
      Log.printf("[MQTT] Fan: ignoring unknown preset '%s'\n", msg);
      return;
    }
    setGoal(GOAL_FAN, fanPresetToSpeed(msg));
  }
  // Button topics only act on Home Assistant's "PRESS". Anything else, e.g. an
  // empty or stale retained message delivered on subscribe, must never press a
  // key: it would fire as soon as the hood connects.
  else if (isButtonTopic(t) && strcmp(msg, "PRESS") != 0) {
    Log.printf("[MQTT] Ignoring '%s' on %s, expected PRESS\n", msg, topic);
  }
  else if (t == MQTT_CMD_POWER) {
    cancelGoal(GOAL_FAN, "Ein/Aus gedrueckt");
    queueButton(KEY_POWER, "Power");
  }
  else if (t == MQTT_CMD_LIFT_UP)   queueButton(KEY_LIFT_UP, "Lift hoch");
  else if (t == MQTT_CMD_LIFT_DOWN) queueButton(KEY_LIFT_DOWN, "Lift runter");
  else if (t == MQTT_CMD_MULTI)     queueButton(KEY_MULTI, "Multi");
  else if (t == MQTT_CMD_SYNC)      queueButton(KEY_SYNC, "Sync");
  else if (t == MQTT_CMD_RECIRC)    queueButton(KEY_RECIRC, "Umluft");
  else if (t == MQTT_CMD_PAIRING) {
    enterPairingMode();
    publishState();
  }
  else if (t == MQTT_CMD_UNPAIR) {
    deleteHoodBonds("");
  }
  else if (t == MQTT_CMD_REMOTE_PAIR) {
    rlink::startPairing();
  }
  else if (t == "homeassistant/status" && strcmp(msg, "online") == 0) {
    Log.println("[MQTT] HA restarted, re-publishing discovery...");
    publishDiscovery();
    publishState();
  }
  else if (t == MQTT_CMD_LOG) {
    stopLogStateRestore();
    setRemoteLog(strcmp(msg, "ON") == 0);
    Log.printf("[LOG] Remote logging %s\n", remoteLogEnabled ? "enabled" : "disabled");
  }
  // Raw key code, e.g. "3A" or "3A:2000" (hold 2000 ms). Any code 01-FF.
  else if (t == MQTT_CMD_DEBUG) {
    uint8_t code = 0;
    uint16_t hold = BTN_HOLD_MS;
    if (!parseDebugCommand(msg, BTN_HOLD_MAX_MS, &code, &hold)) {
      Log.printf("[DBG] Ignored '%s': expected a code 01-FF, optionally :1-%d\n",
                 msg, BTN_HOLD_MAX_MS);
      return;
    }
    char name[16];
    snprintf(name, sizeof(name), "Debug 0x%02X", code);
    queueButton(code, name, hold);
  }
}

// ============================================================================
// WiFi Setup
// ============================================================================
// WiFi credentials: compiled-in defaults (config.h), overridden by NVS (web UI).
static char wifiSsid[33] = WIFI_SSID;
static char wifiPass[64] = WIFI_PASS;

static void loadWifiConfig() {
  strlcpy(wifiSsid, prefs.getString("wifissid", WIFI_SSID).c_str(), sizeof(wifiSsid));
  strlcpy(wifiPass, prefs.getString("wifipass", WIFI_PASS).c_str(), sizeof(wifiPass));
}

// Setup hotspot: open AP + captive-portal DNS, only while the station is not connected.
static DNSServer dnsServer;
static bool apActive = false;
static bool wifiEverConnected = false;
static unsigned long restartAt = 0;  // 0 = none; loop() restarts when reached
static bool factoryResetDone = false;  // BOOT held 10 s; restart once released

static void startAp() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_NAME);
  // WIFI_PS_NONE is not allowed while BLE runs (abort "Should enable WiFi
  // modem sleep"), so use the lightest power save instead.
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  dnsServer.start(53, "*", WiFi.softAPIP());
  apActive = true;
  Log.printf("[WiFi] Setup-Hotspot \"%s\" aktiv (%s)\n", AP_NAME, WiFi.softAPIP().toString().c_str());
}

static void stopAp() {
  if (!apActive) return;
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_ps(WIFI_PS_MAX_MODEM);
  apActive = false;
  Log.println("[WiFi] Setup-Hotspot aus");
}

static void scheduleRestart() {
  restartAt = millis() + 1000;
  if (restartAt == 0) restartAt = 1;
}

static void factoryReset() {
  Log.println("[SYS] Werksreset");
  prefs.clear();
  Preferences fb;
  fb.begin("fbridge", false);
  fb.clear();
  fb.end();
  NimBLEDevice::deleteAllBonds();
}

void setupWiFi() {
  loadWifiConfig();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  if (wifiSsid[0]) {
    Log.printf("[WiFi] Connecting to %s...\n", wifiSsid);
    WiFi.begin(wifiSsid, wifiPass);
  } else {
    Log.println("[WiFi] Keine SSID konfiguriert");
  }
  esp_wifi_set_ps(WIFI_PS_MAX_MODEM);  // WiFi listens less often, more airtime for BLE

  int attempts = 0;
  while (wifiSsid[0] && WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Log.print(".");
    attempts++;
  }

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.onStart([]() {
    Log.println("[OTA] Update starting, switching to WiFi priority...");
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
  });
  ArduinoOTA.onEnd([]() {
    Log.println("\n[OTA] Update complete, restoring BLE priority...");
    esp_coex_preference_set(ESP_COEX_PREFER_BT);
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    Serial.printf("[OTA] %u%%\r", progress * 100 / total);
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Log.printf("[OTA] Error %u\n", error);
  });

  if (WiFi.status() == WL_CONNECTED) {
    Log.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
    ArduinoOTA.begin();
    otaReady = true;
    Log.println("[OTA] Ready");
  } else {
    Log.println("\n[WiFi] Connection failed, will retry in loop");
  }
}

// ============================================================================
// WiFi pause during pairing
// ============================================================================
// The hood connects with a 500 ms supervision timeout. While WiFi shares the
// radio the ESP32 misses enough connection events to lose the link before
// pairing completes, so WiFi is switched off for the pairing mode.
// `announce` (pairing mode) switches WiFi off and marks the device unavailable
// in Home Assistant. A short pause while a connection is set up only leaves the
// access point: switching WiFi off can block for seconds, longer than the link
// survives.
void pauseWiFi(bool announce) {
  if (!wifiStarted) return;
  Log.println(announce ? "[WiFi] Pausiert fuer den Kopplungsmodus"
                       : "[WiFi] Kurz getrennt fuer den Verbindungsaufbau");
  if (mqtt.connected()) {
    publishPendingLogs();
    if (announce) mqtt.publish(MQTT_AVAIL, "offline", true);
    mqtt.disconnect();
    wifiClient.stop();
  }
  if (!announce) {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    wifiStarted = false;
    return;
  }
  if (otaReady) {
    ArduinoOTA.end();
    otaReady = false;
  }
  if (apActive) {
    dnsServer.stop();
    apActive = false;
  }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  wifiStarted = false;
}

void resumeWiFi() {
  Log.println("[WiFi] Wieder an");
  WiFi.setAutoReconnect(true);
  if (WiFi.getMode() == WIFI_OFF) {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(HOSTNAME);
  }
  if (wifiSsid[0]) WiFi.begin(wifiSsid, wifiPass);
  esp_wifi_set_ps(apActive ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM);
  lastMqttReconnect = 0;
  wifiStarted = true;  // loop() starts OTA and MQTT once connected
}

// ============================================================================
// MQTT Reconnect
// ============================================================================
// Broker settings: compiled-in defaults (config.h), overridden by NVS (web UI).
// PubSubClient keeps the host pointer, so the buffers must stay alive.
static char mqHost[64] = MQTT_HOST;
static uint16_t mqPort = MQTT_PORT;
static char mqUser[48] = MQTT_USER;
static char mqPass[64] = MQTT_PASS;

static void loadMqttConfig() {
  strlcpy(mqHost, prefs.getString("mqhost", MQTT_HOST).c_str(), sizeof(mqHost));
  mqPort = prefs.getUShort("mqport", MQTT_PORT);
  strlcpy(mqUser, prefs.getString("mquser", MQTT_USER).c_str(), sizeof(mqUser));
  strlcpy(mqPass, prefs.getString("mqpass", MQTT_PASS).c_str(), sizeof(mqPass));
}

void mqttReconnect() {
  if (!mqttEnabled) return;
  if (!mqHost[0]) return;  // no broker set up yet (web UI: Einstellungen > MQTT)
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqtt.connected()) return;

  unsigned long now = millis();
  if (now - lastMqttReconnect < 5000) return;
  lastMqttReconnect = now;

  Log.printf("[MQTT] Connecting to %s:%u...\n", mqHost, mqPort);

  if (mqtt.connect(HOSTNAME, mqUser[0] ? mqUser : nullptr, mqUser[0] ? mqPass : nullptr,
                   MQTT_AVAIL, 0, true, "offline")) {
    Log.println("[MQTT] Connected!");
    mqttConnectedAt = millis();
    mqtt.publish(MQTT_AVAIL, "online", true);

    const char* topics[] = {
      MQTT_CMD_LIGHT_UP, MQTT_CMD_LIGHT_DOWN, MQTT_CMD_FAN_PRESET, MQTT_CMD_NACHLAUF,
      MQTT_CMD_POWER, MQTT_CMD_LIFT_UP, MQTT_CMD_LIFT_DOWN, MQTT_CMD_MULTI,
      MQTT_CMD_SYNC, MQTT_CMD_RECIRC, MQTT_CMD_PAIRING, MQTT_CMD_UNPAIR,
      MQTT_CMD_DEBUG, MQTT_CMD_LOG, MQTT_CMD_REMOTE_PAIR, "homeassistant/status",
    };
    for (const char* topic : topics) mqtt.subscribe(topic);

    if (!logStateRestored) mqtt.subscribe(MQTT_LOG_STATE);
    if (!hoodStateValid) {
      mqtt.subscribe(MQTT_STATE);
      Log.println("[MQTT] Subscribed to state topic for restore...");
    }

    publishDiscovery();
    publishState();
    publishRemoteState(true);
  } else {
    Log.printf("[MQTT] Failed, rc=%d\n", mqtt.state());
  }
}

// ============================================================================
// BLE Setup
// ============================================================================
// The ESP32 derives its BT address as base MAC + 2 (last byte only), so the
// base is set two below the wanted address.
static void setBleAddress() {
  const uint8_t oui[3] = {BLE_MAC_OUI};
  uint8_t bt[6] = {oui[0], oui[1], oui[2], 0, 0, 0};
#ifdef BLE_MAC_SUFFIX
  const uint8_t suffix[3] = {BLE_MAC_SUFFIX};
  memcpy(bt + 3, suffix, 3);
#else
  uint8_t factory[6];
  esp_efuse_mac_get_default(factory);
  memcpy(bt + 3, factory + 3, 3);
#endif
  // Never the address of the original remote.
  if (bt[0] == 0xF0 && bt[1] == 0x45 && bt[2] == 0xDA &&
      bt[3] == 0xA9 && bt[4] == 0x99 && bt[5] == 0x91) {
    bt[5] ^= 0x01;
  }

  uint8_t base[6];
  memcpy(base, bt, 6);
  base[5] = (uint8_t)(bt[5] - 2);
  esp_err_t err = esp_base_mac_addr_set(base);
  Log.printf("[MAC] BLE-Adresse %02X:%02X:%02X:%02X:%02X:%02X (TI-OUI)%s\n",
             bt[0], bt[1], bt[2], bt[3], bt[4], bt[5], err == ESP_OK ? "" : " - setzen fehlgeschlagen!");
}

static void checkHandle(const char* what, uint16_t actual, uint16_t expected) {
  if (actual == expected) {
    Log.printf("[GATT] %s: handle 0x%02X (wie 751A)\n", what, actual);
  } else {
    Log.printf("[GATT] WARNUNG %s: handle 0x%02X, die 751A hat 0x%02X\n", what, actual, expected);
  }
}

// TX power before -> after per use, kept for /api/state (the web log ring is
// too short to still hold the boot lines).
static char txPowerInfo[128] = "";

static void setupBle() {
  setBleAddress();

  Log.println("[BLE] Initializing NimBLE...");
  NimBLEDevice::init(DEVICE_NAME);
  // The controller keeps one TX power per use; DEFAULT alone does not reliably
  // cover advertising and the connection, so set each one and log what the
  // controller reports back.
  static const struct { esp_ble_power_type_t type; const char* name; } txTypes[] = {
    {ESP_BLE_PWR_TYPE_DEFAULT, "default"}, {ESP_BLE_PWR_TYPE_ADV, "adv"},
    {ESP_BLE_PWR_TYPE_SCAN, "scan"},       {ESP_BLE_PWR_TYPE_CONN_HDL0, "conn0"},
    {ESP_BLE_PWR_TYPE_CONN_HDL1, "conn1"},
  };
  for (const auto& t : txTypes) {
    int before = NimBLEDevice::getPower(t.type);
    NimBLEDevice::setPower(ESP_PWR_LVL_P9, t.type);
    int after = NimBLEDevice::getPower(t.type);
    Log.printf("[BLE] TX power %s: %d dBm -> %d dBm\n", t.name, before, after);
    size_t n = strlen(txPowerInfo);
    snprintf(txPowerInfo + n, sizeof(txPowerInfo) - n, "%s%s %d->%d", n ? ", " : "",
             t.name, before, after);
  }

  // Security: Legacy Pairing, Just Works, bonding, LTK only (no IRK)
  NimBLEDevice::setSecurityAuth(true, false, false);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC);

  // Attribute values
  memcpy(pnpIdValue, PNP_ID, sizeof(pnpIdValue));
  memcpy(batteryRefValue, BATTERY_REPORT_REF, sizeof(batteryRefValue));
  memcpy(hidInfoValue, HID_INFO, sizeof(hidInfoValue));
  memcpy(reportMapValue, REPORT_MAP, sizeof(reportMapValue));

  // GATT table: GAP (0x1800) and GATT (0x1801) from NimBLE, then ours.
  int rc = ble_gatts_reset();
  if (rc == 0) {
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(DEVICE_NAME);
    ble_svc_gap_device_appearance_set(APPEARANCE);
    rc = ble_gatts_count_cfg(gattSvcs);
  }
  if (rc == 0) rc = ble_gatts_add_svcs(gattSvcs);
  if (rc == 0) rc = ble_gatts_start();
  if (rc != 0) {
    Log.printf("[GATT] Registering services failed, rc=%d - restarting\n", rc);
    delay(2000);
    ESP.restart();
  }

  Log.printf("[BLE] Adresse %s, TX power %d dBm, %d Kopplung(en) gespeichert\n",
             NimBLEDevice::getAddress().toString().c_str(), NimBLEDevice::getPower(),
             NimBLEDevice::getNumBonds());
  checkHandle("Battery Level", batteryValHandle, EXPECTED_BATTERY_HANDLE);
  checkHandle("Report Map", reportMapValHandle, EXPECTED_REPORT_MAP_HANDLE);
  checkHandle("Input-Report ID 2", keyInValHandle, EXPECTED_KEY_IN_HANDLE);
  checkHandle("Output-Report ID 2", ledOutValHandle, EXPECTED_LED_OUT_HANDLE);
  checkHandle("Output-Report ID 0x0F", vendorOutValHandle, EXPECTED_VENDOR_OUT_HANDLE);

  rlink::setup(Log, hood.leds, forwardRemoteKey);

  // No automatic pairing mode without a bond: it switches WiFi off for 2 min,
  // so the page would be unreachable right after setup. Pairing is started
  // from the page, Home Assistant or the BOOT button.
  if (hoodBonds(nullptr, 0) == 0) {
    Log.println("[BLE] Keine Kopplung gespeichert - Kopplung ueber die Weboberflaeche starten");
  }
  startAdvertising();
}

// ============================================================================
// Web interface (test page, independent of MQTT)
// ============================================================================
static void jsonEscape(String& out, const char* s) {
  out += '"';
  for (; *s; s++) {
    char c = *s;
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
    else out += c;
  }
  out += '"';
}

// Why the ESP32 last restarted: a brownout (supply voltage dip) or a crash
// would show up here, a clean power-on or software reset would not.
static const char* resetReasonText() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "Einschalten";
    case ESP_RST_EXT:       return "Reset-Taste";
    case ESP_RST_SW:        return "Software-Reset";
    case ESP_RST_PANIC:     return "ABSTURZ (Panic)";
    case ESP_RST_INT_WDT:   return "ABSTURZ (Interrupt-Watchdog)";
    case ESP_RST_TASK_WDT:  return "ABSTURZ (Task-Watchdog)";
    case ESP_RST_WDT:       return "ABSTURZ (Watchdog)";
    case ESP_RST_DEEPSLEEP: return "Deep Sleep";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (Spannungseinbruch)";
    default:                return "unbekannt";
  }
}

static void webState() {
  const DecodedLeds& d = hood.decoded;
  int8_t rssi = 0;
  if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_conn_rssi(hoodConnHandle, &rssi);
  }
  char raw[LED_REPORT_LEN * 3];
  formatHex(hood.leds, LED_REPORT_LEN, raw, sizeof(raw));
  String j;
  j.reserve(512);
  j += "{\"ble\":"; j += deviceConnected ? "true" : "false";
  j += ",\"rssi\":"; j += rssi;
  j += ",\"pairing\":"; j += pairingMode ? "true" : "false";
  j += ",\"bonds\":"; j += hoodBonds(nullptr, 0);
  j += ",\"valid\":"; j += hoodStateValid ? "true" : "false";
  j += ",\"raw\":"; jsonEscape(j, hoodStateValid ? raw : "");
  j += ",\"leds\":[";
  for (uint8_t i = 0; i < LED_COUNT; i++) {
    if (i) j += ',';
    j += hoodStateValid ? ledField(hood.leds, i) : 0;
  }
  j += "],\"fan\":"; jsonEscape(j, fanPresetName(d.fanSpeed));
  j += ",\"light_up\":"; j += d.lightUp ? "true" : "false";
  j += ",\"light_down\":"; j += d.lightDown ? "true" : "false";
  j += ",\"nachlauf\":"; j += d.nachlauf ? "true" : "false";
  j += ",\"lift\":"; jsonEscape(j, liftState(d));
  j += ",\"queue\":"; j += (cmdQueueHead - cmdQueueTail + CMD_QUEUE_SIZE) % CMD_QUEUE_SIZE;
  j += ",\"cmd_result\":"; jsonEscape(j, lastCmdResult);
  j += ",\"mqtt_enabled\":"; j += mqttEnabled ? "true" : "false";
  j += ",\"mqtt\":"; j += mqtt.connected() ? "true" : "false";
  j += ",\"mq_host\":"; jsonEscape(j, mqHost);
  j += ",\"mq_port\":"; j += mqPort;
  j += ",\"mq_user\":"; jsonEscape(j, mqUser);
  j += ",\"wifi_ssid\":"; jsonEscape(j, wifiSsid);
  j += ",\"ap\":"; j += apActive ? "true" : "false";
  j += ",\"version\":"; jsonEscape(j, FW_VERSION);
  j += ",\"wifi_rssi\":"; j += WiFi.RSSI();
  j += ",\"ip\":"; jsonEscape(j, WiFi.localIP().toString().c_str());
  j += ",\"uptime\":"; j += millis() / 1000;
  j += ",\"reset\":"; jsonEscape(j, resetReasonText());
  j += ",\"heap\":"; j += esp_get_free_heap_size();
  j += ",\"advmode\":"; j += advMode;
  j += ",\"keepalive_mode\":"; j += keepAliveMode;
  j += ",\"keepalive\":"; j += keepAliveCount;
  j += ",\"txpower\":"; jsonEscape(j, txPowerInfo);
  j += ",\"drops\":"; j += dropCount;
  j += ",\"drop_log\":[";
  {
    uint16_t n = dropCount < DROP_RING ? dropCount : DROP_RING;
    for (uint16_t i = 0; i < n; i++) {
      // [uptime s, code, link s, silence s, BLE RSSI, BLE RSSI min, WiFi RSSI,
      //  s since last TX, "LED report"]
      const DropRec& r = dropRing[(dropCount - n + i) % DROP_RING];
      char rec[112];
      snprintf(rec, sizeof(rec), "%s[%lu,\"0x%02X\",%lu,%lu,%d,%d,%d,%lu,\"%02X %02X %02X\"]",
               i ? "," : "", (unsigned long)r.at, r.code, (unsigned long)r.linkS,
               (unsigned long)r.silenceS, r.bleRssi, r.bleRssiMin, r.wifiRssi,
               (unsigned long)r.txS, r.leds[0], r.leds[1], r.leds[2]);
      j += rec;
    }
  }
  j += "]";
  if (dropCount > 0) {
    char hci[16];
    snprintf(hci, sizeof(hci), "0x%02X", dropReason - BLE_HS_ERR_HCI_BASE);
    j += ",\"drop_code\":"; jsonEscape(j, hci);
    j += ",\"drop_text\":"; jsonEscape(j, hciReasonName(dropReason - BLE_HS_ERR_HCI_BASE));
    j += ",\"drop_ago\":"; j += (millis() - dropAt) / 1000;
    j += ",\"drop_link\":"; j += dropLinkMs / 1000;
    j += ",\"drop_silence\":"; j += dropSilenceMs / 1000;
  }
  j += ",\"reconn_log\":[";
  {
    // [uptime s, ms until the hood was back, advertising mode, via quick call]
    uint16_t n = reconnCount < RECONN_RING ? reconnCount : RECONN_RING;
    for (uint16_t i = 0; i < n; i++) {
      const ReconnRec& r = reconnRing[(reconnCount - n + i) % RECONN_RING];
      char rec[48];
      snprintf(rec, sizeof(rec), "%s[%lu,%lu,%u,%s]", i ? "," : "", (unsigned long)r.at,
               (unsigned long)r.gapMs, r.mode, r.burst ? "true" : "false");
      j += rec;
    }
  }
  j += "]";
  rlink::appendJson(j);
  j += "}";
  web.send(200, "application/json", j);
}

static void webLog() {
  uint32_t since = web.hasArg("since") ? strtoul(web.arg("since").c_str(), nullptr, 10) : 0;
  uint32_t seq = webLogSeq;
  if (since > seq) since = 0;  // ESP32 rebooted since the page last asked
  if (seq - since > WEB_LOG_LINES) since = seq - WEB_LOG_LINES;
  String j;
  j.reserve(4096);
  j += "{\"seq\":"; j += seq; j += ",\"lines\":[";
  char line[WEB_LOG_LEN];
  for (uint32_t i = since; i < seq; i++) {
    portENTER_CRITICAL(&logMux);
    memcpy(line, webLogLines[i % WEB_LOG_LINES], WEB_LOG_LEN);
    portEXIT_CRITICAL(&logMux);
    line[WEB_LOG_LEN - 1] = '\0';
    if (i != since) j += ',';
    jsonEscape(j, line);
  }
  j += "]}";
  web.send(200, "application/json", j);
}

static void webKey() {
  long code = web.hasArg("c") ? strtol(web.arg("c").c_str(), nullptr, 16) : 0;
  long hold = web.hasArg("hold") ? web.arg("hold").toInt() : BTN_HOLD_MS;
  if (code < 1 || code > 0xFF || hold < 1 || hold > BTN_HOLD_MAX_MS) {
    web.send(400, "text/plain", "Ungueltiger Code oder Haltezeit");
    return;
  }
  if (!deviceConnected) {
    web.send(409, "text/plain", "Haube nicht verbunden - nichts gesendet");
    return;
  }
  char name[16];
  snprintf(name, sizeof(name), "Web 0x%02lX", code);
  queueButton((uint8_t)code, name, (uint16_t)hold);
  char reply[48];
  snprintf(reply, sizeof(reply), "Taste 0x%02lX gesendet (%ld ms)", code, hold);
  web.send(200, "text/plain", reply);
}

static void setMqttEnabled(bool on) {
  mqttEnabled = on;
  prefs.putBool("mqtt", on);
  Log.printf("[MQTT] %s ueber die Weboberflaeche\n", on ? "Eingeschaltet" : "Abgeschaltet");
  if (!on && mqtt.connected()) {
    mqtt.publish(MQTT_AVAIL, "offline", true);
    mqtt.disconnect();
  }
  if (on) lastMqttReconnect = 0;
}

static void setupWeb() {
  web.on("/", HTTP_GET, []() { web.send_P(200, "text/html", INDEX_HTML); });
  web.on("/api/state", HTTP_GET, webState);
  web.on("/api/log", HTTP_GET, webLog);
  web.on("/api/key", HTTP_POST, webKey);
  web.on("/api/pairing", HTTP_POST, []() {
    enterPairingMode();
    web.send(200, "text/plain", "Kopplungsmodus fuer 2 Minuten - WLAN pausiert, Seite ist so lange nicht erreichbar");
  });
  web.on("/api/unpair", HTTP_POST, []() {
    deleteHoodBonds(" (Web)");
    web.send(200, "text/plain", "Kopplung geloescht");
  });
  // Original remote (remote_link.cpp): ?pair=1 | ?unpair=1 | ?on=0/1 |
  // ?mode=0/1&win=<ms>&itvl=<ms>
  web.on("/api/fb", HTTP_POST, []() {
    if (web.hasArg("pair")) {
      rlink::startPairing();
      web.send(200, "text/plain", "Suche 2 min - jetzt an der Fernbedienung \"1\" + \"P\" > 3 s halten");
    } else if (web.hasArg("unpair")) {
      rlink::unpair();
      web.send(200, "text/plain", "Kopplung der Fernbedienung geloescht");
    } else if (web.hasArg("on")) {
      rlink::setEnabled(web.arg("on") == "1");
      web.send(200, "text/plain", rlink::enabled() ? "Fernbedienungs-Link an" : "Fernbedienungs-Link aus");
    } else if (web.hasArg("mode")) {
      long m = web.arg("mode").toInt();
      long win = web.hasArg("win") ? web.arg("win").toInt() : 30;
      long itvl = web.hasArg("itvl") ? web.arg("itvl").toInt() : 150;
      if (m < 0 || m > 1 || win < 3 || itvl < win || itvl > 10000) {
        web.send(400, "text/plain", "Modus 0/1, Fenster >= 3 ms, Intervall >= Fenster, <= 10000 ms");
        return;
      }
      rlink::setScan((uint8_t)m, (uint16_t)win, (uint16_t)itvl);
      web.send(200, "text/plain", "Scan-Einstellung gesetzt");
    } else {
      web.send(400, "text/plain", "pair, unpair, on oder mode angeben");
    }
  });
  web.on("/api/keepalive", HTTP_POST, []() {
    // ?mode=0|1|2, or the older ?on=0|1
    long m = web.hasArg("mode") ? web.arg("mode").toInt() : (web.arg("on") == "1" ? 1 : 0);
    if (m < 0 || m > 2) {
      web.send(400, "text/plain", "Modus 0-2");
      return;
    }
    keepAliveMode = (uint8_t)m;
    Log.printf("[BLE] Keep-Alive-Modus %ld (Web)\n", m);
    web.send(200, "text/plain", "Keep-Alive-Modus gesetzt");
  });
  web.on("/api/advmode", HTTP_POST, []() {
    long m = web.arg("m").toInt();
    if (m < 0 || m > 4) {
      web.send(400, "text/plain", "Modus 0-4");
      return;
    }
    advMode = (uint8_t)m;
    prefs.putUChar("advmode", (uint8_t)m);
    lastAdvCheck = 0;
    Log.printf("[BLE] Advertising-Modus %ld (Web)\n", m);
    web.send(200, "text/plain", "Advertising-Modus gesetzt");
  });
  // Test: close the link to the hood, to measure how fast it comes back.
  web.on("/api/drop", HTTP_POST, []() {
    if (!deviceConnected || hoodConnHandle == BLE_HS_CONN_HANDLE_NONE) {
      web.send(409, "text/plain", "Haube nicht verbunden");
      return;
    }
    Log.printf("[BLE] Test: trenne die Haube (Advertising-Modus %u)\n", advMode);
    ble_gap_terminate(hoodConnHandle, BLE_ERR_REM_USER_CONN_TERM);
    web.send(200, "text/plain", "Haube getrennt - Wiederverbindung wird gemessen");
  });
  // ?host=&port=&user=[&pass=]  (pass left out = keep the stored one)
  web.on("/api/mqttcfg", HTTP_POST, []() {
    String host = web.arg("host");
    host.trim();
    long port = web.arg("port").toInt();
    if (host.length() == 0 || host.length() >= sizeof(mqHost) || port < 1 || port > 65535 ||
        web.arg("user").length() >= sizeof(mqUser) || web.arg("pass").length() >= sizeof(mqPass)) {
      web.send(400, "text/plain", "Host (max 63 Zeichen) und Port 1-65535 angeben");
      return;
    }
    prefs.putString("mqhost", host);
    prefs.putUShort("mqport", (uint16_t)port);
    prefs.putString("mquser", web.arg("user"));
    if (web.hasArg("pass")) prefs.putString("mqpass", web.arg("pass"));
    if (mqtt.connected()) {
      mqtt.publish(MQTT_AVAIL, "offline", true);
      mqtt.disconnect();
    }
    loadMqttConfig();
    mqtt.setServer(mqHost, mqPort);
    lastMqttReconnect = 0;
    Log.printf("[MQTT] Broker %s:%u (Web)\n", mqHost, mqPort);
    web.send(200, "text/plain", "Broker gespeichert - verbinde neu");
  });
  web.on("/api/mqtt", HTTP_POST, []() {
    setMqttEnabled(web.arg("on") == "1");
    web.send(200, "text/plain", mqttEnabled ? "MQTT eingeschaltet" : "MQTT abgeschaltet");
  });
  // ?ssid=&pass=  (pass left out = keep the stored one)
  web.on("/api/wifi", HTTP_POST, []() {
    String ssid = web.arg("ssid");
    size_t pl = web.arg("pass").length();
    if (ssid.length() < 1 || ssid.length() > 32 || (web.hasArg("pass") && pl != 0 && (pl < 8 || pl > 63))) {
      web.send(400, "text/plain", "SSID 1-32 Zeichen, Passwort leer oder 8-63 Zeichen");
      return;
    }
    prefs.putString("wifissid", ssid);
    if (web.hasArg("pass")) prefs.putString("wifipass", web.arg("pass"));
    Log.printf("[WiFi] SSID \"%s\" gespeichert (Web)\n", ssid.c_str());
    web.send(200, "text/plain", "WLAN gespeichert - Neustart");
    scheduleRestart();
  });
  web.on("/api/reset", HTTP_POST, []() {
    web.send(200, "text/plain", "Werksreset - Neustart");
    factoryReset();
    scheduleRestart();
  });
  // Firmware upload (multipart, field "fw")
  web.on("/api/update", HTTP_POST, []() {
    if (Update.hasError()) {
      esp_coex_preference_set(ESP_COEX_PREFER_BT);
      web.send(500, "text/plain", String("Update fehlgeschlagen: ") + Update.errorString());
    } else {
      web.send(200, "text/plain", "Update ok - Neustart");
      scheduleRestart();
    }
  }, []() {
    HTTPUpload& up = web.upload();
    if (up.status == UPLOAD_FILE_START) {
      Log.printf("[OTA] Web-Update: %s\n", up.filename.c_str());
      esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
      Update.begin(UPDATE_SIZE_UNKNOWN);
    } else if (up.status == UPLOAD_FILE_WRITE) {
      if (Update.write(up.buf, up.currentSize) != up.currentSize) {
        Log.printf("[OTA] Schreibfehler: %s\n", Update.errorString());
      }
    } else if (up.status == UPLOAD_FILE_END) {
      if (Update.end(true)) Log.printf("[OTA] Web-Update fertig (%u Bytes)\n", (unsigned)up.totalSize);
      else Log.printf("[OTA] Fehler: %s\n", Update.errorString());
    } else if (up.status == UPLOAD_FILE_ABORTED) {
      Update.abort();
      esp_coex_preference_set(ESP_COEX_PREFER_BT);
      Log.println("[OTA] Web-Update abgebrochen");
    }
  });
  web.onNotFound([]() {
    if (apActive) {  // captive portal: send everything to the setup page
      web.sendHeader("Location", "http://192.168.4.1/", true);
      web.send(302, "text/plain", "");
    } else {
      web.send(404, "text/plain", "Nicht gefunden");
    }
  });
  web.begin();
  Log.println("[WEB] Weboberflaeche auf Port 80");
}

// ============================================================================
// Setup
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);
  pinMode(PAIRING_BUTTON_PIN, INPUT_PULLUP);

  Log.println("\n============================================");
  Log.println("  BERBEL 751A REMOTE - HA Bridge (NimBLE)");
  Log.println("============================================\n");
  Log.printf("[SYS] Letzter Neustart: %s\n", resetReasonText());

  // BLE first: the MAC must be set before the controller starts.
  setupBle();

  prefs.begin("berbel751a", false);  // NVS is initialised by NimBLE
  mqttEnabled = prefs.getBool("mqtt", true);  if (!mqttEnabled) Log.println("[MQTT] Abgeschaltet (Weboberflaeche)");
  advMode = prefs.getUChar("advmode", 4);
  if (advMode > 4) advMode = 0;
  if (advMode != 0) {
    Log.printf("[BLE] Advertising-Modus %u (gespeichert)\n", advMode);
    lastAdvCheck = 0;  // loop() switches the advertising started in setupBle()
  }

  // Prioritize BLE over WiFi on the shared radio
  esp_coex_preference_set(ESP_COEX_PREFER_BT);

  loadMqttConfig();
  mqtt.setServer(mqHost, mqPort);
  mqtt.setBufferSize(1024);
  mqtt.setKeepAlive(60);  // fewer pings than PubSubClient's 15 s default
  mqtt.setCallback(mqttCallback);

  Log.printf("[SYS] Free heap before WiFi: %u bytes\n", esp_get_free_heap_size());
  setupWiFi();
  setupWeb();
  Log.printf("[SYS] Free heap after WiFi: %u bytes\n", esp_get_free_heap_size());
  wifiStarted = true;

  Log.println("\n============================================");
  Log.println("  Ready! Waiting for hood...");
  Log.println("============================================\n");
}

// ============================================================================
// Main Loop
// ============================================================================
void loop() {
  unsigned long now = millis();

  // --- Connection guard: WiFi off until the hood accepted a longer timeout ---
  // First in the loop, the link only has 500 ms.
  static bool guardActive = false;
  static bool guardPausedWifi = false;
  static unsigned long guardSince = 0;
  static unsigned long guardSettledAt = 0;
  if (connGuardNew) {
    connGuardNew = false;
    guardActive = true;
    guardSince = now;
    guardSettledAt = 0;
    if (wifiStarted) {
      wifiResumeAt = 0;
      pauseWiFi(false);
      guardPausedWifi = true;
    }
  }
  if (guardActive) {
    bool done = !deviceConnected || now - guardSince > CONN_GUARD_MAX_MS;
    ble_gap_conn_desc desc;
    if (!done && guardSettledAt == 0 && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE &&
        ble_gap_conn_find(hoodConnHandle, &desc) == 0 &&
        desc.supervision_timeout >= BLE_SUPERVISION_TIMEOUT) {
      guardSettledAt = now ? now : 1;
    }
    // Back only once the hood has set up encryption and subscribed (or gave up
    // on that), so WiFi reconnecting does not disturb those exchanges.
    if (guardSettledAt != 0 && now - guardSettledAt > CONN_GUARD_SETTLE_MS &&
        (keySubscribed || now - guardSince > 8000)) done = true;
    if (done) {
      guardActive = false;
      if (guardPausedWifi && !pairingMode && !wifiStarted) resumeWiFi();
      guardPausedWifi = false;
    }
  }

  // --- Link quality samples for the disconnect record ---
  static unsigned long lastLinkSample = 0;
  static int8_t rssiHist[RSSI_HIST];
  static uint8_t rssiIdx = 0, rssiN = 0;
  if (!deviceConnected) rssiN = 0;
  if (now - lastLinkSample >= LINK_SAMPLE_MS) {
    lastLinkSample = now;
    wifiRssiLast = (wifiStarted && WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : 0;
    int8_t rssi = 0;
    if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE &&
        ble_gap_conn_rssi(hoodConnHandle, &rssi) == 0) {
      rssiHist[rssiIdx] = rssi;
      rssiIdx = (rssiIdx + 1) % RSSI_HIST;
      if (rssiN < RSSI_HIST) rssiN++;
      int8_t mn = rssi;
      for (uint8_t i = 0; i < rssiN; i++) if (rssiHist[i] < mn) mn = rssiHist[i];
      bleRssiLast = rssi;
      bleRssiMin = mn;
    }
  }

  // --- Heap/link monitoring (every 30s) ---
  static unsigned long lastHeapLog = 0;
  if (now - lastHeapLog > 30000) {
    lastHeapLog = now;
    char rssiText[20] = "";
    int8_t rssi = 0;
    if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE &&
        ble_gap_conn_rssi(hoodConnHandle, &rssi) == 0) {
      snprintf(rssiText, sizeof(rssiText), " (%d dBm)", rssi);
    }
    Log.printf("[SYS] Free heap: %u bytes, BLE: %s%s%s, WiFi: %s\n",
      esp_get_free_heap_size(),
      deviceConnected ? "connected" : "waiting",
      rssiText,
      pairingMode ? ", Kopplungsmodus" : "",
      wifiStarted ? (WiFi.status() == WL_CONNECTED ? "connected" : "disconnected") : "off");
  }

  // --- OTA ---
  if (wifiStarted && WiFi.status() == WL_CONNECTED) {
    if (!otaReady) {
      ArduinoOTA.begin();
      otaReady = true;
      Log.printf("[OTA] Ready (late init), IP: %s\n", WiFi.localIP().toString().c_str());
    }
    ArduinoOTA.handle();
  }

  // --- WiFi reconnect ---
  if (wifiStarted && WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWifiRetry = 0;
    if (wifiSsid[0] && now - lastWifiRetry > 30000) {
      lastWifiRetry = now;
      Log.println("[WiFi] Reconnecting...");
      WiFi.reconnect();
    }
  }

  // --- Setup hotspot ---
  if (wifiStarted) {
    if (WiFi.status() == WL_CONNECTED) {
      wifiEverConnected = true;
      if (apActive) stopAp();
    } else if (!apActive && !pairingMode &&
               (!wifiSsid[0] || (!wifiEverConnected && now > AP_START_DELAY_MS))) {
      startAp();
    }
  }
  if (apActive) dnsServer.processNextRequest();

  // --- Delayed restart (after the HTTP reply went out) ---
  if (restartAt != 0 && (long)(now - restartAt) >= 0) ESP.restart();

  // --- Web interface ---
  if (wifiStarted && (WiFi.status() == WL_CONNECTED || apActive)) web.handleClient();

  // --- MQTT ---
  if (wifiStarted && mqttEnabled) {
    if (!mqtt.connected()) {
      mqttReconnect();
    } else {
      mqtt.loop();
      if (!logStateRestored && now - mqttConnectedAt > 5000) {
        stopLogStateRestore();
        setRemoteLog(remoteLogEnabled);
      }
      publishPendingLogs();
    }
  }

  // --- Pairing button (BOOT, GPIO 0) ---
  static unsigned long buttonDownSince = 0;
  static bool buttonHandled = false;
  if (digitalRead(PAIRING_BUTTON_PIN) == LOW) {
    if (buttonDownSince == 0) buttonDownSince = now;
    // >= 10 s while still held: factory reset. Restart only after release:
    // GPIO 0 low at reset would start the ROM download mode.
    if (!buttonHandled && now - buttonDownSince >= FACTORY_RESET_HOLD_MS) {
      buttonHandled = true;
      Log.println("[BTN] BOOT-Taste 10 s gehalten - loslassen fuer Neustart");
      factoryReset();
      restartAt = 0;
      factoryResetDone = true;
    }
  } else {
    if (factoryResetDone) {
      factoryResetDone = false;
      scheduleRestart();
    }
    // released after 3-10 s: pairing mode
    if (!buttonHandled && buttonDownSince != 0 && now - buttonDownSince >= PAIRING_BUTTON_HOLD_MS) {
      Log.println("[BTN] BOOT-Taste gehalten");
      enterPairingMode();
      publishState();
    }
    buttonDownSince = 0;
    buttonHandled = false;
  }

  // --- Pairing mode timeout ---
  static bool oldPairingMode = false;
  if (pairingMode && (long)(now - pairingUntil) >= 0) {
    pairingMode = false;
    Log.println("[BLE] Kopplungsmodus abgelaufen");
  }
  if (pairingMode != oldPairingMode) {
    oldPairingMode = pairingMode;
    lastAdvCheck = 0;  // switch the advertising payload
    publishState();
#if PAIRING_WIFI_OFF
    if (pairingMode) {
      wifiResumeAt = 0;
      pauseWiFi(true);
    } else if (!wifiStarted) {
      wifiResumeAt = now + WIFI_RESUME_DELAY_MS;
      if (wifiResumeAt == 0) wifiResumeAt = 1;
    }
#endif
  }
#if PAIRING_WIFI_OFF
  if (!wifiStarted && wifiResumeAt != 0 && (long)(now - wifiResumeAt) >= 0) {
    wifiResumeAt = 0;
    resumeWiFi();
  }
#endif

  // --- Status LED: off when connected, fast blink pairing, slow blink waiting ---
  bool btnArmed = buttonDownSince != 0 && now - buttonDownSince >= PAIRING_BUTTON_HOLD_MS;
  if (deviceConnected && !pairingMode && !btnArmed) {
    digitalWrite(LED_PIN, LOW);
  } else {
    static unsigned long lastLedToggle = 0;
    // button held 3-10 s: fast blink = release for pairing, keep holding for reset
    unsigned long interval = (pairingMode || btnArmed) ? LED_BLINK_PAIRING_MS : LED_BLINK_MS;
    if (now - lastLedToggle >= interval) {
      lastLedToggle = now;
      digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    }
  }

  if (raisePayloadTimeout) {
    raisePayloadTimeout = false;
    if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE) {
      writeAuthPayloadTimeout(hoodConnHandle, 0xFFFF);
    }
  }

#if BLE_KEEPALIVE_MS
  // --- Keep-alive: the hood closes the link ~100 s after its last activity ---
  // An all-zero key report is a "no key pressed" release, which the hood must
  // ignore as a command but may count as activity.
  static unsigned long lastKeepAlive = 0;
  // (Not while a key of the remote is held: an all-zero report is a release.)
  if (!deviceConnected || !keySubscribed || keepAliveMode == 0 || remoteKeyDown) {
    lastKeepAlive = now;
  } else if (now - lastKeepAlive >= BLE_KEEPALIVE_MS && cmdQueueHead == cmdQueueTail) {
    lastKeepAlive = now;
    memset(keyInValue, 0, sizeof(keyInValue));
    if (keepAliveMode == 2) {
      // Ask the hood for the connection parameters it already uses. The hood
      // has to answer on the L2CAP signalling channel, which is an encrypted
      // non-empty PDU from it and resets the controller's payload timer.
      ble_gap_conn_desc cd;
      int urc = BLE_HS_ENOTCONN;
      if (ble_gap_conn_find(hoodConnHandle, &cd) == 0) {
        ble_gap_upd_params up = {};
        up.itvl_min = cd.conn_itvl;
        up.itvl_max = cd.conn_itvl;
        up.latency = cd.conn_latency;
        up.supervision_timeout = cd.supervision_timeout;
        up.min_ce_len = BLE_GAP_INITIAL_CONN_MIN_CE_LEN;
        up.max_ce_len = BLE_GAP_INITIAL_CONN_MAX_CE_LEN;
        urc = ble_gap_update_params(hoodConnHandle, &up);
      }
      if (urc == 0) keepAliveCount++;
      Log.printf("[BLE] Keep-Alive (Verbindungsparameter-Anfrage): rc=%d\n", urc);
    } else if (notifyKeyReport()) {
      keepAliveCount++;
      Log.println("[BLE] Keep-Alive (Tastenbericht)");
    }
  }
#endif

#if MQTT_ECHO_WORKAROUND
  // --- Availability heartbeat: a delayed last will must not stick ---
  static unsigned long lastAvail = 0;
  // The state goes out again too: ioBroker echoes it with a delay, and an
  // echo of an older state would otherwise stick in Home Assistant.
  if (mqtt.connected() && now - lastAvail > 30000) {
    lastAvail = now;
    mqtt.publish(MQTT_AVAIL, "online", true);
    publishState();
  }

  if (republishStateAt != 0 && (long)(now - republishStateAt) >= 0) {
    republishStateAt = 0;
    publishState();
  }
#endif

  // --- RSSI right after connecting (diagnosing links that drop at once) ---
  static unsigned long lastRssiLog = 0;
  if (deviceConnected && hoodConnHandle != BLE_HS_CONN_HANDLE_NONE &&
      millis() - linkUpAt < 5000 && millis() - lastRssiLog >= 200) {
    lastRssiLog = millis();
    int8_t rssi = 0;
    if (ble_gap_conn_rssi(hoodConnHandle, &rssi) == 0) {
      Log.printf("[BLE] +%lu ms: RSSI %d dBm\n", millis() - linkUpAt, rssi);
    }
  }

  // --- BLE connection state change ---
  if (deviceConnected != oldDeviceConnected) {
    hood.bleConnected = deviceConnected;
    // Lift presses must not fire after the reconnect; the rest is held back.
    if (!deviceConnected) {
      cmdQueueRemoveIf([](const CmdEntry& e) { return isLiftKey(e.code); },
                       "Lift, Verbindung weg");
      // A press without an answer is judged again against the state after the
      // reconnect, so a toggle cannot fire twice.
      for (Goal& g : goals) g.pressedAt = 0;
    } else {
      reportsAtConnect = ledReportCount;
    }
    publishState();
    oldDeviceConnected = deviceConnected;
  }

  // --- Connection parameters (once per connection, after it has settled) ---
#if BLE_SUPERVISION_TIMEOUT
  if (deviceConnected && connParamTries < CONN_PARAM_MAX_TRIES &&
      hoodConnHandle != BLE_HS_CONN_HANDLE_NONE &&
      millis() - connectedAt > CONN_PARAM_DELAY_MS) {
    connectedAt = millis();
    connParamTries++;
    if (requestLongerSupervisionTimeout()) connParamTries = CONN_PARAM_MAX_TRIES;
  }
#endif

  // --- Advertising watchdog: running whenever not connected, right payload ---
  if (!deviceConnected && (lastAdvCheck == 0 || now - lastAdvCheck > 1000)) {
    lastAdvCheck = now ? now : 1;
    if (advRunningMode == 2 && !pairingMode && now - directSince > ADV_DIRECT_FALLBACK_MS) {
      Log.println("[BLE] Gerichtetes Advertising ohne Erfolg, zurueck auf Modus 0");
      advMode = 0;
    }
    uint8_t wanted = pairingMode ? 0 : advMode;
    // Same fallback as startAdvertising(): modes 2 and 4 need a bonded hood.
    ble_addr_t bondedPeer;
    if ((wanted == 2 || wanted == 4) && !getBondedPeer(&bondedPeer)) wanted = 0;
    bool burstDue = advRunningMode == 4 && !advBurst &&
                    (burstRequested || now - lastBurstAt >= ADV_BURST_PERIOD_MS);
    if (!ble_gap_adv_active() || advertisingPairing != pairingMode || advRunningMode != wanted ||
        burstDue) {
      startAdvertising();
    }
  }

  rlink::loop(pairingMode, advBurst);
  // The remote's link dropped while a key was held: release it at the hood,
  // or the hood would see the key held on.
  if (remoteKeyDown && rlink::connHandle() == BLE_HS_CONN_HANDLE_NONE) {
    remoteKeyDown = false;
    memset(keyInValue, 0, sizeof(keyInValue));
    notifyKeyReport();
    Log.println("[FB] Verbindung weg bei gedrueckter Taste - an der Haube losgelassen");
  }
  publishRemoteState(false);

  processCmdQueue();
  processRx();
  processGoals();

  delay(10);
}
