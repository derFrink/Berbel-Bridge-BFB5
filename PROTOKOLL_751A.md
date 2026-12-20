# Berbel-Fernbedienung "Model 751A" – BLE-Protokoll

Gemessen am 17.10.2026 an einer Fernbedienung F0:45:DA:A9:99:91 (Haube BDL-115-SKE-2-W, Bj. 04/2018),
ausgelesen mit `tools/berbel_probe.py` auf einem Raspberry Pi 3 (BlueZ, gekoppelt mit "Just Works").
Rohdaten: `berbel_dump_20261017_205807.jsonl`.

## Kurzfassung

Die 751A ist eine **reine BLE-HID-Tastatur**. Anders als die BFB 6bT/7bT/8bT aus
[tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote) hat sie **keinen**
Berbel-Service `f004f000-…`. Tasten werden als Tastatur-Keycodes gesendet, und der Status der Haube
kommt (sehr wahrscheinlich) als LED-Output-Report zurück, der die Tastenbeleuchtung steuert.

## Identität

| Feld | Wert |
|---|---|
| Adresse | `F0:45:DA:…` (Texas Instruments, public) |
| Gerätename (0x2A00) | `Hood BLE` |
| Appearance (0x2A01) | `0x0180` Generic Remote Control |
| PnP ID (0x2A50) | `02 9b11 2921 0100` – USB-VID 0x119B (ruwido), PID 0x2129, Ver 0x0001 – identisch mit BFB 8bT |
| Bevorzugte Verbindungsparameter (0x2A04) | `08 00 08 00 31 00 96 00` → Intervall 10 ms, Latenz 49, Timeout 1,5 s |
| HID Information (0x2A4A) | `11 01 00 02` → HID 1.11, Country 0, Flags: normally connectable |
| Protocol Mode | `01` (Report Mode) |

## Advertising

Nur im Kopplungsmodus ("1" + "P" > 3 s, ca. 2 min) sichtbar:
Name `Hood BLE`, 16-bit-UUIDs `0x1812` (HID) und `0x180F` (Battery). Keine Service Data, keine
Herstellerdaten. Im Normalbetrieb ist die Fernbedienung mit der Haube verbunden bzw. ruft nur
die gekoppelte Haube (für fremde Scanner unsichtbar).

Die Haube ist BLE-Central und koppelt selbst: Haube an, Fernbedienung in den Kopplungsmodus → verbunden.

## GATT-Tabelle

| Handle | UUID | Eigenschaften | Inhalt |
|---|---|---|---|
| 0x01 | Service 0x1800 | | Generic Access |
| 0x02 | 0x2A00 | read | `Hood BLE` |
| 0x04 | 0x2A01 | read | `80 01` |
| 0x06 | 0x2A04 | read | `08 00 08 00 31 00 96 00` |
| 0x08 | Service 0x1801 | | Generic Attribute |
| 0x09 | 0x2A05 | indicate | Service Changed |
| 0x0C | Service 0x180A | | Device Information |
| 0x0D | 0x2A50 | read | PnP ID |
| 0x0F | Service 0x180F | | Battery |
| 0x10 | 0x2A19 | read, notify | Batteriestand (z. B. `0x48` = 72 %), Report Reference `04 01` |
| 0x14 | Service 0x1812 | | HID |
| 0x16 | 0x2A4A | read | HID Information |
| 0x18 | 0x2A4C | write-nr | HID Control Point |
| 0x1A | 0x2A4E | read, write-nr | Protocol Mode |
| 0x1C | 0x2A4B | read | Report Map (siehe unten), External Report Ref `0x2A19` |
| 0x1F | 0x2A4D | read, notify | **Input, Report-ID 3** (Consumer Control) |
| 0x23 | 0x2A4D | read, notify | **Input, Report-ID 2** (Tastatur – hier kommen die Tasten) |
| 0x27 | 0x2A4D | read, write-nr, write | **Output, Report-ID 2** (LEDs = Haubenstatus) – Ruhewert `55 55 55` |
| 0x2A | 0x2A4D | read, notify | Input, Report-ID 0x0F (Vendor, 20 Byte) |
| 0x2E | 0x2A4D | read, write-nr, write | Output, Report-ID 0x0F (Vendor, 20 Byte) |

