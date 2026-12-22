/**
 * Link to the original 751A remote (PLAN_FB_BRUECKE.md).
 *
 * The ESP32 takes the hood's part towards the remote: it connects as BLE
 * central, bonds (legacy Just Works, as the hood does), subscribes to the key
 * report and writes the LED report. Key reports go to main.cpp, which passes
 * them on to the hood; the hood's LED reports come back through sendLeds().
 *
 * Measured with this code (2026-10-24): the remote keeps an idle link for a
 * while, then drops it and calls every 5-15 s with short directed advertising
 * that our 3 s connect attempts miss - harmless. After a key press it
 * advertises continuously: connected ~0.6 s after the first report, encrypted
 * ~0.7 s later, and the buffered key follows at once (first press not lost).
 * Each wake-up is kept as a record for /api/state, so the delay can be judged
 * afterwards without polling the ESP32 (WiFi traffic disturbs the hood link).
 *
 * Handles are the 751A's (PROTOKOLL_751A.md); after pairing the whole ATT
 * table is read once and kept for /api/state to confirm them.
 */
#include "remote_link.h"
#include <Preferences.h>
#include "protocol_751a.h"

namespace rlink {

// Value handles on the 751A, CCCD = value + 1.
#define FB_BATTERY_HANDLE     0x11
#define FB_CONSUMER_IN_HANDLE 0x20
#define FB_KEY_IN_HANDLE      0x24
#define FB_LED_OUT_HANDLE     0x28

#define PAIR_SCAN_MS 120000
#define CONNECT_TIMEOUT_MS 3000
// Link to the remote: an interval of the hood link's 30 ms, so the two
// connections' events can interleave instead of colliding.
#define FB_CONN_ITVL 24         // 30 ms
#define FB_SUPERVISION_TMO 600  // 6 s

enum State : uint8_t { ST_IDLE, ST_PAIR_SCAN, ST_WAIT, ST_CONNECTING, ST_CONNECTED };
static const char* const STATE_NAMES[] = {"keine Kopplung", "Kopplungssuche", "wartet",
                                          "verbindet", "verbunden"};

static Print* logp = nullptr;
static const uint8_t* hoodLedsPtr = nullptr;
static KeyReportFn keyFn = nullptr;
static volatile bool linkReady = false;  // encrypted and subscribed
static Preferences nvs;

static volatile State state = ST_IDLE;
static bool on = true;
static bool bonded = false;
static ble_addr_t fbAddr = {};
static volatile uint16_t fbConn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool pairingRun = false;  // this connection came from the pairing scan
static unsigned long pairUntil = 0;
static volatile bool pairRequested = false;  // pairing search on, survives a failed attempt
static unsigned long lastStartTry = 0;

static uint8_t scanMode = 0;
static uint16_t scanWindowMs = 30;
static uint16_t scanIntervalMs = 150;

static volatile int batteryPct = -1;
// Scanner health: advertising reports from any device. A scan that delivers
// nothing for SCAN_STALL_MS is restarted (after a power-on the remote was
// never heard again, 2026-10-25 - stuck scan or silent remote?).
#define SCAN_STALL_MS 30000
static volatile uint32_t scanReports = 0;
static volatile unsigned long lastReportAt = 0;
static uint16_t scanRestarts = 0;
static volatile int8_t lastRssi = 0;

// One record per wake-up of the remote (from its first advertising report or
// connection attempt to the disconnect). -1 = did not happen.
#define WAKE_RING 16
struct Wake {
  uint32_t at;          // uptime s
  uint8_t advType;      // first advertising PDU type, 0xFF = not scanned
  int8_t advRssi;
  uint16_t advCount;    // reports until the connect was started
  int32_t advToConnMs;
  int32_t connToEncMs;
  int32_t encToKeyMs;
  uint8_t firstKey;     // first non-zero key code
  uint16_t reports;     // key/consumer reports during the link
  uint32_t linkS;
  uint8_t reason;       // HCI code of the disconnect
};
static Wake wakes[WAKE_RING];
static volatile uint16_t wakeCount = 0;  // records started
static Wake* cur = nullptr;               // record of the running wake-up
static unsigned long advAt = 0, connAt = 0, encAt = 0;

// ATT table and characteristics as read after pairing, compact text.
static char attDump[640] = "";
static char chrDump[400] = "";

// Security (pairing or encryption with the stored key) starts shortly after
// the connect from loop(), not inside the CONNECT event. The first pairing
// attempt hung without any result (2026-10-24), so it is checked, retried
// once and the link closed if the remote never gets encrypted.
#define SEC_START_MS 500
#define SEC_RETRY_MS 10000
#define SEC_GIVE_UP_MS 45000
static volatile uint8_t secTries = 0;

static int gapEvent(ble_gap_event* event, void* arg);

// State without a link: a running pairing search goes on, otherwise wait for
// the bonded remote. Without this, closing a link to the old remote ended the
// search that had just been started.
static State restState() {
  if (pairRequested && (long)(millis() - pairUntil) < 0) return ST_PAIR_SCAN;
  return bonded ? ST_WAIT : ST_IDLE;
}

// ----------------------------------------------------------------------------
static void logf(const char* fmt, ...) {
  if (!logp) return;
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  logp->print("[FB] ");
  logp->println(buf);
}

static String addrText(const ble_addr_t& a) {
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X",
           a.val[5], a.val[4], a.val[3], a.val[2], a.val[1], a.val[0]);
  return String(s);
}

