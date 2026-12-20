# Lizenzen der enthaltenen Software

Der Quellcode dieses Projekts steht unter der MIT-Lizenz (siehe [`LICENSE`](LICENSE)). Die fertigen
Firmware-Dateien (`.bin`) in den Releases enthalten zusätzlich die folgenden Bibliotheken. Für sie
gelten ihre eigenen Lizenzen.

| Software | Version | Lizenz | Quelle |
|---|---|---|---|
| NimBLE-Arduino (h2zero), enthält Apache NimBLE | 1.4.3 | Apache-2.0 | https://github.com/h2zero/NimBLE-Arduino |
| PubSubClient (Nicholas O'Leary) | 2.8 | MIT | https://github.com/knolleary/pubsubclient |
| Arduino-Core für ESP32 (Espressif) | 2.0.17 (PlatformIO espressif32 6.x) | LGPL-2.1 | https://github.com/espressif/arduino-esp32 |
| ESP-IDF und vorkompilierte Espressif-Bibliotheken | 4.4.x | Apache-2.0 und weitere, siehe Quelle | https://github.com/espressif/esp-idf |

## Hinweise

- **Apache-2.0 (NimBLE-Arduino, ESP-IDF):** Lizenztext: https://www.apache.org/licenses/LICENSE-2.0.
  Die Bibliotheken werden unverändert verwendet.
- **MIT (PubSubClient):** Copyright (c) 2008-2020 Nicholas O'Leary. Lizenztext:
  https://github.com/knolleary/pubsubclient/blob/master/LICENSE.txt
- **LGPL-2.1 (Arduino-Core für ESP32):** Lizenztext:
  https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html. Der Arduino-Core wird unverändert
  verwendet, sein Quellcode ist unter der oben genannten Adresse verfügbar. Der vollständige
  Quellcode dieser Firmware liegt in diesem Repository. Mit ihm und PlatformIO lässt sich die
  Firmware gegen eine geänderte Fassung des Arduino-Cores neu bauen (siehe
  [`firmware/README.md`](firmware/README.md)).

Grundlage dieser Firmware ist [tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote)
(MIT, Copyright (c) 2026 Thorben Fohlmeister), siehe [`LICENSE`](LICENSE).
