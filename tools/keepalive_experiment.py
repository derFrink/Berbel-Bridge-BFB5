"""Vergleicht Keep-Alive-Methoden des ESP32 gegen den 100-s-Leerlaufabbruch der Haube.

Modi: 1 = leerer Tastenbericht als Notification, 2 = Anfrage nach den bereits
gueltigen Verbindungsparametern (die Haube muss darauf antworten). Je Modus
wird MINUTEN lang nichts bedient und gezaehlt, wie oft die Verbindung abbricht.
Ohne Keep-Alive bricht sie ca. alle 100 s ab. (Modus Indication wurde getestet
und verworfen: die Haube bestaetigt nicht, der ESP32 trennt nach 30 s.)

Aufruf: python keepalive_experiment.py [url] [minuten_je_modus] [modi, z. B. 2,1]
"""
import json, sys, time, urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://berbel-751a.local"
MINUTES = float(sys.argv[2]) if len(sys.argv) > 2 else 10
MODES = [int(x) for x in sys.argv[3].split(",")] if len(sys.argv) > 3 else [2, 1]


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


def wait_state(limit=200):
    t0 = time.time()
    while time.time() - t0 < limit:
        s = state()
        if s and s["ble"]:
            return s
        time.sleep(2)
    raise SystemExit("Haube nicht verbunden")


summary = []
try:
    for mode in MODES:
        s = wait_state()
        post(f"/api/keepalive?mode={mode}")
        s0 = state() or s
        print(f"\n=== Keep-Alive-Modus {mode}  ({MINUTES:g} min) ===  Start: Abbrueche={s0['drops']}", flush=True)
        t_end = time.time() + MINUTES * 60
        last = None
        while time.time() < t_end:
            time.sleep(10)
            s = state()
            if not s:
                continue
            if s["drops"] != (last if last is not None else s0["drops"]):
                print(f"   Abbruch #{s['drops']}: {s.get('drop_code')} {s.get('drop_text')}, Verbindung hielt "
                      f"{s.get('drop_link')} s, {s.get('drop_silence')} s nach letzter LED-Meldung", flush=True)
            last = s["drops"]
        s1 = state() or s0
        d = s1["drops"] - s0["drops"]
        print(f"   Ergebnis: {d} Abbrueche in {MINUTES:g} min, Keep-Alives {s1['keepalive'] - s0['keepalive']}",
              flush=True)
        summary.append((mode, d, s1["keepalive"] - s0["keepalive"]))
finally:
    post("/api/keepalive?mode=1")
    print("\nKeep-Alive-Modus 1 (Notification) wieder gesetzt.", flush=True)

print("\n===== Ergebnis =====")
for mode, d, n in summary:
    print(f"Modus {mode}: {d} Abbrueche in {MINUTES:g} min   ({n} Keep-Alives)")