static const char* advTypeName(uint8_t t) {
  switch (t) {
    case BLE_HCI_ADV_RPT_EVTYPE_ADV_IND:     return "ADV_IND";
    case BLE_HCI_ADV_RPT_EVTYPE_DIR_IND:     return "DIRECT_IND";
    case BLE_HCI_ADV_RPT_EVTYPE_SCAN_IND:    return "SCAN_IND";
    case BLE_HCI_ADV_RPT_EVTYPE_NONCONN_IND: return "NONCONN_IND";
    case BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP:    return "SCAN_RSP";
    case 0xFF:                               return "-";
    default:                                 return "?";
  }
}

static uint8_t hciCode(int status) {
  if (status >= BLE_HS_ERR_HCI_BASE && status < BLE_HS_ERR_HCI_BASE + 0x100) {
    return (uint8_t)(status - BLE_HS_ERR_HCI_BASE);
  }
  return 0xFF;
}

static void saveAddr() {
  nvs.putBytes("addr", &fbAddr, sizeof(fbAddr));
}

static Wake* newWake() {
  Wake& w = wakes[wakeCount % WAKE_RING];
  w = {};
  w.at = millis() / 1000;
  w.advType = 0xFF;
  w.advToConnMs = w.connToEncMs = w.encToKeyMs = -1;
  wakeCount++;
  return &w;
}

// ----------------------------------------------------------------------------
// Advertising data: is this the 751A in pairing mode? (name "Hood BLE",
// HID UUID 0x1812, flags with LE Limited Discoverable)
// ----------------------------------------------------------------------------
static bool isRemoteInPairing(const uint8_t* d, uint8_t len) {
  bool name = false, hid = false, limited = false;
  for (uint8_t i = 0; i + 1 < len;) {
    uint8_t l = d[i];
    if (l == 0 || i + 1 + l > len) break;
    uint8_t type = d[i + 1];
    const uint8_t* v = d + i + 2;
    uint8_t vl = l - 1;
    if (type == 0x01 && vl >= 1) limited = v[0] & 0x01;
    if ((type == 0x02 || type == 0x03) && vl >= 2) {
      for (uint8_t k = 0; k + 1 < vl; k += 2) {
        if (v[k] == 0x12 && v[k + 1] == 0x18) hid = true;
      }
    }
    if ((type == 0x08 || type == 0x09) && vl == strlen(r751a::DEVICE_NAME) &&
        memcmp(v, r751a::DEVICE_NAME, vl) == 0) {
      name = true;
    }
    i += l + 1;
  }
  return name && hid && limited;
}