Die Handles stimmen bis 0x2E exakt mit der GATT-Tabelle in berbel-remote überein;
dort folgt bei 0x31 noch der f004-Service, den die 751A nicht hat.

## Report Map

```
05010906a1018502050719e029e71500250175019508810295017508810175089506150025ff0507190029ff8100
1501250375020508093ca1020507193a2941a10205080941093d093f95089100c095010507094ba1020941093d09
3f9100c00507094ea1020941093d093f9100c005070952a1020941093d093f9100c005070951a1020941093d093f
9100c0c0c0050c0901a101850319002aff0375109501150026ff038100c00600ff0900a101850f150025ff750895
140900810209009102c0
```

Dekodiert:

- **Report-ID 2 – Tastatur**
  - Input (8 Byte): Modifier, reserviert, 6 Keycodes (Usage Page 0x07).
  - Output (3 Byte): 12 Felder à 2 Bit, je eine "LED" pro Taste, Werte 1 = aus (`0x41` Indicator Off),
    2 = an (`0x3D` Indicator On), 3 = langsam blinken (`0x3F` Indicator Slow Blink).
    Reihenfolge (LSB zuerst): F1, F2, F3, F4, F5, F6, F7, F8, PageUp, PageDown, Up, Down.
    Ruhewert `55 55 55` = alle 12 aus.
- **Report-ID 3 – Consumer Control**: Input, 16-bit-Usage. Bei keiner Taste beobachtet.
- **Report-ID 0x0F – Vendor (0xFF00)**: je 20 Byte Input und Output. Bei keiner Taste beobachtet,
  vermutlich Service/Firmware-Kanal.

## Tastencodes (Input, Report-ID 2, Handle 0x23)

Drücken: `00 00 <code> 00 00 00 00 00`, Loslassen: `00 00 00 00 00 00 00 00`.

| Taste | Code | HID-Usage | berbel-remote-Code (6bT) | LED-Feld im Output-Report |
|---|---|---|---|---|
| Power | `0x66` | Keyboard Power | 0x01 | – |
| Stufe 1 | `0x3A` | F1 | 0x02 | Feld 0 |
| Stufe 2 | `0x3B` | F2 | 0x03 | Feld 1 |
| Stufe 3 | `0x3C` | F3 | 0x04 | Feld 2 |
| P (Power-Stufe) | `0x3D` | F4 | 0x05 | Feld 3 |
| Synchronisation | `0x3E` | F5 | 0x07 | Feld 4 |
| Umluft | `0x3F` | F6 | 0x08 | Feld 5 |
| Multifunktion | `0x40` | F7 | 0x0B | Feld 6 |
| Nachlauf | `0x41` | F8 | 0x0C | Feld 7 |
| Licht oben (Effekt) | `0x4B` | Page Up | 0x06 | Feld 8 |
| Licht unten (Kochfeld) | `0x4E` | Page Down | 0x0A | Feld 9 |
| Lift hoch | `0x52` | Up Arrow | 0x09 | Feld 10 |
| Lift runter | `0x51` | Down Arrow | 0x0D | Feld 11 |

Ein langes Drücken ist dasselbe Paar mit späterem Loslassen (wie bei den neueren Fernbedienungen).

## Mit der Haube gemessen (19.10.2026, ESP32-Emulator)

**Advertising der Original-751A im Kopplungsmodus** (btmon, Pi 3):
`02 01 05 | 03 19 80 01 | 05 02 12 18 0F 18 | 04 0D 0C 05 00 | 09 09 "Hood BLE"`
(Flags, Appearance, *unvollständige* UUID-Liste, Class of Device 0x00050C, Name),
Scan Response `09 09 "Hood BLE"`.

