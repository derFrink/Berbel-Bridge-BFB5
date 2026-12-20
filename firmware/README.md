# Berbel-Fernbedienung 751A als ESP32 – Home-Assistant-Brücke

Diese Firmware macht einen ESP32-WROOM-32 zu einer zweiten Fernbedienung "Model 751A" für die
Berbel Skyline Edge (BDL-115-SKE-2-W, Baujahr 2018). Home Assistant steuert die Haube dann über
MQTT. Die Entitäten erscheinen automatisch per MQTT-Discovery.

Grundlage ist [tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote) (MIT).
Advertising, GATT-Tabelle und Statusauswertung sind an die 751A angepasst. Die 751A ist eine reine
BLE-HID-Tastatur, Details stehen in [`../PROTOKOLL_751A.md`](../PROTOKOLL_751A.md).

## Was der ESP32 nachbildet

- BLE-Adresse mit TI-OUI `F0:45:DA`, die letzten drei Bytes kommen aus der Chip-MAC.
  Die Adresse der Original-Fernbedienung wird nie verwendet.
- Name `Hood BLE`, Appearance `0x0180`, PnP-ID `02 9B11 2921 0100`, HID-Info `11 01 00 02`.
- GATT-Tabelle in derselben Reihenfolge wie das Original, so aufgebaut, dass auch die Handles
  übereinstimmen sollten. Die Report Map ist Byte für Byte gleich. Beim Start prüft die Firmware die
  wichtigsten Handles und meldet Abweichungen im Log (`[GATT] WARNUNG`).
- Legacy-Pairing "Just Works" mit Bonding, es wird nur der LTK verteilt.
- Tasten gehen als Input-Report ID 2 an die Haube (`00 00 <Code> 00 …`, danach Loslassen),
  Standard-Haltezeit 100 ms.
- Den Output-Report ID 2 (Tasten-LEDs) schreibt die Haube. Er wird roh veröffentlicht und als
  Haubenstatus ausgewertet.

Getestet mit einer Skyline Edge BDL-115-SKE-2-W (2018) und ihrer Original-Fernbedienung 751A.
Andere Hauben mit derselben Fernbedienung funktionieren vermutlich, sind aber nicht geprüft.

## Einrichtung (für neue Nutzer)

1. Einmalig per USB flashen: `python -m platformio run -t upload` (im Ordner `firmware/`).
2. Handy oder PC mit dem WLAN-Hotspot **Berbel-Setup** verbinden. Die Seite öffnet sich selbst, sonst http://192.168.4.1 aufrufen.
3. Dort das Heim-WLAN eintragen. Der ESP startet neu und ist danach unter http://berbel-751a.local (oder seiner IP) erreichbar.
4. Auf dieser Seite unter **Einstellungen** den MQTT-Broker eintragen (Host, Port, Benutzer, Passwort).
5. **Haube koppeln**: Haube nach oben fahren, "Haube koppeln (2 min)" drücken (WLAN und Seite sind 2 min weg), Haube über die Sicherung aus- und wieder einschalten, nach ca. 1 min Seite neu laden.
6. Optional **Original-Fernbedienung** koppeln: "FB koppeln (2 min)" drücken, dann an der FB "1" + "P" > 3 s halten. Die Haube bleibt verbunden.

Spätere Updates: auf der Seite unter **Einstellungen → Firmware-Update** die Datei `.pio/build/esp32dev/firmware.bin` hochladen.

Werksreset (löscht WLAN, MQTT und beide Kopplungen): **BOOT**-Taste ≥ 10 s halten oder der Button **Werksreset** in der Seite. (BOOT 3–10 s = Haube koppeln.)

Ein Eintrag von WLAN-Daten in `config.h` ist nicht nötig, alles wird über die Weboberfläche eingestellt.

## Bauen und per USB flashen

Voraussetzung ist [PlatformIO](https://platformio.org/) (z. B. `pip install platformio` oder die
VS-Code-Erweiterung). Die Befehle laufen im Ordner `firmware/`:

```bash
python -m platformio run
```

```bash
python -m platformio run -t upload
```

```bash
python -m platformio device monitor
```

- **USB-Treiber:** ESP32-Boards nutzen meist einen CH340- oder CP2102-USB-Seriell-Chip. Erscheint
  unter Windows kein COM-Port im Geräte-Manager, den passenden Treiber installieren:
  CH340/CH341 von WCH (wch-ic.com), CP210x von Silicon Labs (silabs.com, "CP210x USB to UART Bridge VCP Drivers").
  Achte auf ein USB-**Daten**kabel, reine Ladekabel funktionieren nicht.
- Wenn der Upload bei `Connecting....` hängen bleibt: **BOOT** gedrückt halten, bis das Schreiben beginnt.
- Später geht es auch per WLAN: Firmware-Update in der Weboberfläche oder `python -m platformio run -e ota -t upload` (Host `berbel-751a.local`).