// ----------------------------------------------------------------------------
// Scanning / connecting
// ----------------------------------------------------------------------------
static uint16_t msToUnits(uint16_t ms) { return (uint16_t)((uint32_t)ms * 1000 / 625); }

static void fillConnParams(ble_gap_conn_params& p) {
  p = {};
  p.scan_itvl = msToUnits(scanIntervalMs);
  p.scan_window = msToUnits(scanWindowMs);
  p.itvl_min = FB_CONN_ITVL;
  p.itvl_max = FB_CONN_ITVL;
  p.latency = 0;
  p.supervision_timeout = FB_SUPERVISION_TMO;
  p.min_ce_len = 0;
  p.max_ce_len = 0;
}

static bool startConnect(const ble_addr_t& peer, int32_t timeoutMs) {
  ble_gap_conn_params p;
  fillConnParams(p);
  int rc = ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &peer, timeoutMs, &p, gapEvent, nullptr);
  if (rc != 0) {
    logf("Connect zu %s nicht gestartet, rc=%d", addrText(peer).c_str(), rc);
    return false;
  }
  state = ST_CONNECTING;
  return true;
}

static bool startScan() {
  ble_gap_disc_params p = {};
  p.itvl = msToUnits(scanIntervalMs);
  p.window = msToUnits(scanWindowMs);
  p.filter_policy = 0;
  p.limited = 0;
  p.passive = 1;
  p.filter_duplicates = 0;
  int32_t dur = BLE_HS_FOREVER;
  if (state == ST_PAIR_SCAN) {
    long left = (long)(pairUntil - millis());
    if (left <= 0) return false;
    dur = left;
  }
  int rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, dur, &p, gapEvent, nullptr);
  if (rc != 0 && rc != BLE_HS_EALREADY) {
    logf("Scan-Start fehlgeschlagen, rc=%d", rc);
    return false;
  }
  lastReportAt = millis();  // stall timer starts with the scan
  return true;
}

static void stopMaster() {
  if (ble_gap_disc_active()) {
    int rc = ble_gap_disc_cancel();
    static unsigned long lastFailLog = 0;
    if (rc != 0 && millis() - lastFailLog > 5000) {
      lastFailLog = millis();
      logf("Scan-Stopp fehlgeschlagen, rc=%d", rc);
    }
  }
  if (ble_gap_conn_active()) ble_gap_conn_cancel();
}

// ----------------------------------------------------------------------------
// After encryption: subscribe, read the battery, send the hood's LEDs.
// One ATT request at a time, chained through the callbacks.
// ----------------------------------------------------------------------------
static uint8_t setupStep = 0;
static void runSetupStep(uint16_t conn);

static int onSetupDone(uint16_t conn, const ble_gatt_error* err, ble_gatt_attr* attr, void*) {
  if (err && err->status != 0 && err->status != BLE_HS_EDONE) {
    logf("Schritt %u: Fehler %d (Handle 0x%02X)", setupStep, err->status, err->att_handle);
  } else if (setupStep == 2 && attr && attr->om) {
    uint8_t v = 0;
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(attr->om, &v, 1, &n) == 0 && n == 1) {
      batteryPct = v;
      logf("Akku %u %%", v);
    }
  }
  setupStep++;
  runSetupStep(conn);
  return 0;
}

static void runSetupStep(uint16_t conn) {
  static const uint8_t notifyOn[2] = {0x01, 0x00};
  int rc = 0;
  switch (setupStep) {
    case 0:
      rc = ble_gattc_write_flat(conn, FB_KEY_IN_HANDLE + 1, notifyOn, 2, onSetupDone, nullptr);
      break;
    case 1:
      rc = ble_gattc_write_flat(conn, FB_CONSUMER_IN_HANDLE + 1, notifyOn, 2, onSetupDone, nullptr);
      break;
    case 2:
      rc = ble_gattc_read(conn, FB_BATTERY_HANDLE, onSetupDone, nullptr);
      break;
    case 3: {
      uint8_t leds[r751a::LED_REPORT_LEN] = {0x55, 0x55, 0x55};
      if (hoodLedsPtr) memcpy(leds, hoodLedsPtr, sizeof(leds));
      rc = ble_gattc_write_no_rsp_flat(conn, FB_LED_OUT_HANDLE, leds, sizeof(leds));
      linkReady = true;
      logf("Abonniert, LEDs %02X %02X %02X gesendet (rc=%d), %lu ms nach Connect",
           leds[0], leds[1], leds[2], rc, millis() - connAt);
      return;
    }
    default:
      return;
  }
  if (rc != 0) {
    logf("Schritt %u nicht gestartet, rc=%d", setupStep, rc);
    setupStep++;
    runSetupStep(conn);
  }
}

