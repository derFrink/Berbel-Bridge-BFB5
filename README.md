# Berbel Fernbedienung 751A – ESP32-Brücke für Home Assistant

Ein ESP32 gibt sich gegenüber einer Berbel-Dunstabzugshaube als Fernbedienung "Model 751A" aus
und macht die Haube über MQTT in Home Assistant steuerbar (Lüfter, Licht, Lift, Nachlauf).
Die Original-Fernbedienung kann zusätzlich am ESP32 gekoppelt werden und bedient die Haube
weiter. Ihre Tasten erscheinen außerdem als Ereignisse in Home Assistant.

Einrichtung komplett über die Weboberfläche: Setup-Hotspot für das WLAN, MQTT-Broker,
Haube und Fernbedienung koppeln, Firmware-Update.

- [`firmware/`](firmware/) – ESP32-Firmware (PlatformIO), Anleitung in [`firmware/README.md`](firmware/README.md)
- [`PROTOKOLL_751A.md`](PROTOKOLL_751A.md) – gemessenes BLE-Protokoll der 751A
- [`tools/`](tools/) – Python-Skripte, mit denen das Protokoll untersucht wurde

Getestet mit einer Skyline Edge BDL-115-SKE-2-W (2018).

Basiert auf [tfohlmeister/berbel-remote](https://github.com/tfohlmeister/berbel-remote), MIT-Lizenz.
