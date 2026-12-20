// Link to the original 751A remote: the ESP32 plays the hood towards it (BLE
// central) and passes its keys on to the hood (PLAN_FB_BRUECKE.md, phase 1).
#pragma once
#include <Arduino.h>
#include <NimBLEDevice.h>

namespace rlink {

// Called in the NimBLE host task for every key report (8 bytes) of the remote.
typedef void (*KeyReportFn)(const uint8_t* report, uint16_t len);

// After NimBLE init and the GATT table (NVS must be up). `hoodLeds` is the
// last LED report from the hood, sent to the remote when it connects.
void setup(Print& log, const uint8_t* hoodLeds, KeyReportFn onKeyReport);
// The hood's LED report, passed on so the remote's key LEDs show its state.
void sendLeds(const uint8_t* leds);
// From loop(). Nothing runs while the hood's pairing mode is active or
// `radioBusy` (high duty directed advertising to the hood is running: the
// controller's scanner got stuck for good when both overlapped, 2026-10-25).
void loop(bool hoodPairing, bool radioBusy);
// Stops our scan / connect attempt, e.g. right before a high duty burst.
void stopScan();

void startPairing();  // 2 min: connect and bond to a remote in pairing mode
void unpair();
void setEnabled(bool on);
bool enabled();
// mode 0: scan, then connect (logs the advertising); 1: connect directly
void setScan(uint8_t mode, uint16_t windowMs, uint16_t intervalMs);

// True for the bonded remote's address, so the hood code can skip its bond.
bool isRemote(const ble_addr_t& addr);
uint16_t connHandle();  // BLE_HS_CONN_HANDLE_NONE when not connected
bool ready();           // connected, encrypted and subscribed
int battery();          // %, -1 = not read yet (read at every connect)

// ,"fb":{...} for /api/state
void appendJson(String& j);

}  // namespace rlink