// ----------------------------------------------------------------------------
// ATT table dump after pairing (Find Information over everything, then the
// characteristic declarations for the properties). Then the setup chain.
// ----------------------------------------------------------------------------
static int onChr(uint16_t conn, const ble_gatt_error* err, const ble_gatt_chr* chr, void*) {
  if (err->status == 0 && chr) {
    size_t n = strlen(chrDump);
    snprintf(chrDump + n, sizeof(chrDump) - n, "%s%02X:%02X", n ? " " : "",
             chr->val_handle, chr->properties);
    return 0;
  }
  logf("Characteristics (Wert-Handle:Eigenschaften): %s", chrDump);
  setupStep = 0;
  runSetupStep(conn);
  return 0;
}

static int onDsc(uint16_t conn, const ble_gatt_error* err, uint16_t, const ble_gatt_dsc* dsc, void*) {
  if (err->status == 0 && dsc) {
    char uuid[BLE_UUID_STR_LEN];
    ble_uuid_to_str(&dsc->uuid.u, uuid);
    if (dsc->uuid.u.type == BLE_UUID_TYPE_16) snprintf(uuid, sizeof(uuid), "%04X", dsc->uuid.u16.value);
    size_t n = strlen(attDump);
    snprintf(attDump + n, sizeof(attDump) - n, "%s%02X:%s", n ? " " : "", dsc->handle, uuid);
    return 0;
  }
  logf("ATT-Tabelle (%s): %s", err->status == BLE_HS_EDONE ? "komplett" : "Abbruch", attDump);
  int rc = ble_gattc_disc_all_chrs(conn, 0x0001, 0xFFFF, onChr, nullptr);
  if (rc != 0) {
    setupStep = 0;
    runSetupStep(conn);
  }
  return 0;
}

