"""Testlauf fuer die Berbel-Haube ueber die Weboberflaeche des ESP32 (ohne MQTT).

Drueckt der Reihe nach Tasten ueber /api/key, wartet auf die LED-Rueckmeldung der
Haube (/api/state) und meldet PASS/FAIL. Die Haube bewegt sich dabei wirklich
(Licht, Luefter, Lift): vorher Lift-Weg frei machen und an der Haube bleiben.

Aufruf:  python hood_test.py [http://berbel-751a.local]
"""
import json, sys, time, urllib.error, urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://berbel-751a.local"
NAMES = ["Stufe1", "Stufe2", "Stufe3", "P", "Sync", "Umluft", "Multi", "Nachlauf",
         "LichtOben", "LichtUnten", "Hoch", "Runter"]
OFF, ON, BLINK = 1, 2, 3
KEY = dict(power=0x66, s1=0x3A, s2=0x3B, s3=0x3C, p=0x3D, nachlauf=0x41,
           licht_oben=0x4B, licht_unten=0x4E, hoch=0x52, runter=0x51)

results = []
drops = []


def http(path, post=False):
    req = urllib.request.Request(BASE + path, data=b"" if post else None,
                                 method="POST" if post else "GET")
    try:
        with urllib.request.urlopen(req, timeout=6) as r:
            return r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def state():
    for _ in range(5):
        try:
            return json.loads(http("/api/state")[1])
        except Exception:
            time.sleep(1)
    return None


def leds_text(s):
    act = [f"{NAMES[i]}{'*' if v == BLINK else ''}" for i, v in enumerate(s["leds"]) if v in (ON, BLINK)]
    return f"{s['raw']}  [{' '.join(act) or 'alle aus'}]"


def ensure_connected(limit=120):
    t0 = time.time()
    s = state()
    if s and s["ble"]:
        return s
    drops.append(s["uptime"] if s else -1)
    print(f"   !! Haube nicht verbunden - warte bis {limit} s auf Wiederverbindung ...", flush=True)
    while time.time() - t0 < limit:
        time.sleep(1)
        s = state()
        if s and s["ble"]:
            print(f"   .. wieder verbunden nach {time.time() - t0:.0f} s", flush=True)
            time.sleep(4)  # WLAN-Pause und Verbindungsaufbau abwarten
            return state()
    return None


def step(label, key=None, cond=None, expect="", settle=2.0, hold=None, timeout=4.0):
    print(f"\n[{len(results) + 1}] {label}", flush=True)
    s = ensure_connected()
    if not s:
        print("   ABBRUCH: keine Verbindung zur Haube")
        results.append((label, "KEINE VERBINDUNG", ""))
        return False
    for attempt in (1, 2):
        if key is not None:
            code, txt = http(f"/api/key?c={key:02x}" + (f"&hold={hold}" if hold else ""), post=True)
            if code != 200:
                print(f"   Taste nicht gesendet: {txt}")
        if cond is None:
            time.sleep(1.5)  # beobachtete Schritte: erst die LED-Antwort der Haube abwarten
        t0, s = time.time(), None
        while time.time() - t0 < timeout:
            s = state()
            if s and s["ble"] and (cond is None or cond(s["leds"])):
                break
            time.sleep(0.3)
        if s and s["ble"]:
            break
        if attempt == 1:
            print("   !! Verbindung waehrend des Schritts weg - Schritt wird einmal wiederholt")
            ensure_connected()
    ok = bool(s and s["ble"] and (cond is None or cond(s["leds"])))
    verdict = ("PASS" if ok else "FAIL") if cond else "BEOBACHTET"
    print(f"   {verdict}  {leds_text(s) if s else '?'}   (erwartet: {expect or '-'})", flush=True)
    results.append((label, verdict, leds_text(s) if s else "?"))
    time.sleep(settle)
    return True


L = lambda i: (lambda l: l[i])  # noqa: E731


def only_fan(n):
    # genau Stufe n leuchtet (0..3), die anderen Stufen aus
    return lambda l: all((l[i] in (ON, BLINK)) == (i == n) for i in range(4))


s0 = state()
if not s0:
    sys.exit("ESP32 nicht erreichbar: " + BASE)
