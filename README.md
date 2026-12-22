# Berbel-Bridge-BFB5

Eine ESP32-Firmware, die eine Berbel-Dunstabzugshaube mit der Bluetooth-Fernbedienung
**BFB 5** (Typenschild "Model 751A") an **Home Assistant** anbindet.

Die Haube hat kein WLAN und keine offene Schnittstelle. Sie kennt nur ihre Fernbedienung, eine
Bluetooth-Low-Energy-Tastatur. Der ESP32 gibt sich der Haube gegenüber als genau diese Fernbedienung
aus, drückt ihre Tasten im Auftrag von Home Assistant und liest an der Tastenbeleuchtung ab, in welchem
Zustand die Haube ist. Die Original-Fernbedienung funktioniert dabei weiter: Sie wird am ESP32
gekoppelt, und der leitet ihre Tasten an die Haube weiter.

```
 Home Assistant  ◄── MQTT ──►  ESP32  ◄── Bluetooth LE ──►  Haube
                                 ▲
                                 └──── Bluetooth LE ────  Original-Fernbedienung
```

<p align="center">
  <img src="docs/screenshots/web-uebersicht.png" alt="Weboberfläche des ESP32: Status, Tasten, Koppeln" width="620">
  &nbsp;
  <img src="docs/screenshots/handy-dunkel.jpg" alt="Weboberfläche auf dem Handy im dunklen Modus" width="200">
</p>

## Was es kann

- **Haube in Home Assistant:** Lüfter (Aus, Stufe 1–3, Power), Ober- und Unterlicht, Nachlauf als
  Schalter, Lift hoch/runter, Umluft, Synchronisation und Multifunktion als Buttons.
- **Echter Zustand statt Annahme:** Lüfterstufe, Licht, Nachlauf und Lift-Position kommen von der Haube
  selbst. Befehle setzen einen Sollzustand: Die Firmware drückt nur, wenn nötig, und prüft das Ergebnis.
- **Original-Fernbedienung bleibt nutzbar:** Tasten gehen über den ESP32 an die Haube, ihre
  Tastenbeleuchtung zeigt den Zustand. Jeder Druck erscheint zusätzlich als Ereignis in Home Assistant
  (z. B. für Automationen), dazu ihr Akkustand.
- **Stabile Verbindung:** Keep-Alive gegen die Leerlauf-Trennung der Haube, schnelle Wiederverbindung
  wie beim Original, Befehle werden bei einer kurzen Trennung vorgemerkt. Im Dauertest liefen 131
  Stunden ohne einen Abbruch.
- **Einrichtung im Browser:** WLAN über einen Setup-Hotspot, MQTT-Broker, Koppeln von Haube und
  Fernbedienung, Firmware-Update und Werksreset in der Weboberfläche des ESP32.
- **Home Assistant findet alles selbst** (MQTT-Discovery). Ohne MQTT lässt sich die Haube auch direkt
  über die Weboberfläche bedienen.

So erscheint die Haube in Home Assistant:

<p align="center">
  <img src="docs/screenshots/home-assistant.png" alt="Geräteseite der Haube in Home Assistant: Steuerung, Ereignisse, Konfiguration, Diagnose" width="760">
</p>

## Was man braucht

- Eine Berbel-Haube mit der Fernbedienung **BFB 5** (auf dem Typenschild "Model 751A"). Getestet mit der **Skyline Edge
  BDL-115-SKE-2-W (Baujahr 2018)**. Andere Hauben mit derselben Fernbedienung funktionieren
  vermutlich, sind aber nicht geprüft.
- Einen **ESP32** (ESP32-WROOM-32). Empfohlen ist die Variante **WROOM-32U mit externer Antenne**:
  Die Haube ist bei der Funkstrecke empfindlich, die Antenne brachte rund 10 dB.
- Home Assistant mit einem MQTT-Broker (z. B. das Mosquitto-Add-on).
- Nur als Notlösung: Zugang zur Sicherung der Haube, falls sie sich nicht von selbst koppelt.

## Schnellstart

1. Firmware einmal per USB flashen: die fertige Datei aus den [Releases](https://github.com/derFrink/Berbel-Bridge-BFB5/releases/latest) mit dem Browser
   (ohne Installation) oder selbst bauen mit PlatformIO, siehe
   [Flashen](firmware/README.md#fertige-firmware-ohne-platformio-flashen).
2. Mit dem WLAN **Berbel-Setup** verbinden und das Heim-WLAN eintragen.
3. In der Weboberfläche den MQTT-Broker eintragen.
4. **Haube koppeln:** Haube nach oben fahren, "Haube koppeln" drücken und warten. Die bisherige
   Fernbedienung darf dabei nicht verbunden sein. Die Sicherung braucht man nur, wenn das nicht klappt.
5. Optional die Original-Fernbedienung koppeln: "FB koppeln" drücken, an der Fernbedienung
   "1" + "P" > 3 s halten.

Schritt für Schritt, mit Erfolgskontrolle und Hilfe bei Problemen:
[Koppeln von Haube und Fernbedienung](firmware/README.md#koppeln).

Die ausführliche Anleitung mit allen Entitäten und MQTT-Topics steht in
[`firmware/README.md`](firmware/README.md).

| Einrichtung über den Hotspot | Einstellungen | Bereich "Experte" |
|:---:|:---:|:---:|
| <img src="docs/screenshots/handy-einrichtung.jpg" alt="Setup-Hotspot auf dem Handy" width="200"> | <img src="docs/screenshots/web-einstellungen.png" alt="Einstellungen: WLAN, MQTT, Update, Werksreset" width="300"> | <img src="docs/screenshots/web-experte.png" alt="Diagnose, Advertising-Modus, Abbruchprotokoll, Log" width="300"> |

Die Screenshots zeigen Beispieldaten.

## Dokumentation

| Datei | Inhalt |
|---|---|
| [`firmware/README.md`](firmware/README.md) | Einrichtung, Bauen, Koppeln, Weboberfläche, Entitäten, MQTT-Topics |
| [`PROTOKOLL_751A.md`](PROTOKOLL_751A.md) | Das Bluetooth-Protokoll der 751A: GATT-Tabelle, Report Map, Tastencodes, LED-Report |
| [`ENTWICKLUNG.md`](ENTWICKLUNG.md) | Wie das Projekt entstanden ist: Vorgehen, Probleme und ihre Lösungen |

## Herkunft und Lizenz

Die Firmware basiert auf [tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote),
das die neueren Berbel-Fernbedienungen nachbildet. Für die 751A wurden Advertising, GATT-Tabelle,
Statusauswertung und Verbindungsverhalten angepasst, die Brücke zur Original-Fernbedienung und die
Einrichtung per Weboberfläche sind neu.

MIT-Lizenz, siehe [`LICENSE`](LICENSE). Die Lizenzen der Bibliotheken in den fertigen
Firmware-Dateien stehen in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

Dies ist ein privates Projekt ohne Verbindung zur Berbel Ablufttechnik GmbH. Nutzung auf eigene
Gefahr.