// ----------------------------------------------------------------------------
// GAP events (scan and the link to the remote)
// ----------------------------------------------------------------------------
static int gapEvent(ble_gap_event* event, void*) {
  ble_gap_conn_desc desc;
  switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
      const ble_gap_disc_desc& d = event->disc;
      scanReports++;
      lastReportAt = millis();
      if (state == ST_PAIR_SCAN) {
        if (d.event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) break;
        if (!isRemoteInPairing(d.data, d.length_data)) break;
        char hex[31 * 3 + 1];
        r751a::formatHex(d.data, d.length_data, hex, sizeof(hex));
        logf("Fernbedienung im Kopplungsmodus: %s (Typ %u), RSSI %d, %s: %s",
             addrText(d.addr).c_str(), d.addr.type, d.rssi, advTypeName(d.event_type), hex);
        ble_gap_disc_cancel();
        // The remote drops its old key in pairing mode and asks for security
        // right after the connect. With the old key still stored, NimBLE would
        // encrypt with it and fail (status 518), so it has to go first.
        ble_store_util_delete_peer(&d.addr);
        pairingRun = true;
        cur = newWake();
        cur->advType = d.event_type;
        cur->advRssi = d.rssi;
        cur->advCount = 1;
        advAt = millis();
        if (!startConnect(d.addr, CONNECT_TIMEOUT_MS)) state = ST_PAIR_SCAN;
        break;
      }
      if (state != ST_WAIT || ble_addr_cmp(&d.addr, &fbAddr) != 0) break;
      // The bonded remote calls: log the first report, then connect.
      cur = newWake();
      cur->advType = d.event_type;
      cur->advRssi = d.rssi;
      cur->advCount = 1;
      advAt = millis();
      {
        char hex[31 * 3 + 1];
        r751a::formatHex(d.data, d.length_data, hex, sizeof(hex));
        char dir[18] = "";
        if (d.event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND) {
          snprintf(dir, sizeof(dir), "%s", addrText(d.direct_addr).c_str());
        }
        logf("Ruft: %s RSSI %d%s%s, Daten: %s", advTypeName(d.event_type), d.rssi,
             dir[0] ? " an " : "", dir, d.length_data ? hex : "-");
      }
      ble_gap_disc_cancel();
      pairingRun = false;
      if (!startConnect(fbAddr, CONNECT_TIMEOUT_MS)) state = ST_WAIT;
      break;
    }

    case BLE_GAP_EVENT_DISC_COMPLETE:
      if (state == ST_PAIR_SCAN && (long)(millis() - pairUntil) >= 0) {
        logf("Kopplungssuche abgelaufen, keine Fernbedienung gefunden");
        state = bonded ? ST_WAIT : ST_IDLE;
      }
      break;

    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status != 0) {
        logf("Verbindung fehlgeschlagen: status %d", event->connect.status);
        if (cur) {
          cur->reason = 0xFE;  // connect failed / timed out
          cur = nullptr;
        }
        advAt = 0;
        state = restState();
        break;
      }
      fbConn = event->connect.conn_handle;
      connAt = millis();
      encAt = 0;
      state = ST_CONNECTED;
      if (!cur) cur = newWake();  // direct connect without a scan
      if (advAt) cur->advToConnMs = (int32_t)(connAt - advAt);
      if (ble_gap_conn_find(fbConn, &desc) == 0) {
        logf("Verbunden mit %s (Handle %u), %ld ms nach dem ersten Advertising, "
             "Intervall %u ms, Timeout %u ms",
             addrText(desc.peer_id_addr).c_str(), fbConn, (long)cur->advToConnMs,
             desc.conn_itvl * 5 / 4, desc.supervision_timeout * 10);
      }
      // Security is started from loop(), see SEC_START_MS.
      secTries = 0;
      break;

    case BLE_GAP_EVENT_DISCONNECT: {
      uint8_t code = hciCode(event->disconnect.reason);
      unsigned long linkMs = millis() - connAt;
      logf("Getrennt: HCI 0x%02X nach %lu ms, %u Berichte", code, linkMs,
           cur ? cur->reports : 0);
      if (cur) {
        cur->linkS = linkMs / 1000;
        cur->reason = code;
        cur = nullptr;
      }
      advAt = 0;
      linkReady = false;
      fbConn = BLE_HS_CONN_HANDLE_NONE;
      pairingRun = false;
      state = restState();
      break;
    }

    case BLE_GAP_EVENT_ENC_CHANGE:
      if (event->enc_change.status != 0) {
        logf("Verschluesselung fehlgeschlagen: status %d", event->enc_change.status);
        ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        break;
      }
      encAt = millis();
      if (cur) cur->connToEncMs = (int32_t)(encAt - connAt);
      if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
        logf("Verschluesselt nach %lu ms, bonded=%d, key size %u", encAt - connAt,
             desc.sec_state.bonded, desc.sec_state.key_size);
        if (pairingRun && desc.sec_state.bonded) {
          fbAddr = desc.peer_id_addr;
          bonded = true;
          pairRequested = false;
          saveAddr();
          logf("Kopplung mit %s gespeichert", addrText(fbAddr).c_str());
          attDump[0] = '\0';
          chrDump[0] = '\0';
          if (ble_gattc_disc_all_dscs(fbConn, 0x0000, 0xFFFF, onDsc, nullptr) == 0) break;
        }
      }
      setupStep = 0;
      runSetupStep(event->enc_change.conn_handle);
      break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
      if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
        logf("Fernbedienung koppelt erneut, alte Kopplung wird ersetzt");
        ble_store_util_delete_peer(&desc.peer_id_addr);
      }
      return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_NOTIFY_RX: {
      uint8_t buf[r751a::VENDOR_REPORT_LEN];
      uint16_t n = 0;
      ble_hs_mbuf_to_flat(event->notify_rx.om, buf, sizeof(buf), &n);
      char hex[r751a::VENDOR_REPORT_LEN * 3 + 1];
      r751a::formatHex(buf, n, hex, sizeof(hex));
      unsigned long now = millis();
      if (cur) {
        cur->reports++;
        if (event->notify_rx.attr_handle == FB_KEY_IN_HANDLE && n >= 3 && buf[2] != 0 &&
            cur->firstKey == 0) {
          cur->firstKey = buf[2];
          if (encAt) cur->encToKeyMs = (int32_t)(now - encAt);
        }
      }
      logf("Bericht 0x%02X: %s (+%lu ms seit Connect)", event->notify_rx.attr_handle, hex,
           now - connAt);
      if (event->notify_rx.attr_handle == FB_KEY_IN_HANDLE && n == r751a::KEY_REPORT_LEN && keyFn) {
        keyFn(buf, n);
      }
      break;
    }

    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
    case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:
      logf("Will Conn params: Intervall %u-%u, Latenz %u, Timeout %u ms - angenommen",
           event->conn_update_req.peer_params->itvl_min,
           event->conn_update_req.peer_params->itvl_max,
           event->conn_update_req.peer_params->latency,
           event->conn_update_req.peer_params->supervision_timeout * 10);
      break;

    case BLE_GAP_EVENT_CONN_UPDATE:
      if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0) {
        logf("Conn params jetzt: Intervall %u ms, Latenz %u, Timeout %u ms (status %d)",
             desc.conn_itvl * 5 / 4, desc.conn_latency, desc.supervision_timeout * 10,
             event->conn_update.status);
      }
      break;

    case BLE_GAP_EVENT_MTU:
      logf("MTU %u", event->mtu.value);
      break;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
      logf("Passkey-Aktion %u verlangt - nicht unterstuetzt", event->passkey.params.action);
      break;

    case BLE_GAP_EVENT_NOTIFY_TX:
      break;

    default:
      logf("GAP-Ereignis %u", event->type);
      break;
  }
  return 0;
}

