# Berbel-Fernbedienung BFB 5 (751A) als ESP32 – Home-Assistant-Brücke

Diese Firmware macht einen ESP32-WROOM-32 zu einer zweiten Fernbedienung BFB 5 ("Model 751A") für die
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

Getestet mit einer Skyline Edge BDL-115-SKE-2-W (2018) und ihrer Original-Fernbedienung BFB 5 (751A).
Andere Hauben mit derselben Fernbedienung funktionieren vermutlich, sind aber nicht geprüft.

## Einrichtung (für neue Nutzer)

1. Einmalig per USB flashen: die fertige Datei aus den Releases (siehe [unten](#fertige-firmware-ohne-platformio-flashen)) oder selbst bauen mit `python -m platformio run -t upload` (im Ordner `firmware/`).
2. Handy oder PC mit dem WLAN-Hotspot **Berbel-Setup** verbinden. Die Seite öffnet sich selbst, sonst http://192.168.4.1 aufrufen.
3. Dort das Heim-WLAN eintragen. Der ESP startet neu und ist danach unter http://berbel-751a.local (oder seiner IP) erreichbar.
4. Auf dieser Seite unter **Einstellungen** den MQTT-Broker eintragen (Host, Port, Benutzer, Passwort).
5. **Haube koppeln**: Haube nach oben fahren, "Haube koppeln (2 min)" drücken (WLAN und Seite sind bis zu 2 min weg), nach ca. 1 min Seite neu laden. Nur wenn es so nicht klappt: Haube in dieser Zeit über die Sicherung aus- und wieder einschalten.
6. Optional **Original-Fernbedienung** koppeln: "FB koppeln (2 min)" drücken, dann an der FB "1" + "P" > 3 s halten. Die Haube bleibt verbunden.

Schritt 5 und 6 im Detail, mit Erfolgskontrolle und Hilfe bei Problemen: [Koppeln](#koppeln).

Spätere Updates: auf der Seite unter **Einstellungen → Firmware-Update** die Datei `…-update.bin` aus den Releases hochladen (oder beim Selbstbauen `.pio/build/esp32dev/firmware.bin`).

Werksreset (löscht WLAN, MQTT und beide Kopplungen): **BOOT**-Taste ≥ 10 s halten oder der Button **Werksreset** in der Seite. (BOOT 3–10 s = Haube koppeln.)

Ein Eintrag von WLAN-Daten in `config.h` ist nicht nötig, alles wird über die Weboberfläche eingestellt.

## Fertige Firmware ohne PlatformIO flashen

In den [Releases](https://github.com/derFrink/Berbel-Bridge-BFB5/releases/latest) liegen zwei Dateien:

| Datei | Wofür |
|---|---|
| `berbel-bridge-bfb5-<Version>-komplett.bin` | Erstes Flashen per USB, an Adresse **0x0** |
| `berbel-bridge-bfb5-<Version>-update.bin` | Spätere Updates über die Weboberfläche |

Am einfachsten geht das erste Flashen im Browser (Chrome oder Edge am PC):

1. ESP32 per USB-Datenkabel anschließen (Treiber siehe unten).
2. https://espressif.github.io/esptool-js/ öffnen, Baudrate 460800, **Connect** und den COM-Port
   wählen.
3. Bei Flash Address **0x0** eintragen, die Datei `…-komplett.bin` wählen und **Program** drücken.
4. Danach den ESP32 kurz vom Strom nehmen. Er startet mit dem Hotspot **Berbel-Setup**.

Mit esptool auf der Kommandozeile geht es so (COM-Port anpassen):

```bash
python -m esptool --chip esp32 --port COM3 write_flash 0x0 berbel-bridge-bfb5-<Version>-komplett.bin
```

Die fertigen Dateien enthalten keine WLAN- oder MQTT-Daten, alles wird in der Weboberfläche
eingestellt. Lizenzen der enthaltenen Bibliotheken: [`../THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md).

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

## Koppeln

Gekoppelt wird zweimal, in dieser Reihenfolge:

1. **Haube ↔ ESP32:** Der ESP32 wird die Fernbedienung der Haube.
2. **Original-Fernbedienung ↔ ESP32** (optional): Die Fernbedienung bedient die Haube danach über
   den ESP32.

Die Haube speichert nur **eine** Fernbedienung. Nach Teil 1 reagiert sie nicht mehr direkt auf die
Original-Fernbedienung. Deshalb gibt es Teil 2.

### Teil 1: Haube mit dem ESP32 koppeln

Die Haube koppelt sich **von selbst** mit einem Gerät im Kopplungsmodus, sobald ihre bisherige
Fernbedienung nicht mehr verbunden ist. Eine Tastenkombination an der Haube gibt es dafür nicht.
Klappt es so nicht, hilft Aus- und Einschalten über die Sicherung.

Geprüft ist das mit zwei ESP32 im Wechsel: Der bisherige wurde stromlos gemacht, die Haube koppelte
sich dann in wenigen Sekunden mit dem anderen. War bisher die Original-Fernbedienung gekoppelt, ist
der Weg ohne Sicherung noch nicht geprüft.

**Vorher:**
- Der ESP32 ist eingerichtet (WLAN) und liegt an seinem späteren Platz, möglichst nah an der Haube.
- **Die bisherige Fernbedienung ist nicht verbunden.** Einen anderen ESP32 vom Strom nehmen. Die
  Original-Fernbedienung ein paar Minuten liegen lassen: Ohne Tastendruck endet die Verbindung nach
  etwa 100 s.
- **Haube nach oben fahren,** falls Du die Sicherung doch brauchst. Beim Stromlosmachen kann sie
  sonst ihre Lift-Referenz verlieren (siehe [Lift](#lift)).

**Schritte:**

1. Kopplungsmodus am ESP32 starten, auf einem dieser Wege:
   - Weboberfläche: **Haube koppeln (2 min)**
   - Home Assistant: Button **Kopplungsmodus**
   - **BOOT**-Taste am ESP32 3–10 s halten und loslassen

   Die blaue LED blinkt schnell. WLAN und Weboberfläche sind jetzt **2 Minuten weg**, damit die
   Funkverbindung zur Haube ungestört aufgebaut werden kann.
2. Etwa eine Minute warten, dann die Weboberfläche neu laden.
3. Nur wenn die Haube nicht verbunden ist: Kopplungsmodus noch einmal starten und innerhalb der
   2 Minuten die **Haube über die Sicherung ausschalten**, ein paar Sekunden warten und **wieder
   einschalten**.

**So siehst Du, dass es geklappt hat:**
- Weboberfläche: Status **Haube (BLE): verbunden**, die Tasten zeigen den Zustand der Haube.
- Home Assistant: **BLE Verbindung** = Verbunden.
- Die blaue LED am ESP32 ist aus.
- Ein Druck auf **Licht unten** schaltet das Kochfeldlicht.

**Wenn es nicht klappt:**
- Einfach wiederholen. Manchmal klappt es erst im zweiten oder dritten Anlauf.
- Den ESP32 näher an die Haube legen. Die Haube ist bei der Funkstrecke empfindlich, ein ESP32 mit
  externer Antenne hilft deutlich.
- Fährt der Lift danach nur noch ~1 cm: Lift-Referenz verloren, siehe [Lift](#lift).
- Im Log (Weboberfläche, Bereich Experte) nach `insufficient authentication` oder
  `pairing rejected` suchen. Dann versuchsweise `HID_REQUIRE_ENCRYPTION false` in `config.h` setzen.
- **Kopplung löschen** in der Weboberfläche entfernt die gespeicherte Kopplung, danach von vorn
  beginnen.

### Teil 2: Original-Fernbedienung mit dem ESP32 koppeln

Hier übernimmt der ESP32 gegenüber der Fernbedienung die Rolle der Haube. Die Sicherung braucht man
dafür nicht, die Haube bleibt verbunden und das WLAN bleibt an.

**Vorher:**
- Teil 1 ist erledigt, die Haube ist mit dem ESP32 verbunden.
- **Fernbedienung nah an den ESP32 halten**, beim ersten Mal am besten in weniger als einem Meter
  Abstand. Bei schwachem Signal bleibt die Kopplung hängen.

**Schritte:**

1. Weboberfläche: **FB koppeln (2 min)** (oder in Home Assistant **Fernbedienung koppeln**).
   Der ESP32 sucht jetzt 2 Minuten nach der Fernbedienung.
2. An der Fernbedienung **"1" und "P" gleichzeitig länger als 3 s halten.** Sie geht damit in ihren
   Kopplungsmodus.
3. Nach wenigen Sekunden ist sie gekoppelt.

**So siehst Du, dass es geklappt hat:**
- Weboberfläche, Karte **Original-Fernbedienung:** Link **verbunden**, dazu Adresse und Akkustand.
- Die Tastenbeleuchtung der Fernbedienung zeigt den Zustand der Haube (z. B. leuchtet die aktive
  Lüfterstufe).
- Ein Tastendruck an der Fernbedienung wirkt an der Haube, in Home Assistant erscheint das Ereignis
  **Fernbedienung Taste**.

**Gut zu wissen:**
- Im Leerlauf trennt die Fernbedienung nach einiger Zeit von selbst, um Akku zu sparen. Der Status
  zeigt dann "wartet" bzw. "getrennt". Das ist normal.
- Der erste Druck nach einer Pause braucht etwa eine Sekunde, weil sich die Fernbedienung erst
  wieder verbindet. Er geht nicht verloren.
- Der Akkustand wird bei jedem Verbindungsaufbau gelesen.
- Der ESP32 merkt sich eine Fernbedienung. Eine neue Kopplung ersetzt die alte.

**Wenn es nicht klappt:**
- Näher an den ESP32 gehen und wiederholen.
- Prüfen, dass der **FB-Link** eingeschaltet ist (Button in der Karte Original-Fernbedienung).
- **FB-Kopplung löschen**, dann neu koppeln.

### Zurück ohne ESP32

Soll die Fernbedienung die Haube wieder direkt steuern: ESP32 vom Strom nehmen (oder vorher
**FB-Kopplung löschen**), dann an der Fernbedienung "1" + "P" > 3 s halten.
Koppelt sich die Haube nicht von selbst, innerhalb von 2 Minuten die Haube über die Sicherung aus-
und wieder einschalten. Danach ist der ESP32 abgemeldet.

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

<img src="../docs/screenshots/home-assistant.png" alt="Geräteseite der Haube in Home Assistant" width="700">

| Entität | Typ | Taste / Funktion |
|---|---|---|
| Lüfter | Select (Aus, Stufe 1–3, Power) | 0x3A–0x3D; "Aus" drückt Power (nur bei bekanntem Status) |
| Oberlicht | Licht | Licht oben 0x4B (Umschalter) |
| Unterlicht | Licht | Licht unten 0x4E (Umschalter) |
| Nachlauf | Schalter | an: 0x41, aus: Power 0x66 (0x41 beendet den Nachlauf nicht) |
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