**Kopplung:** Die Haube koppelt **beim Einschalten**: Fernbedienung bzw. Emulator in den
Kopplungsmodus bringen, dann die Haube über die Sicherung stromlos machen und wieder einschalten.
(Die Tastenkombination "Power + Licht 5 s" an der Haube, die für die Skyline Frame beschrieben ist,
hat bei dieser Haube nie funktioniert.) Haube = Cypress `00:A0:50:42:28:1E`,
verbindet mit 30 ms Intervall, Latenz 0, **500 ms Supervision Timeout**, akzeptiert eine Erhöhung
auf 6 s. Sie liest keine GATT-Werte (feste Handles), abonniert 0x20 (Report 3) und 0x24 (Report 2),
schreibt den LED-Report auf 0x28. Legacy Just Works, Bonding.

**LED-Output-Report** (bestätigt):

| Zustand | Report |
|---|---|
| Lampentest bei jedem Verbinden | `AA AA AA` |
| alles aus | `55 55 55` |
| Stufe 1 / 2 / 3 | `56 55 55` / `59 55 55` / `65 55 55` |
| Power-Stufe | `D5 55 55` (P blinkt) |
| Nach „Aus“ aus laufender Stufe: Nachlauf | `56 D5 55` (Stufe 1 an, Nachlauf blinkt) |
| Licht oben / unten | Byte 2 Bits 0-1 / 2-3 = 2, z. B. `55 55 56` / `55 55 59` |
| Lift unten / oben | Runter- bzw. Hoch-LED an: `55 55 95` / `55 55 65` (zeigt die Position) |

Power (0x66) bei ausgeschalteter Haube schaltet ein, die Haube fährt dabei runter. Power während
eine Stufe läuft startet den Nachlauf (Stufe 1, Nachlauf blinkt). Ein zweites Power schaltet ganz aus.

## Mit dem ESP32 als Zentrale gemessen (24.10.2026)

Der ESP32 hat die Rolle der Haube übernommen (`firmware/src/remote_link.cpp`):
- Kopplung: FB im Kopplungsmodus, ESP verbindet (23 ms nach dem ersten ADV_IND), Link 503 ms später
  verschlüsselt, nach 548 ms gekoppelt (Legacy Just Works, Key 16). Bei -89 dBm hing der erste Versuch.
- ATT-Tabelle per Find Information bestätigt die Handles oben (CCCDs 0x0B, 0x12, 0x21, 0x25, 0x2C;
  Eigenschaften: 0x24 = 0x12 read/notify, 0x28 = 0x0E read/write-nr/write).
- 10 s nach dem Connect verlangt die FB per L2CAP 10 ms Intervall, Latenz 49, Timeout 1,5 s.
- Akku (0x11) lieferte 53 %.
- Im Leerlauf hält die FB die Verbindung (> 3 min ohne Taste beobachtet) und trennt nicht von selbst.

## Offen

- **Verbindungsabbruch alle 1,5–3 min** mit HCI 0x22 (LL Response Timeout) auf ESP32-Seite. Ein
  LE Ping ist es nicht (Authenticated Payload Timeout auf 655 s gesetzt). Die Haube verbindet danach
  selbst neu.
- **Ob die Haube Adresse/OUI prüft** (bei den neueren Hauben: nur TI-OUIs) und ob sie Name/Appearance/PnP-ID prüft.
- Bedeutung von Report-ID 3 und 0x0F.

## Folgerung für einen ESP32-Emulator

Ein ESP32 (NimBLE) muss sich als BLE-HID-Peripheral `Hood BLE` mit genau dieser Report Map, der
GATT-Reihenfolge oben, TI-OUI-Adresse, Appearance 0x0180 und PnP-ID `029b1129210100` ausgeben,
Legacy-Pairing "Just Works" mit Bonding erlauben, Tasten als Report-ID-2-Notifications senden und
den Output-Report der Haube als Status auswerten. Grundlage kann die berbel-remote-Firmware sein
(MAC-Spoofing, MQTT/Home-Assistant-Anbindung); ersetzt werden Advertising, der f004-Service und
die Status-Dekodierung.