// ----------------------------------------------------------------------------
// Public
// ----------------------------------------------------------------------------
void setup(Print& log, const uint8_t* hoodLeds, KeyReportFn onKeyReport) {
  logp = &log;
  hoodLedsPtr = hoodLeds;
  keyFn = onKeyReport;
  nvs.begin("fbridge", false);
  on = nvs.getBool("on", true);
  scanMode = nvs.getUChar("mode", 0);
  scanWindowMs = nvs.getUShort("win", 30);
  scanIntervalMs = nvs.getUShort("itvl", 150);
  bonded = nvs.getBytes("addr", &fbAddr, sizeof(fbAddr)) == sizeof(fbAddr);
  if (bonded) {
    // The bond itself may be gone (bonds deleted on the hood side).
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0;
    bool found = false;
    if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) == 0) {
      for (int i = 0; i < n; i++) found |= ble_addr_cmp(&peers[i], &fbAddr) == 0;
    }
    if (!found) {
      logf("Gespeicherte Fernbedienung %s hat keinen Bond mehr", addrText(fbAddr).c_str());
      bonded = false;
      nvs.remove("addr");
    }
  }
  state = bonded ? ST_WAIT : ST_IDLE;
  logf("%s, Fernbedienung %s, Modus %u, Scan %u/%u ms", on ? "an" : "aus",
       bonded ? addrText(fbAddr).c_str() : "keine", scanMode, scanWindowMs, scanIntervalMs);
}

void stopScan() {
  if (state == ST_PAIR_SCAN || state == ST_WAIT || state == ST_CONNECTING) stopMaster();
  if (state == ST_CONNECTING) state = restState();
}

