# Berbel-Fernbedienung BFB 5 ("Model 751A") – BLE-Protokoll

Gemessen im Oktober 2026 an einer Fernbedienung BFB 5 / 751A (Adresse F0:45:DA:A9:99:91) und der
zugehörigen Haube Skyline Edge BDL-115-SKE-2-W (Baujahr 2018). Wie die Werte zustande kamen,
steht in [`ENTWICKLUNG.md`](ENTWICKLUNG.md).

## Quellen

Die Spalte **Quelle** in den Tabellen sagt, woher ein Wert stammt:

| Quelle | Bedeutung |
|---|---|
| Scan | BLE-Scan mit `bleak` unter Windows, Fernbedienung im Kopplungsmodus |
| Pi | Am Raspberry Pi (BlueZ) mit der Fernbedienung gekoppelt und ausgelesen |
| btmon | Funkmitschnitt mit `btmon` am Raspberry Pi |
| Betrieb | Beobachtet mit dem ESP32 an der Haube (Log, LED-Report, Home Assistant) |
| Vergleich | Abgeglichen mit [tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote) |
| **Annahme** | Nicht gemessen, nur abgeleitet. Bei Abweichungen zuerst hier suchen |

## Kurzfassung

Die 751A ist eine **reine BLE-HID-Tastatur**. Anders als die BFB 6bT/7bT/8bT aus
[tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote) hat sie **keinen**
Berbel-Service `f004f000-…`. Tasten werden als Tastatur-Keycodes gesendet. Den Status meldet die
Haube über den LED-Output-Report zurück, der die Tastenbeleuchtung der Fernbedienung steuert.

## Identität

| Feld | Wert | Quelle |
|---|---|---|
| Adresse | `F0:45:DA:…` (Texas Instruments, public) | Scan |
| Gerätename (0x2A00) | `Hood BLE` | Scan, Pi |
| Appearance (0x2A01) | `0x0180` Generic Remote Control | Pi |
| PnP ID (0x2A50) | `02 9b11 2921 0100` – USB-VID 0x119B (ruwido), PID 0x2129, Ver 0x0001 – identisch mit BFB 8bT | Pi, Vergleich |
| Bevorzugte Verbindungsparameter (0x2A04) | `08 00 08 00 31 00 96 00` → Intervall 10 ms, Latenz 49, Timeout 1,5 s | Pi |
| HID Information (0x2A4A) | `11 01 00 02` → HID 1.11, Country 0, Flags: normally connectable | Pi |
| Protocol Mode | `01` (Report Mode) | Pi |

## Advertising

Quelle: Scan, btmon. Nur im Kopplungsmodus ("1" + "P" > 3 s, ca. 2 min) sichtbar:
Name `Hood BLE`, 16-bit-UUIDs `0x1812` (HID) und `0x180F` (Battery). Keine Service Data, keine
Herstellerdaten. Im Normalbetrieb ist die Fernbedienung mit der Haube verbunden bzw. ruft nur
die gekoppelte Haube (für fremde Scanner unsichtbar).

Die Haube ist BLE-Central und koppelt selbst: Haube an, Fernbedienung in den Kopplungsmodus → verbunden.

## GATT-Tabelle

Quelle: Pi (alle Handles und Werte). Abgleich der Handles: Vergleich.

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

Quelle: Pi, Byte für Byte gelesen. Die Dekodierung unten folgt der HID-Spezifikation.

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

Quelle der Codes: Pi, jede Taste einzeln gedrückt und den Report mitgeschrieben. Stufen, Power,
Licht, Lift und Nachlauf wirken auch vom ESP32 aus an der Haube (Betrieb). Die Spalte berbel-remote-Code ist Vergleich.
Die Zuordnung Taste → LED-Feld folgt der Reihenfolge in der Report Map. Ob die Haube das Feld
wirklich setzt, steht in der letzten Spalte.

| Taste | Code | HID-Usage | berbel-remote-Code (6bT) | LED-Feld im Output-Report | LED von der Haube gesetzt |
|---|---|---|---|---|---|
| Power | `0x66` | Keyboard Power | 0x01 | – | – |
| Stufe 1 | `0x3A` | F1 | 0x02 | Feld 0 | Betrieb |
| Stufe 2 | `0x3B` | F2 | 0x03 | Feld 1 | Betrieb |
| Stufe 3 | `0x3C` | F3 | 0x04 | Feld 2 | Betrieb |
| P (Power-Stufe) | `0x3D` | F4 | 0x05 | Feld 3 | Betrieb |
| Synchronisation | `0x3E` | F5 | 0x07 | Feld 4 | nie beobachtet |
| Umluft | `0x3F` | F6 | 0x08 | Feld 5 | nein, bleibt bei aktiver Umluft aus (Betrieb) |
| Multifunktion | `0x40` | F7 | 0x0B | Feld 6 | nie beobachtet |
| Nachlauf | `0x41` | F8 | 0x0C | Feld 7 | Betrieb |
| Licht oben (Effekt) | `0x4B` | Page Up | 0x06 | Feld 8 | Betrieb |
| Licht unten (Kochfeld) | `0x4E` | Page Down | 0x0A | Feld 9 | Betrieb |
| Lift hoch | `0x52` | Up Arrow | 0x09 | Feld 10 | Betrieb |
| Lift runter | `0x51` | Down Arrow | 0x0D | Feld 11 | Betrieb |

