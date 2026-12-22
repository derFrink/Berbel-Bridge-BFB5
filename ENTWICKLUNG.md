# Wie das Projekt entstanden ist

Dieses Dokument beschreibt, wie wir vorgegangen sind: von einer Haube, über die nichts bekannt war,
bis zur fertigen Brücke. Es ist keine Anleitung. Wer die Firmware nur benutzen will, braucht nur
[`firmware/README.md`](firmware/README.md). Die Messergebnisse selbst stehen in
[`PROTOKOLL_751A.md`](PROTOKOLL_751A.md).

Entwickelt wurde zwischen Oktober und Dezember 2026, zusammen mit dem KI-Assistenten Claude
(Claude Code): Analyse, Firmware und Auswertungen entstanden im Dialog, getestet wurde an der echten
Haube in der Küche.

## Ausgangslage

- Haube: Berbel Skyline Edge BDL-115-SKE-2-W, Baujahr 2018, mit Lift und Power-Stufe.
- Fernbedienung: Berbel BFB 5, auf dem Typenschild "Model 751A", 13 Tasten, Bluetooth Low Energy, Akku fest verbaut.
- Ziel: die Haube aus Home Assistant steuern und ihren Zustand sehen.

Es gab zwei Projekte für Berbel-Hauben, die beide nicht passten:

- **[dirkbloessl/berbel-ha](https://github.com/dirkbloessl/berbel-ha)** spricht ein Protokoll (`f006…`), bei dem die Haube selbst sendet. Unsere Haube
  sendet nie: Sie wartet nur auf ihre Fernbedienung.
- **[tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote)** emuliert die
  neueren Fernbedienungen (BFB 6bT/7bT/8bT) mit einem ESP32. Die nutzen einen Berbel-eigenen
  Service (`f004…`). Ob die 751A den auch hat, war offen.

Der Plan war deshalb: erst die 751A genau vermessen, dann einen ESP32 bauen, der sich wie sie verhält.

## 1. Die Fernbedienung vermessen

**Laptop mit Python.** Ein Scan mit `bleak` unter Windows zeigte die Fernbedienung nur im
Kopplungsmodus ("1" + "P" > 3 s halten, ca. 2 min): Name `Hood BLE`, HID- und Battery-Service,
Texas-Instruments-Adresse. Im Normalbetrieb ist sie mit der Haube verbunden und für andere unsichtbar.
Windows blendet die HID-Dienste einer Tastatur aber aus, der Rest der GATT-Tabelle blieb verborgen.

**Raspberry Pi mit BlueZ.** Auf einem Raspberry Pi 3 ließ sich die Fernbedienung per "Just Works"
koppeln und vollständig auslesen: GATT-Tabelle mit allen Handles, Report Map, PnP-ID. Ergebnis:
Die 751A ist eine **reine BLE-HID-Tastatur**, ohne Berbel-Service. Danach jede Taste einzeln
gedrückt und den Report mitgeschrieben: Die Tasten sind normale Tastatur-Codes (F1-F8, Bild auf/ab,
Pfeiltasten, Power). Ein Mitschnitt mit `btmon` lieferte das Advertising im Kopplungsmodus Byte für
Byte.

Die Handles stimmten mit der GATT-Tabelle aus berbel-remote überein. Damit war klar: Deren
Firmware taugt als Gerüst, ersetzt werden müssen Advertising, Report Map, der `f004`-Service und die
Statusauswertung.

## 2. Der ESP32 als Fernbedienung

Die Firmware baut auf berbel-remote auf (NimBLE, MQTT, Home-Assistant-Discovery) und bildet die 751A
nach: gleiche GATT-Reihenfolge und Handles, Report Map Byte für Byte, Name, Appearance, PnP-ID und
eine Adresse mit TI-Herstellerkennung. Die eigene Chip-Adresse liefert die letzten drei Bytes, die
Adresse der Original-Fernbedienung wird nie benutzt.

**Koppeln.** Die erste Hürde: Die Haube schien eine neue Fernbedienung nur beim Einschalten
anzunehmen. Die
für andere Modelle beschriebene Tastenkombination an der Haube funktionierte nicht. Was funktioniert:
ESP32 in den Kopplungsmodus, dann die Haube über die **Sicherung** aus- und wieder einschalten. Die
Haube speichert nur eine Fernbedienung, ESP32 und Original schlossen sich zunächst gegenseitig aus.
Später zeigte der Wechsel zwischen zwei ESP32, dass es auch ohne Sicherung geht: Sobald die bisherige
Fernbedienung nicht mehr verbunden ist, koppelt sich die Haube von selbst mit einem Gerät im
Kopplungsmodus.

**Lift-Referenz.** Danach fuhr der Lift nur noch ~1 cm, auch mit der Original-Fernbedienung. Die
Haube hatte beim Stromlosmachen ihre Referenz verloren. Abhilfe ist ein grauer Taster unter der
Abdeckung neben dem Filter. Seitdem gilt: vor dem Koppeln die Haube nach oben fahren.

**WLAN und Bluetooth teilen sich eine Antenne.** Mit aktivem WLAN riss jede Verbindung nach 0,6 s
ab: Die Haube erlaubt nur 500 ms Funkstille, und der ESP32 verpasste beim WLAN-Verkehr zu viele
Verbindungsereignisse. Lösung: WLAN beim Verbindungsaufbau kurz pausieren und sofort 6 s Timeout
anfordern, was die Haube akzeptiert.

**Haubenstatus.** Die Haube schreibt bei jeder Änderung einen 3-Byte-Report, der eigentlich die
Tastenbeleuchtung der Fernbedienung steuert. Durch Drücken jeder Taste und Mitschreiben des Reports
ließ sich jede Lampe zuordnen: Lüfterstufe, Licht oben/unten, Nachlauf, Lift-Position. Daraus
liest die Firmware den Zustand der Haube.

## 3. Verbindungsabbrüche

Die Verbindung lief, brach aber alle 1,5-3 min ab (HCI-Fehler 0x22). Der Weg zur Ursache:

1. **Leerlauf der Haube.** Die Haube beendet die Verbindung etwa 100 s nach der letzten Aktivität.
   Ein leerer Tastenreport alle 40 s hält sie wach. Danach hielt der Link Minuten bis Stunden.
2. **Messen stört.** Die restlichen Abbrüche häuften sich, wenn Skripte die Weboberfläche oft
   abfragten. Deshalb speichert der ESP32 jeden Abbruch mit Ursache, Signalstärke und Vorgeschichte
   selbst, und wir haben passiv nach Stunden ausgewertet statt ständig nachzusehen.
3. **Funkstrecke.** Die Auswertung zeigte knappe Pegel (bis -92 dBm). Ein ESP32-WROOM-32U mit
   externer Antenne brachte rund 10 dB mehr. Danach gab es praktisch keine Abbrüche mehr.

Für die verbleibenden Abbrüche merkt sich die Firmware Befehle aus Home Assistant und sendet sie
nach der Wiederverbindung. Lift-Befehle verfallen dabei schnell, damit die Haube nicht unerwartet
fährt.

**Sollzustände statt Tastendrücke.** Viele Tasten sind Umschalter. Damit "Licht an" nicht versehentlich
ausschaltet, vergleicht die Firmware Soll- und Ist-Zustand, drückt nur bei Abweichung und prüft das
Ergebnis am nächsten LED-Report.

## 4. Die Original-Fernbedienung über den ESP32

Weil die Haube nur eine Fernbedienung kennt, war die Original-Fernbedienung zunächst außen vor. Die
Lösung: Der ESP32 übernimmt gegenüber der Fernbedienung die Rolle der Haube. Er ist damit gleichzeitig
Peripheral (zur Haube) und Central (zur Fernbedienung).

Der Weg dorthin in Stufen:

1. **Messen:** Fernbedienung am ESP32 koppeln und nur beobachten. Der erste Versuch hing bei
   schwachem Signal. Nah am ESP32 war sie in 0,5 s gekoppelt, alle Handles bestätigt.
2. **Verhalten im Alltag:** Ein Nachttest zeigte, dass die Fernbedienung im Leerlauf trennt und
   danach nur kurze Rufe sendet. Nach einem Tastendruck ist sie in rund 1 s verbunden und liefert den
   gepufferten Druck nach. Der erste Druck geht also nicht verloren.
3. **Weiterreichen:** Tasten gehen an die Haube, die LED-Reports der Haube zurück an die Fernbedienung.
   Ihre Tasten zeigen so den echten Zustand.
4. **Home Assistant:** Jeder Druck erscheint zusätzlich als Ereignis, dazu Akkustand und Verbindung.

## 5. Das Wiederverbindungs-Rätsel

Nach einem Abbruch brauchte die Haube mit dem ESP32 immer rund 30 s, mit der Original-Fernbedienung
nur etwa 1 s. Verschiedene Advertising-Varianten änderten nichts. Die Lösung kam aus der Beobachtung
der Fernbedienung als Peripheral: Nach einem Tastendruck ruft sie die Haube mit
**High-Duty-Directed-Advertising**, einem sehr dichten, gezielten Ruf. Der ESP32 macht das jetzt
genauso ("Schnellruf"), die Haube ist in 0,05-5 s zurück.

Dabei trat ein Fehler im Bluetooth-Controller des ESP32 auf: Läuft der Schnellruf gleichzeitig mit
der Suche nach der Fernbedienung, hängt die Suche dauerhaft. Die Firmware pausiert die Suche deshalb
während jedes Rufs und überwacht sie zusätzlich.

**Ergebnis im Dauertest:** 131 Stunden ohne Neustart und ohne einen einzigen Verbindungsabbruch zur
Haube, Speicher stabil, Fernbedienung durchgehend nutzbar.

## 6. Für andere nutzbar machen

Zum Schluss wanderte alles, was vorher in `config.h` stand, in die Weboberfläche: Setup-Hotspot für
das WLAN, MQTT-Broker, Koppeln von Haube und Fernbedienung mit Anleitung, Firmware-Update per Datei,
Werksreset. Die Diagnosewerkzeuge aus der Entwicklung blieben erhalten, liegen aber eingeklappt im
Bereich "Experte".

## Was wir dabei gelernt haben

- Unbekannte BLE-Geräte zuerst vollständig vermessen. Windows verbirgt HID-Dienste, ein Linux-Rechner
  mit BlueZ und `btmon` zeigt alles.
- Bei einem ESP32 mit WLAN und Bluetooth ist die gemeinsame Antenne der Engpass. Kurze
  Funkpausen beim Verbindungsaufbau und eine externe Antenne helfen mehr als jede Software-Optimierung.
- Langzeitprobleme passiv messen: Das Gerät protokolliert selbst, ausgewertet wird später. Ständiges
  Nachsehen verändert das Ergebnis.
- Das Original beobachten lohnt sich. Die Lösung für die langsame Wiederverbindung lag im Verhalten
  der Original-Fernbedienung.