Die blaue LED (GPIO 2) zeigt den Zustand: blinkt schnell = Kopplungsmodus, blinkt langsam = wartet
auf die Haube, aus = verbunden.

## Mit der Haube koppeln (Details)

Bei der Original-Fernbedienung hält man "1" + "P" > 3 s, und die Haube koppelt **beim Einschalten**:
Sie wird dazu über die Sicherung kurz stromlos gemacht (eine Tastenkombination an der Haube
selbst gibt es bei dieser Haube nicht). Beim ESP32 gilt dasselbe:

1. ESP32 in den Kopplungsmodus bringen, eine der Möglichkeiten:
   - **BOOT**-Taste am ESP32 3–10 s halten und loslassen.
   - Auf der Weboberfläche (**Haube koppeln**) oder in Home Assistant **Kopplungsmodus** drücken.
2. Innerhalb der 2 Minuten die Haube über die Sicherung stromlos machen und wieder einschalten.
3. Der Kopplungsmodus endet früher, sobald die Haube gekoppelt hat
   (Log: `Kopplung erfolgreich`, in HA: **BLE Verbindung** = verbunden).
4. Danach mit einer Taste testen, z. B. **Unterlicht** in Home Assistant.

Hinweise:
- Die Haube verbindet sich als BLE-Central selbst. Den ESP32 so nah wie möglich an die Haube legen.
- Die Haube kennt nur **eine** Fernbedienung. Nach dem Koppeln des ESP32 reagiert sie nicht mehr
  direkt auf die Original-Fernbedienung. Die Original-Fernbedienung wird deshalb am ESP32 gekoppelt
  (Weboberfläche: **FB koppeln**) und bedient die Haube über ihn.
- Koppelt die Haube gar nicht, im Log nach `insufficient authentication` oder
  `pairing rejected` suchen. Versuchsweise `HID_REQUIRE_ENCRYPTION false` in `config.h` setzen.
- Der Button **Kopplungen löschen** (in HA standardmäßig deaktiviert) entfernt die gespeicherte Kopplung.

## Weboberfläche

<img src="../docs/screenshots/web-uebersicht.png" alt="Weboberfläche des ESP32" width="600">

Unter `http://berbel-751a.local/` bzw. der IP des ESP32 gibt es eine Seite mit:

- **Status** der Haube (Verbindung, Lüfter, Licht, Nachlauf, Lift), von MQTT, WLAN und Fernbedienung.
- **Tasten:** alle 13 Tasten direkt, ohne MQTT.
- **Haube koppeln** und **Original-Fernbedienung** mit kurzer Anleitung.
- **Einstellungen:** WLAN, MQTT-Broker (auch ganz abschaltbar, um Fehler beim Broker auszuschließen),
  Firmware-Update per Datei, Werksreset.
- **Experte** (eingeklappt): Diagnosewerte, Rohcode mit Haltezeit, Advertising-Modus, Abbruchprotokoll,
  Scan-Einstellungen der Fernbedienung und das Firmware-Log.

Während der Kopplung und für ein paar Sekunden nach jedem Verbindungsaufbau der Haube pausiert der
ESP32 sein WLAN, die Seite meldet dann kurz „nicht erreichbar“.

## Verbindungsabbrüche und Keep-Alive

Die Haube beendet die Verbindung etwa 100 s nach der letzten Aktivität (so macht sie es auch mit der
Original-Fernbedienung). Damit sie danach schnell zurückkommt, ruft der ESP32 sie wie die
Original-Fernbedienung mit High-Duty-Directed-Advertising ("Schnellruf", Standard). Sie ist dann in
wenigen Sekunden wieder verbunden statt nach rund 30 s. Damit es gar nicht erst zur Trennung kommt,
sendet der ESP32 alle 40 s einen leeren Tastenbericht ("keine Taste gedrückt"), der die Haube wach
hält (`BLE_KEEPALIVE_MS` in `config.h`, `0` schaltet es ab). Die Weboberfläche zählt
Keep-Alives und BLE-Abbrüche, bei einem Abbruch mit Fehlercode, Verbindungsdauer und Pause seit der
letzten LED-Meldung.

## Lift

Die Lift-Tasten sind Umschalter: Ein Druck startet die Fahrt, derselbe Druck während der Fahrt stoppt
sie. Verliert die Haube ihre Lift-Referenz (z. B. nach dem Abschalten der Sicherung), fährt sie nur
etwa 1 cm: neben dem Filter unter einer Abdeckung gibt es einen dicken grauen Taster, der gedrückt
gehalten die Haube manuell referenziert. Zum Koppeln die Haube vorher möglichst oben parken.

## Mosquitto in Home Assistant OS

1. **Einstellungen → Add-ons → Add-on-Store** öffnen, **Mosquitto broker** installieren und starten.
   "Beim Booten starten" aktivieren.