Ein langes Drücken ist dasselbe Paar mit späterem Loslassen (wie bei den neueren Fernbedienungen).

## Haube und Fernbedienung im Betrieb

Quelle dieses Abschnitts: Betrieb, das Advertising der Original-Fernbedienung: btmon.

**Rollen:** Die Haube ist BLE-Central, die Fernbedienung Peripheral. Die Haube verbindet mit 30 ms
Intervall, Latenz 0 und nur **500 ms Supervision Timeout**, akzeptiert aber eine Erhöhung auf 6 s.
Sie liest keine GATT-Werte (feste Handles), abonniert 0x20 (Report 3) und 0x24 (Report 2) und
schreibt den LED-Report auf 0x28. Pairing: Legacy "Just Works" mit Bonding.
Die Haube speichert nur **eine** Fernbedienung.

**Advertising im Kopplungsmodus** (Original-751A):
`02 01 05 | 03 19 80 01 | 05 02 12 18 0F 18 | 04 0D 0C 05 00 | 09 09 "Hood BLE"`
(Flags, Appearance, *unvollständige* UUID-Liste, Class of Device 0x00050C, Name),
Scan Response `09 09 "Hood BLE"`.

**Kopplung:** Ist die bisherige Fernbedienung nicht verbunden, koppelt sich die Haube **von selbst**
mit einem Gerät im Kopplungsmodus, ohne Eingriff an der Haube (beobachtet beim Wechsel zwischen zwei
ESP32, nicht mit der Original-Fernbedienung als Vorgänger). Notfalls die Haube über die Sicherung
stromlos machen und wieder einschalten, auch dann koppelt sie. Die für die Skyline Frame
beschriebene Tastenkombination "Power + Licht 5 s" funktioniert bei dieser Haube nicht. Beim
Stromlosmachen kann die Haube ihre Lift-Referenz verlieren (der Lift fährt dann nur ~1 cm). Abhilfe:
grauer Taster neben dem Filter unter der Abdeckung, gedrückt halten, bis die Haube oben ist.

**Leerlauf:** Ohne Tastendruck beendet die Haube die Verbindung etwa 100 s nach der letzten Aktivität.
Die Original-Fernbedienung ruft die Haube nach einem Tastendruck mit **High-Duty-Directed-Advertising**
und ist dann in rund 1 s wieder verbunden. Mit normalem Advertising verbindet die Haube erst nach etwa
30 s neu.

**LED-Output-Report:**

| Zustand | Report | Quelle |
|---|---|---|
| Lampentest bei jedem Verbinden | `AA AA AA` | Betrieb |
| alles aus | `55 55 55` | Betrieb |
| Stufe 1 / 2 / 3 | `56 55 55` / `59 55 55` / `65 55 55` | Betrieb |
| Power-Stufe | `D5 55 55` (P blinkt) | Betrieb |
| Nach "Aus" aus laufender Stufe: Nachlauf | `56 D5 55` (Stufe 1 an, Nachlauf blinkt) | Betrieb |
| Licht oben / unten | Byte 2 Bits 0-1 / 2-3 = 2, z. B. `55 55 56` / `55 55 59` | Betrieb |
| Lift unten / oben | Runter- bzw. Hoch-LED an: `55 55 95` / `55 55 65` (zeigt die Position) | Betrieb |
| Lift fährt | LED der Fahrtrichtung leuchtet (an, nicht blinkend), z. B. `55 55 95` beim Runterfahren | Betrieb |
| Umluft aktiv | Umluft-LED bleibt aus, der Report zeigt Umluft nicht | Betrieb |

Die Haube antwortet etwa 0,1 s nach einem Tastendruck mit dem neuen LED-Report.

**Tastenverhalten:** Power bei ausgeschalteter Haube schaltet ein, die Haube fährt dabei runter.
Power während eine Stufe läuft startet den Nachlauf (Stufe 1, Nachlauf blinkt), ein zweites Power
schaltet ganz aus. Die Nachlauf-Taste (`0x41`) beendet einen laufenden Nachlauf nicht, die Haube
reagiert darauf nicht. Die Lift-Tasten sind Umschalter: Der erste Druck fährt, derselbe Druck noch einmal
stoppt.

## Die Fernbedienung als Peripheral

Gemessen mit dem ESP32 in der Rolle der Haube:

- Die FB verlangt 10 s nach dem Connect per L2CAP 10 ms Intervall, Latenz 49, Timeout 1,5 s.
- Akku auf Handle 0x11 (Prozent).
- Im Leerlauf trennt die FB nach einiger Zeit und ruft danach alle 5-15 s kurz per `ADV_DIRECT_IND`.
  Diese kurzen Rufe reichen für einen Connect meist nicht. Nach einem Tastendruck wirbt die FB
  durchgehend, ist nach ~0,6 s verbunden und ~0,7 s später verschlüsselt. Den ersten Druck puffert
  sie und liefert ihn nach.

## Nicht geklärt

- Ob die Haube Adresse/OUI, Name, Appearance oder PnP-ID prüft. Der ESP32 übernimmt sicherheitshalber
  alles vom Original (eigene Adresse, aber mit TI-OUI `F0:45:DA`).
- Bedeutung von Report-ID 3 und 0x0F. Bei keiner Taste beobachtet.
- Ob die Haube die LEDs von Synchronisation und Multifunktion je setzt.
- Ob Umluft aktiv ist, lässt sich nicht ablesen: Die Haube setzt die Umluft-LED nicht.
