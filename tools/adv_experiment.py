"""Misst die Wiederverbindungszeit der Haube fuer verschiedene Advertising-Modi.

Die Haube trennt die Verbindung ca. 100 s nach der letzten Aktivitaet und
verbindet sich danach neu. Dieses Skript schaltet den Keep-Alive des ESP32 aus,
setzt nacheinander die Advertising-Modi und misst je Modus mehrere Zyklen:
  Zeit bis zum Abbruch (Verbindung getrennt) und Dauer der Luecke bis zur
  Wiederverbindung.
Waehrenddessen nichts an der Haube bedienen.

Modi (siehe firmware/src/main.cpp):
  0 ungerichtet Flags 0x04 | 1 ungerichtet Flags 0x06
  2 gerichtet an die gekoppelte Haube | 3 ungerichtet Flags 0x05

Aufruf: python adv_experiment.py [url] [zyklen_je_modus] [modi, z. B. 0,1,3,2]
"""
import json, sys, time, urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://berbel-751a.local"
CYCLES = int(sys.argv[2]) if len(sys.argv) > 2 else 2
MODES = [int(x) for x in sys.argv[3].split(",")] if len(sys.argv) > 3 else [0, 1, 3, 2]


def post(path):
    req = urllib.request.Request(BASE + path, data=b"", method="POST")
    for _ in range(5):
        try:
            return urllib.request.urlopen(req, timeout=6).read().decode()
        except Exception:
            time.sleep(2)
    raise SystemExit("ESP32 nicht erreichbar")


def state():
    try:
        with urllib.request.urlopen(BASE + "/api/state", timeout=4) as r:
            return json.load(r)
    except Exception:
        return None


def wait_ble(want, limit):
    """Wartet bis BLE == want; liefert (ESP-Laufzeit in s, verstrichene Zeit) oder None."""
    t0 = time.time()
    while time.time() - t0 < limit:
        s = state()
        if s is not None and s["ble"] == want:
            return s["uptime"], time.time() - t0
        time.sleep(1)
    return None


print(f"Start: {BASE}  Zyklen je Modus: {CYCLES}  Modi: {MODES}", flush=True)
s = state()
if not s:
    raise SystemExit("ESP32 nicht erreichbar")
if not wait_ble(True, 180):
    raise SystemExit("Haube nicht verbunden")
post("/api/keepalive?on=0")
print("Keep-Alive aus.", flush=True)

results = {}
try:
    for mode in MODES:
        post(f"/api/advmode?m={mode}")
        print(f"\n=== Modus {mode} ===", flush=True)
        gaps = []
        for c in range(CYCLES):
            if not wait_ble(True, 200):
                print("   Haube kommt nicht zurueck (200 s) - Modus verworfen", flush=True)
                break
            drop = wait_ble(False, 400)
            if not drop:
                print("   kein Abbruch innerhalb von 400 s", flush=True)
                break
            t_drop = drop[0]
            back = wait_ble(True, 200)
            if not back:
                print("   Haube verbindet nicht neu innerhalb von 200 s", flush=True)
                gaps.append(None)
                break
            gap = back[0] - t_drop
            gaps.append(gap)
            print(f"   Zyklus {c + 1}: getrennt bei ESP-Laufzeit {t_drop} s, wieder verbunden nach ~{gap} s", flush=True)
        results[mode] = gaps
finally:
    post("/api/advmode?m=0")
    post("/api/keepalive?on=1")
    print("\nModus 0 und Keep-Alive wieder an.", flush=True)

print("\n===== Ergebnis (Luecke bis zur Wiederverbindung, Sekunden) =====")
for mode, gaps in results.items():
    txt = ", ".join("keine" if g is None else str(g) for g in gaps) or "keine Messung"
    print(f"Modus {mode}: {txt}")