void loop(bool hoodPairing, bool radioBusy) {
  bool idle = !on || hoodPairing || radioBusy;
  if (idle) {
    if (state == ST_PAIR_SCAN || state == ST_WAIT || state == ST_CONNECTING) stopMaster();
    if (state == ST_CONNECTING) state = restState();
    return;
  }
  unsigned long now = millis();
  if (state == ST_CONNECTED && fbConn != BLE_HS_CONN_HANDLE_NONE && encAt == 0) {
    unsigned long since = now - connAt;
    ble_gap_conn_desc desc;
    bool found = ble_gap_conn_find(fbConn, &desc) == 0;
    if ((secTries == 0 && since >= SEC_START_MS) || (secTries == 1 && since >= SEC_RETRY_MS)) {
      if (found) {
        logf("Sicherheit vor Versuch %u (+%lu ms): encrypted=%d authenticated=%d bonded=%d key size %u",
             secTries + 1, since, desc.sec_state.encrypted, desc.sec_state.authenticated,
             desc.sec_state.bonded, desc.sec_state.key_size);
      }
      int rc = ble_gap_security_initiate(fbConn);
      logf("Verschluesselung/Kopplung angestossen (%s), rc=%d%s", pairingRun ? "Kopplung" : "Wiederverbindung",
           rc, rc == BLE_HS_EALREADY ? " - Vorgang laeuft noch" : "");
      secTries++;
    } else if (since >= SEC_GIVE_UP_MS) {
      logf("Nach %lu s nicht verschluesselt - trenne", since / 1000);
      ble_gap_terminate(fbConn, BLE_ERR_REM_USER_CONN_TERM);
      connAt = now;  // not again before the DISCONNECT event
    }
  }
  if (state == ST_PAIR_SCAN && (long)(now - pairUntil) >= 0) {
    stopMaster();
    pairRequested = false;
    logf("Kopplungssuche beendet");
    state = bonded ? ST_WAIT : ST_IDLE;
  }
  if (state != ST_PAIR_SCAN && state != ST_WAIT) return;
  if (ble_gap_disc_active() && now - lastReportAt > SCAN_STALL_MS && now - lastStartTry > SCAN_STALL_MS) {
    scanRestarts++;
    lastStartTry = now;  // once per SCAN_STALL_MS, also if the stop fails
    int rc = ble_gap_disc_cancel();
    logf("Scan liefert seit %lu s nichts - Neustart %u, Stopp rc=%d", (now - lastReportAt) / 1000,
         scanRestarts, rc);
    return;
  }
  if (ble_gap_disc_active() || ble_gap_conn_active()) return;
  if (now - lastStartTry < 500) return;
  lastStartTry = now;
  if (state == ST_WAIT && scanMode == 1) {
    // Directly as initiator: no advertising report, only the connect time.
    advAt = 0;
    cur = nullptr;
    pairingRun = false;
    if (!startConnect(fbAddr, BLE_HS_FOREVER)) state = ST_WAIT;
    return;
  }
  startScan();
}

void startPairing() {
  if (fbConn != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(fbConn, BLE_ERR_REM_USER_CONN_TERM);
  }
  stopMaster();
  pairUntil = millis() + PAIR_SCAN_MS;
  pairRequested = true;
  state = ST_PAIR_SCAN;
  lastStartTry = 0;
  logf("Suche 2 min nach einer Fernbedienung im Kopplungsmodus (\"1\" + \"P\" > 3 s)");
}

void unpair() {
  pairRequested = false;
  if (fbConn != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(fbConn, BLE_ERR_REM_USER_CONN_TERM);
  }
  stopMaster();
  if (bonded) {
    ble_store_util_delete_peer(&fbAddr);
    logf("Kopplung mit %s geloescht", addrText(fbAddr).c_str());
  }
  bonded = false;
  nvs.remove("addr");
  state = ST_IDLE;
}

void setEnabled(bool enable) {
  on = enable;
  nvs.putBool("on", enable);
  if (!enable && fbConn != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(fbConn, BLE_ERR_REM_USER_CONN_TERM);
  }
  logf("%s", enable ? "Eingeschaltet" : "Ausgeschaltet");
}