2. **Einstellungen → Personen → Benutzer** (ggf. "Erweiterter Modus" im Profil einschalten): einen
   eigenen Benutzer anlegen, z. B. `mqtt-berbel`. Diese Daten (Benutzer/Passwort) und die IP-Adresse des Raspberry Pi als Host (Port `1883`) kommen in die Weboberfläche des ESP32 unter Einstellungen → MQTT.
3. **Einstellungen → Geräte & Dienste**: Die Integration **MQTT** wird meist automatisch gefunden,
   dann auf "Konfigurieren" klicken. Sonst manuell hinzufügen, Broker `core-mosquitto`.
4. Nach dem Flashen erscheint unter MQTT das Gerät **Berbel Haube**.

## Entitäten in Home Assistant

| Entität | Typ | Taste / Funktion |
|---|---|---|
| Lüfter | Select (Aus, Stufe 1–3, Power) | 0x3A–0x3D; "Aus" drückt Power (nur bei bekanntem Status) |
| Oberlicht | Licht | Licht oben 0x4B (Umschalter) |
| Unterlicht | Licht | Licht unten 0x4E (Umschalter) |
| Nachlauf | Schalter | 0x41 (Umschalter) |
| Hochfahren / Herunterfahren | Button | 0x52 / 0x51 |
| Ein/Aus | Button | Power 0x66 |
| Multifunktion | Button | 0x40 |
| Synchronisation | Button | 0x3E |
| Umluft | Button | 0x3F |
| Kopplungsmodus | Button (Konfiguration) | startet 2 min Kopplungsmodus |
| Kopplungen löschen | Button (Konfiguration, deaktiviert) | löscht gespeicherte Bonds |
| BLE Verbindung, Kopplungsmodus aktiv | Binärsensor (Diagnose) | |
| Status Raw | Sensor (Diagnose) | letzter LED-Report als Hex, z. B. `55 55 55` |
| Status LEDs | Sensor (Diagnose) | lesbar, z. B. `Stufe2:an LichtUnten:an` |
| Letzter Befehl | Sensor (Diagnose) | Ergebnis des letzten Sollzustands |
| Log / Remote Log | Sensor / Schalter (Diagnose) | Firmware-Log per MQTT |
| Fernbedienung Taste | Ereignis | jeder Druck der Original-FB, `event_type` z. B. `licht_unten`, `stufe_2`, `kombination` |
| Fernbedienung Akku | Sensor (Diagnose) | Akku der Original-FB in %, gelesen bei jedem Verbindungsaufbau |
| Fernbedienung verbunden | Binärsensor (Diagnose) | Link zur Original-FB; im Leerlauf trennt die FB von selbst, das ist normal |
| Fernbedienung koppeln | Button (Konfiguration) | 2 min nach der FB im Kopplungsmodus suchen ("1" + "P" > 3 s) |

Lüfter, Licht und Nachlauf sind **Sollzustände**: Der ESP32 drückt die Taste nur, wenn der LED-Report
der Haube davon abweicht, und prüft am nächsten Report, ob es geklappt hat. Lüfterstufen 1–3/P
werden bei Bedarf einmal wiederholt. Umschalttasten (Licht, Nachlauf, Power für "Aus") nur dann,
wenn die Haube geantwortet hat und sich nichts geändert hat; ohne Antwort wird nicht nochmal
gedrückt. Während eines Verbindungsabbruchs bleibt der Sollwert bis 90 s erhalten und wird nach dem
Reconnect am frischen Zustand neu bewertet. Das Ergebnis zeigt der Sensor **Letzter Befehl**
(z. B. `Luefter Stufe 2: ok (130 ms, 1. Versuch)`).

## MQTT-Topics

| Topic | Inhalt |
|---|---|
| `berbel/751a/state` | Status als JSON (retained) |
| `berbel/751a/status/raw` | jeder Output-Report ID 2 der Haube, roh als Hex |
| `berbel/751a/rx` | alle anderen Schreibzugriffe der Haube (Report 0x0F, Protocol Mode, Control Point) |
| `berbel/751a/debug/send` | beliebigen Tastencode senden: `3A` oder `3A:2000` (2000 ms halten) |
| `berbel/751a/log` | Log-Zeilen, wenn Remote Log an ist |
| `berbel/751a/remote/key` | Druck an der Original-FB: `{"event_type":"stufe_2","code":"3B","an_haube":true}` |
| `berbel/751a/remote/state` | Original-FB: `{"conn":"ON","battery":52}` (retained) |
| `berbel/751a/remote/pairing/set` | beliebige Nachricht: Kopplungssuche für die Original-FB starten |

Beispiel zum Messen, was die Haube bei Stufe 2 meldet: Remote Log einschalten,
`3B` an `berbel/751a/debug/send` schicken und `berbel/751a/status/raw` beobachten
(z. B. mit MQTT Explorer oder unter Einstellungen → Geräte & Dienste → MQTT → Konfigurieren → "Auf ein Topic hören").