if s0["mqtt_enabled"]:
    print("Hinweis: MQTT ist noch an. Fuer saubere Tests auf der Seite abschalten "
          "(Verwaltung -> MQTT abschalten), sonst koennen Broker-Echos dazwischenfunken.")
print(f"Start: BLE={'verbunden' if s0['ble'] else 'getrennt'}  LED {s0['raw']}  Neustart: {s0['reset']}")
if any(v in (ON, BLINK) for v in s0["leds"][:8]):
    sys.exit("Abbruch: Haube laeuft noch (Luefter/Funktion aktiv). Erst ausschalten, dann erneut starten.")

# A Licht
step("Licht unten an", KEY["licht_unten"], lambda l: l[9] == ON, "LichtUnten an")
step("Licht unten aus", KEY["licht_unten"], lambda l: l[9] == OFF, "LichtUnten aus")
step("Licht oben an", KEY["licht_oben"], lambda l: l[8] == ON, "LichtOben an")
step("Licht oben aus", KEY["licht_oben"], lambda l: l[8] == OFF, "LichtOben aus")

# B Luefter
step("Stufe 1", KEY["s1"], only_fan(0), "nur Stufe1", settle=3)
step("Stufe 2", KEY["s2"], only_fan(1), "nur Stufe2")
step("Stufe 3", KEY["s3"], only_fan(2), "nur Stufe3")
step("Power-Stufe P", KEY["p"], lambda l: l[3] == BLINK and l[0] == OFF, "P blinkt")
step("Ein/Aus -> Nachlauf", KEY["power"], lambda l: l[7] == BLINK and l[0] == ON,
     "Stufe1 an + Nachlauf blinkt", settle=3)
step("Ein/Aus -> ganz aus", KEY["power"],
     lambda l: all(l[i] == OFF for i in range(8)), "alle Funktions-LEDs aus", settle=3)
step("Stufe 1 (fuer Nachlauf-Taste)", KEY["s1"], only_fan(0), "nur Stufe1")
step("Nachlauf-Taste 1x (beobachten)", KEY["nachlauf"], None, settle=3)
step("Nachlauf-Taste 2x (beobachten)", KEY["nachlauf"], None, settle=3)
step("Ein/Aus (aus laufender Stufe)", KEY["power"], None, settle=3)
step("Ein/Aus (falls noch Nachlauf: ganz aus)", KEY["power"],
     lambda l: all(l[i] == OFF for i in range(8)), "alle Funktions-LEDs aus", settle=3)

# C Lift (Fahrzeit ca. 10-15 s)
step("Lift hoch", KEY["hoch"], lambda l: l[10] == ON, "Hoch an (faehrt)", settle=1)
step("Lift: oben angekommen (16 s warten)", None, lambda l: l[10] == ON and l[11] == OFF,
     "Hoch bleibt an = oben", settle=0, timeout=16)
step("Lift runter", KEY["runter"], lambda l: l[11] == ON and l[10] == OFF, "Runter an (faehrt)",
     settle=1)
step("Lift: unten angekommen (16 s warten)", None, lambda l: l[11] == ON and l[10] == OFF,
     "Runter bleibt an = unten", settle=0, timeout=16)
step("Lift hoch starten", KEY["hoch"], lambda l: l[10] == ON, "Hoch an", settle=3)
step("Lift hoch nochmal = STOPP", KEY["hoch"], lambda l: l[10] == OFF, "Hoch aus (gestoppt)", settle=2)
step("Lift hoch zu Ende fahren", KEY["hoch"], lambda l: l[10] == ON, "Hoch an", settle=16)

# D Ein/Aus bei ausgeschalteter Haube
step("Ein/Aus bei ausgeschalteter Haube (beobachten)", KEY["power"], None, settle=16)

print("\n==================== Zusammenfassung ====================")
for i, (lab, v, txt) in enumerate(results, 1):
    print(f"{i:2d}. {v:<16} {lab}")
fails = [r for r in results if r[1] in ("FAIL", "KEINE VERBINDUNG")]
print(f"\n{len(results)} Schritte, {len(fails)} Fehler, {len(drops)} Verbindungsabbruch/-abbrueche waehrend des Laufs")
if drops:
    print("Abbrueche bei ESP32-Laufzeit (s):", drops)
s = state()
if s:
    print(f"Ende: LED {s['raw']}  Neustart: {s['reset']}  Laufzeit {s['uptime']} s")