bool enabled() { return on; }

void sendLeds(const uint8_t* leds) {
  uint16_t conn = fbConn;
  if (!linkReady || conn == BLE_HS_CONN_HANDLE_NONE) return;
  int rc = ble_gattc_write_no_rsp_flat(conn, FB_LED_OUT_HANDLE, leds, r751a::LED_REPORT_LEN);
  if (rc != 0) logf("LEDs an die FB fehlgeschlagen, rc=%d", rc);
}

void setScan(uint8_t mode, uint16_t windowMs, uint16_t intervalMs) {
  scanMode = mode;
  scanWindowMs = windowMs;
  scanIntervalMs = intervalMs;
  nvs.putUChar("mode", mode);
  nvs.putUShort("win", windowMs);
  nvs.putUShort("itvl", intervalMs);
  stopMaster();  // loop() restarts with the new values
  if (state == ST_CONNECTING) state = restState();
  logf("Modus %u, Scan %u/%u ms", mode, windowMs, intervalMs);
}

bool isRemote(const ble_addr_t& addr) {
  return bonded && ble_addr_cmp(&addr, &fbAddr) == 0;
}

uint16_t connHandle() { return fbConn; }
bool ready() { return linkReady; }
int battery() { return batteryPct; }

static void jsonStr(String& j, const char* s) {
  j += '"';
  j += s;  // only our own hex/ASCII text, nothing to escape
  j += '"';
}

void appendJson(String& j) {
  int8_t rssi = 0;
  if (fbConn != BLE_HS_CONN_HANDLE_NONE) ble_gap_conn_rssi(fbConn, &rssi);
  j += ",\"fb\":{\"on\":"; j += on ? "true" : "false";
  j += ",\"state\":"; jsonStr(j, STATE_NAMES[state]);
  j += ",\"addr\":"; jsonStr(j, bonded ? addrText(fbAddr).c_str() : "");
  j += ",\"conn\":"; j += fbConn != BLE_HS_CONN_HANDLE_NONE ? "true" : "false";
  j += ",\"rssi\":"; j += rssi;
  j += ",\"enc\":"; j += fbConn != BLE_HS_CONN_HANDLE_NONE && encAt != 0 ? "true" : "false";
  j += ",\"sec_tries\":"; j += secTries;
  j += ",\"battery\":"; j += batteryPct;
  j += ",\"mode\":"; j += scanMode;
  j += ",\"win\":"; j += scanWindowMs;
  j += ",\"itvl\":"; j += scanIntervalMs;
  j += ",\"wakes\":"; j += wakeCount;
  j += ",\"scan_active\":"; j += ble_gap_disc_active() ? "true" : "false";
  j += ",\"scan_reports\":"; j += scanReports;
  j += ",\"scan_restarts\":"; j += scanRestarts;
  j += ",\"wake_log\":[";
  uint16_t n = wakeCount < WAKE_RING ? wakeCount : WAKE_RING;
  for (uint16_t i = 0; i < n; i++) {
    // [uptime s, adv type, adv RSSI, adv reports, adv->conn ms, conn->enc ms,
    //  enc->first key ms, "first key", reports, link s, "reason"]
    const Wake& w = wakes[(wakeCount - n + i) % WAKE_RING];
    char rec[128];
    snprintf(rec, sizeof(rec), "%s[%lu,\"%s\",%d,%u,%ld,%ld,%ld,\"%02X\",%u,%lu,\"0x%02X\"]",
             i ? "," : "", (unsigned long)w.at, advTypeName(w.advType), w.advRssi, w.advCount,
             (long)w.advToConnMs, (long)w.connToEncMs, (long)w.encToKeyMs, w.firstKey,
             w.reports, (unsigned long)w.linkS, w.reason);
    j += rec;
  }
  j += "],\"att\":"; jsonStr(j, attDump);
  j += ",\"chr\":"; jsonStr(j, chrDump);
  j += "}";
}

}  // namespace rlink
