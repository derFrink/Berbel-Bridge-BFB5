# Berbel-Haube mit dem Laptop untersuchen

Ziel: herausfinden, wie deine Haube (2017, Fernbedienung Modell 751A) per Bluetooth spricht.
Du sammelst dabei Logdateien, die du mir anschließend gibst.

## 0. Vorbereitung (einmalig, ist schon erledigt)

Im Projektordner gibt es eine Python-Umgebung `.venv`, in der `bleak` installiert ist.
Falls sie mal fehlt, in PowerShell im Projektordner:

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install bleak
```

## 1. Vorbereitung vor jedem Test

1. Laptop in die Küche, möglichst **unter oder neben die Haube** (max. ca. 2–3 m).
2. Bluetooth am Laptop einschalten (Einstellungen → Bluetooth & Geräte).
3. Die Haube **nicht** in Windows unter "Gerät hinzufügen" koppeln. Das Skript macht das selbst.
4. PowerShell öffnen und in den Projektordner wechseln:

```powershell
cd "<Projektordner>"
```

Jeder Befehl schreibt eine Datei `berbel_<befehl>_<datum>.jsonl` in diesen Ordner. Die brauche ich später.

## 2. Schritt 1: Scan – ist die Haube überhaupt sichtbar?

Haube einschalten (z. B. Licht an), dann:

```powershell
.\.venv\Scripts\python.exe tools\berbel_probe.py scan -t 20
```

Danach Haube komplett ausschalten und den Scan wiederholen.

**Worauf achten:**
- Geräte mit `*` vorne sind Kandidaten (Name enthält z. B. HOOD, BERBEL, SKE oder bekannte Berbel-UUIDs).
- Die Haube hat meist den **stärksten Empfang** (RSSI nahe 0, z. B. -45). Halte den Laptop direkt unter die Haube und vergleiche.
- Notiere die **Adresse** (z. B. `AA:BB:CC:DD:EE:FF`) – die brauchst du in den nächsten Schritten.

**Keine Haube zu sehen?**
- Batterien aus der Fernbedienung nehmen, 30 s warten und nochmal scannen. Manche Hauben sind unsichtbar, solange die Fernbedienung verbunden ist.
- Haube kurz stromlos machen (Sicherung) und direkt danach scannen.
- Ohne `--named` werden auch namenlose Geräte gezeigt. Schau nach einem mit starkem Signal, das beim Ein-/Ausschalten der Haube auftaucht oder verschwindet.

### Schritt 1b: Live-Scan – taucht beim Tastendruck etwas auf?

Laptop direkt unter die Haube, dann:

```powershell
.\.venv\Scripts\python.exe tools\berbel_probe.py scan -t 120 --live --min-rssi -75
```

Neue Geräte erscheinen sofort mit Uhrzeit. Vor jedem Tastendruck wieder eine Notiz tippen + Enter.
Variante: Haube über die Sicherung stromlos machen, Befehl starten, Sicherung wieder einschalten.

**Wichtig:** `AA:BB:CC:DD:EE:FF` in den folgenden Befehlen ist nur ein Platzhalter. Dort muss die echte Adresse aus dem Scan hin.

## 3. Schritt 2: Watch – Signale beim Bedienen mitschneiden

```powershell
.\.venv\Scripts\python.exe tools\berbel_probe.py watch AA:BB:CC:DD:EE:FF -t 300
```

(Adresse aus Schritt 1 einsetzen.)

Jetzt mit der **Fernbedienung** nacheinander bedienen. **Vor jedem Tastendruck** im Fenster eine Notiz tippen und Enter drücken, z. B.:

```
licht an
licht aus
stufe 1
stufe 2
stufe 3
aus
nachlauf
```

Zwischen den Tasten jeweils ca. 5 Sekunden warten. Geänderte Bytes werden mit `^^` markiert.
Mit `Strg+C` vorzeitig beenden.

Wenn sich gar nichts ändert, ist das auch ein Ergebnis – dann sendet die Haube ihren Zustand nicht im Advertisement.

## 4. Schritt 3: Dump – in die Haube hineinschauen

Fernbedienung möglichst **ohne Batterien** (damit die Verbindung frei ist), dann:

```powershell
.\.venv\Scripts\python.exe tools\berbel_probe.py dump AA:BB:CC:DD:EE:FF -l 120
```

Das Skript verbindet sich, listet alle Services/Characteristics, liest die Werte aus und hört danach 120 s auf Meldungen.
Während dieser Zeit die Haube **direkt an den Tasten der Haube** bedienen (oder Batterien wieder einsetzen und die Fernbedienung nutzen) und wieder Notizen tippen.

**Falls die Verbindung scheitert:**
- Nochmal mit `--pair` versuchen. Fragt Windows nach einer PIN, probiere `1234` oder `0000`:
  ```powershell
  .\.venv\Scripts\python.exe tools\berbel_probe.py dump AA:BB:CC:DD:EE:FF -l 120 --pair
  ```
- Längere Wartezeiten: `--scan-timeout 40 --connect-timeout 40`
- Bluetooth am Laptop einmal aus- und wieder einschalten.

## 5. Ergebnisse an mich

Schick mir:
1. Die **Bildschirmausgabe** der Befehle (einfach hier reinkopieren), und/oder
2. Die erzeugten `berbel_*.jsonl`-Dateien liegen im Projektordner – sag einfach Bescheid, dann lese ich sie direkt.

Dazu kurz: Was hat die Haube für Funktionen (Licht dimmbar? Lichtfarbe? Wie viele Lüfterstufen? Intensivstufe? Nachlauf?) und wie heißt das Modell genau (Typenschild hinter dem Fettfilter)?

## Bitte noch nicht

Den Befehl `write` erst benutzen, wenn wir wissen, welche Characteristic und welche Werte stimmen – das sage ich dir dann.
