#!/usr/bin/env python3
"""berbel_probe.py - BLE-Diagnosewerkzeug fuer (aeltere) Berbel-Dunstabzugshauben.

Ziel: herausfinden, wie die Haube per Bluetooth LE spricht, damit die
berbel-ha-Integration dafuer erweitert werden kann.

Unterbefehle:
  scan   Alle BLE-Geraete in Reichweite auflisten (Name, RSSI, Hersteller-
         daten, Service-UUIDs). Kandidaten fuer die Haube werden markiert.
  watch  Advertisements eines Geraets live mitschneiden und Byte-Aenderungen
         hervorheben. Dabei Tasten an der Fernbedienung druecken; mit Enter
         + Text koennen Notizen ("licht an") ins Log geschrieben werden.
  dump   Verbinden und alle GATT-Services/Characteristics/Descriptoren
         auflisten, lesbare Werte auslesen, optional Notifications mithoeren.
  write  Einen Wert (hex oder Text) auf eine Characteristic schreiben und
         danach Notifications mithoeren.

Alles wird zusaetzlich als JSON-Lines in eine Logdatei geschrieben
(--log, Standard: berbel_<befehl>_<zeit>.jsonl), die man zur Analyse
weitergeben kann.

Voraussetzung: Python >= 3.9 und `pip install bleak`.
Laeuft unter Linux (Raspberry Pi / BlueZ), Windows und macOS.
"""
from __future__ import annotations

import argparse
import asyncio
import datetime
import json
import re
import sys
import threading
from typing import Any, Optional

try:
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError
except ImportError:
    sys.exit("bleak fehlt - bitte zuerst `pip install bleak` ausfuehren.")

# Bekannte UUIDs aus berbel-ha (modern + legacy), zur Markierung in der Ausgabe
KNOWN_UUIDS = {
    "f006f005-5745-4053-8043-62657262656c": "Skyline Edge: STATE",
    "f006f006-5745-4053-8043-62657262656c": "Skyline Edge: BRIGHTNESS/CMD",
    "f006f007-5745-4053-8043-62657262656c": "Skyline Edge: COLOR",
    "52017769-797c-4cdd-9ff7-628b4eae5c9f": "Legacy: SERVICE",
    "eb0ebe81-7dd6-489c-b0fc-2ede8e9c37fe": "Legacy: SERVICE (2018)",
    "58f49d41-c83e-4e5d-afe6-f3257c56effa": "Legacy: RX",
    "00a12d11-2172-4aae-869e-777e169ea742": "Legacy: RX (2018)",
    "204c70ff-3227-4c46-a862-59d9f201b272": "Legacy: TX",
    "51a6bb05-25ce-40a4-b184-c91afbb4327e": "Legacy: KONFIG",
    # Fernbedienungs-Protokoll (tfohlmeister/berbel-remote): Fernbedienung = Peripheral
    "f000f000-5745-4053-8043-62657262656c": "Berbel-FERNBEDIENUNG (Advertising)",
    "f004f000-5745-4053-8043-62657262656c": "Fernbedienung: SERVICE",
    "f004f001-5745-4053-8043-62657262656c": "Fernbedienung: STATUS (Haube->FB)",
    "f004f002-5745-4053-8043-62657262656c": "Fernbedienung: TASTEN (FB->Haube)",
}
# Hersteller-ID, an der die berbel+-App Hauben erkennt (Bytes "0c 90")
BERBEL_COMPANY_ID = 0x900C
# OUIs bekannter Berbel-Fernbedienungen (Texas Instruments)
REMOTE_OUIS = ("88:01:F9", "30:AF:7E", "FC:DE:C5", "0C:0A:DF")
NAME_HINTS = ("HOOD", "BERBEL", "SKE", "BBT", "751", "WESCO", "BBR")

MAC_RE = re.compile(r"^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$")
UUID_RE = re.compile(r"^[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}$")


# ---------------------------------------------------------------- helpers

def now() -> str:
    return datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]


def hexs(data: bytes) -> str:
    return data.hex(" ")


def ascii_view(data: bytes) -> str:
    return "".join(chr(b) if 32 <= b < 127 else "." for b in data)


def show(data: bytes) -> str:
    return f"{hexs(data)}  |{ascii_view(data)}|" if data else "(leer)"


def diff_marker(old: Optional[bytes], new: bytes) -> str:
    """Zeile mit ^^ unter jedem Byte, das sich gegenueber `old` geaendert hat."""
    if old is None:
        return ""
    marks = []
    for i, b in enumerate(new):
        changed = i >= len(old) or old[i] != b
        marks.append("^^" if changed else "  ")
    line = " ".join(marks).rstrip()
    return line if line.strip() else ""


def uuid_label(uuid: str) -> str:
    label = KNOWN_UUIDS.get(uuid.lower())
    return f"  <-- {label}" if label else ""


class JsonLog:
    def __init__(self, path: str):
        self.path = path
        self.fh = open(path, "a", encoding="utf-8")
        print(f"# Log: {path}")

    def write(self, kind: str, **fields: Any) -> None:
        rec = {"t": datetime.datetime.now().isoformat(timespec="milliseconds"), "kind": kind}
        rec.update(fields)
        self.fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
        self.fh.flush()

    def close(self) -> None:
        self.fh.close()


def adv_record(device, adv) -> dict:
    return {
        "address": device.address,
        "name": adv.local_name or device.name,
        "rssi": adv.rssi,
        "tx_power": adv.tx_power,
        "manufacturer_data": {str(k): v.hex() for k, v in adv.manufacturer_data.items()},
        "service_data": {k: v.hex() for k, v in adv.service_data.items()},
        "service_uuids": list(adv.service_uuids),
    }


def is_candidate(device, adv) -> bool:
    name = (adv.local_name or device.name or "").upper()
    if any(h in name for h in NAME_HINTS):
        return True
    if BERBEL_COMPANY_ID in adv.manufacturer_data:
        return True
    if device.address.upper().startswith(REMOTE_OUIS):
        return True
    uuids = list(adv.service_uuids) + list(adv.service_data.keys())
    return any(u.lower() in KNOWN_UUIDS for u in uuids)


def matches(device, adv, target: str) -> bool:
    t = target.lower()
    if device.address.lower() == t:
        return True
    name = (adv.local_name or device.name or "").lower()
    return bool(name) and t in name


def start_note_reader(log: JsonLog) -> None:
    """Liest Zeilen von stdin und schreibt sie als Notiz ins Log (Hintergrund-Thread)."""
    def run():
        for line in sys.stdin:
            note = line.strip()
            if note:
                print(f"{now()}  ===== NOTIZ: {note} =====")
                log.write("note", text=note)
    threading.Thread(target=run, daemon=True).start()


async def resolve_device(target: str, timeout: float):
    if MAC_RE.match(target) or UUID_RE.match(target):
        dev = await BleakScanner.find_device_by_address(target, timeout=timeout)
    else:
        dev = await BleakScanner.find_device_by_filter(
            lambda d, a: matches(d, a, target), timeout=timeout
        )
    if dev is None:
        sys.exit(f"Geraet '{target}' nicht gefunden (Timeout {timeout}s). "
                 "Ist es in Reichweite und nicht gerade mit einem anderen Geraet verbunden?")
    print(f"# Gefunden: {dev.address}  {dev.name!r}")
    return dev


# ---------------------------------------------------------------- scan

async def cmd_scan(args, log: JsonLog) -> None:
    seen: dict[str, tuple] = {}
    counts: dict[str, int] = {}

    def cb(device, adv):
        if adv.rssi is not None and adv.rssi < args.min_rssi:
            return
        first = device.address not in seen
        seen[device.address] = (device, adv)
        counts[device.address] = counts.get(device.address, 0) + 1
        log.write("adv", **adv_record(device, adv))
        if args.live and first:
            star = "*" if is_candidate(device, adv) else " "
            print(f"{now()} {star}NEU {device.address}  RSSI {adv.rssi:>4}  {adv.local_name or device.name or ''!r}")
            for cid, data in adv.manufacturer_data.items():
                print(f"      mfr 0x{cid:04x}: {show(data)}")
            for uuid, data in adv.service_data.items():
                print(f"      svc-data {uuid}: {show(data)}{uuid_label(uuid)}")
            for uuid in adv.service_uuids:
                print(f"      uuid {uuid}{uuid_label(uuid)}")

    print(f"# Scanne {args.time}s ...")
    if args.live:
        print("# Live-Modus: neue Geraete erscheinen sofort. Notiz: Text + Enter.")
        start_note_reader(log)
    async with BleakScanner(detection_callback=cb):
        await asyncio.sleep(args.time)

    rows = sorted(seen.values(), key=lambda da: da[1].rssi or -999, reverse=True)
    print(f"# {len(rows)} Geraete gefunden (* = moeglicher Berbel-Kandidat)\n")
    for device, adv in rows:
        name = adv.local_name or device.name or ""
        if args.named and not name:
            continue
        star = "*" if is_candidate(device, adv) else " "
        print(f"{star} {device.address}  RSSI {adv.rssi:>4}  n={counts[device.address]:<3} {name!r}")
        for cid, data in adv.manufacturer_data.items():
            print(f"      mfr 0x{cid:04x}: {show(data)}")
        for uuid, data in adv.service_data.items():
            print(f"      svc-data {uuid}: {show(data)}{uuid_label(uuid)}")
        for uuid in adv.service_uuids:
            print(f"      uuid {uuid}{uuid_label(uuid)}")


# ---------------------------------------------------------------- watch

async def cmd_watch(args, log: JsonLog) -> None:
    last_sig: dict[str, tuple] = {}
    last_mfr: dict[tuple, bytes] = {}

    def cb(device, adv):
        if not matches(device, adv, args.target):
            return
        sig = (
            adv.local_name,
            tuple(sorted((k, v) for k, v in adv.manufacturer_data.items())),
            tuple(sorted(adv.service_data.items())),
            tuple(sorted(adv.service_uuids)),
        )
        if not args.every and last_sig.get(device.address) == sig:
            return
        last_sig[device.address] = sig
        log.write("adv", **adv_record(device, adv))
        print(f"{now()}  {device.address}  RSSI {adv.rssi:>4}  {adv.local_name or device.name!r}")
        for cid, data in adv.manufacturer_data.items():
            key = (device.address, f"m{cid}")
            print(f"    mfr 0x{cid:04x}: {show(data)}")
            mark = diff_marker(last_mfr.get(key), data)
            if mark:
                print(f"               {mark}")
            last_mfr[key] = data
        for uuid, data in adv.service_data.items():
            key = (device.address, f"s{uuid}")
            print(f"    svc {uuid[:8]}: {show(data)}")
            mark = diff_marker(last_mfr.get(key), data)
            if mark:
                print(f"                  {mark}")
            last_mfr[key] = data

    print(f"# Beobachte '{args.target}' fuer {args.time}s. "
          "Jetzt Tasten an der Fernbedienung druecken. Notiz: Text + Enter.")
    start_note_reader(log)
    async with BleakScanner(detection_callback=cb):
        await asyncio.sleep(args.time)


# ---------------------------------------------------------------- dump / write

async def subscribe_all(client: BleakClient, log: JsonLog) -> int:
    n = 0
    last: dict[str, bytes] = {}
    for service in client.services:
        for char in service.characteristics:
            if not ({"notify", "indicate"} & set(char.properties)):
                continue

            def make_cb(c):
                def cb(_sender, data: bytearray):
                    data = bytes(data)
                    print(f"{now()}  NOTIFY {c.uuid} (h{c.handle}): {show(data)}")
                    mark = diff_marker(last.get(c.uuid), data)
                    if mark:
                        print(f"{' ' * 14}NOTIFY-Diff: {mark}")
                    last[c.uuid] = data
                    log.write("notify", char=c.uuid, handle=c.handle, value=data.hex())
                return cb
            try:
                await client.start_notify(char, make_cb(char))
                print(f"# abonniert: {char.uuid} (h{char.handle})")
                n += 1
            except (BleakError, Exception) as e:  # noqa: BLE001 - Diagnose, nicht abbrechen
                print(f"# abonnieren fehlgeschlagen {char.uuid}: {e}")
    return n


def dump_structure(client: BleakClient, log: JsonLog) -> None:
    """Struktur ohne Lesezugriffe sichern - geht auch, wenn die Verbindung gleich abreisst."""
    print("# Struktur (ohne Lesen):")
    for service in client.services:
        print(f"  SERVICE {service.uuid} (h{service.handle}){uuid_label(service.uuid)}")
        log.write("structure_service", uuid=service.uuid, handle=service.handle)
        for char in service.characteristics:
            print(f"    CHAR {char.uuid} (h{char.handle}) [{','.join(char.properties)}]{uuid_label(char.uuid)}")
            log.write("structure_char", service=service.uuid, uuid=char.uuid, handle=char.handle,
                      properties=char.properties)


async def dump_services(client: BleakClient, log: JsonLog) -> None:
    dump_structure(client, log)
    for service in client.services:
        print(f"\nSERVICE {service.uuid}  (h{service.handle}) {service.description}{uuid_label(service.uuid)}")
        log.write("service", uuid=service.uuid, handle=service.handle, description=service.description)
        for char in service.characteristics:
            props = ",".join(char.properties)
            print(f"  CHAR {char.uuid}  (h{char.handle}) [{props}] {char.description}{uuid_label(char.uuid)}")
            value = None
            if "read" in char.properties:
                try:
                    value = bytes(await client.read_gatt_char(char))
                    print(f"       = {show(value)}")
                except (Exception, asyncio.CancelledError) as e:  # noqa: BLE001
                    print(f"       ! Lesen fehlgeschlagen: {e}")
            log.write("char", service=service.uuid, uuid=char.uuid, handle=char.handle,
                      properties=char.properties, value=value.hex() if value is not None else None)
            for desc in char.descriptors:
                dval = None
                try:
                    dval = bytes(await client.read_gatt_descriptor(desc.handle))
                    print(f"       DESC {desc.uuid} (h{desc.handle}) = {show(dval)}")
                except (Exception, asyncio.CancelledError) as e:  # noqa: BLE001
                    print(f"       DESC {desc.uuid} (h{desc.handle}) ! {e}")
                log.write("descriptor", char=char.uuid, char_handle=char.handle, uuid=desc.uuid, handle=desc.handle,
                          value=dval.hex() if dval is not None else None)


def bluez_direct_device(address: str):
    """BLEDevice fuer BlueZ ohne vorherigen Scan (fuer gekoppelte Geraete, die nicht mehr frei advertisen)."""
    from bleak.backends.device import BLEDevice
    path = f"/org/bluez/{BLUEZ_ADAPTER}/dev_{address.upper().replace(':', '_')}"
    print(f"# Direktverbindung ohne Scan ueber {path}")
    return BLEDevice(address.upper(), None, {"path": path, "props": {}})


BLUEZ_ADAPTER = "hci0"


async def connect(args) -> BleakClient:
    if getattr(args, "direct", False):
        if not sys.platform.startswith("linux"):
            sys.exit("--direct geht nur unter Linux (BlueZ).")
        dev = bluez_direct_device(args.target)
    else:
        dev = await resolve_device(args.target, args.scan_timeout)
    client = BleakClient(dev, timeout=args.connect_timeout)
    print("# Verbinde ...")
    await client.connect()
    print(f"# Verbunden (MTU {getattr(client, 'mtu_size', '?')})")
    if args.pair:
        print("# Pairing ...")
        try:
            await client.pair()
            print("# Pairing ok")
        except (Exception, asyncio.CancelledError) as e:  # noqa: BLE001
            print(f"# Pairing fehlgeschlagen: {e}")
    return client


async def cmd_dump(args, log: JsonLog) -> None:
    client = await connect(args)
    try:
        await dump_services(client, log)
        if args.listen > 0:
            print()
            if await subscribe_all(client, log):
                print(f"\n# Hoere {args.listen}s mit. Jetzt Tasten an der Fernbedienung druecken. "
                      "Notiz: Text + Enter.")
                start_note_reader(log)
                await asyncio.sleep(args.listen)
            else:
                print("# Keine Characteristic mit notify/indicate vorhanden.")
    finally:
        await client.disconnect()
        print("# Getrennt")


async def cmd_write(args, log: JsonLog) -> None:
    if args.hex is not None:
        payload = bytes.fromhex(args.hex.replace(" ", ""))
    else:
        payload = args.text.encode("utf-8")
    client = await connect(args)
    try:
        if args.listen > 0:
            await subscribe_all(client, log)
        print(f"{now()}  WRITE {args.char} (response={args.response}): {show(payload)}")
        log.write("write", char=args.char, value=payload.hex(), response=args.response)
        # None = bleak waehlt passend zu den Properties der Characteristic
        await client.write_gatt_char(args.char, payload, response=True if args.response else None)
        print("# geschrieben")
        if args.read_back:
            try:
                v = bytes(await client.read_gatt_char(args.char))
                print(f"# zurueckgelesen: {show(v)}")
            except (Exception, asyncio.CancelledError) as e:  # noqa: BLE001
                print(f"# zuruecklesen fehlgeschlagen: {e}")
        if args.listen > 0:
            await asyncio.sleep(args.listen)
    finally:
        await client.disconnect()
        print("# Getrennt")


# ---------------------------------------------------------------- main

def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--log", help="Pfad der JSONL-Logdatei")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("scan", help="BLE-Geraete auflisten")
    s.add_argument("-t", "--time", type=float, default=15)
    s.add_argument("--named", action="store_true", help="nur Geraete mit Namen zeigen")
    s.add_argument("--live", action="store_true", help="neue Geraete sofort anzeigen (mit Notizen)")
    s.add_argument("--min-rssi", type=int, default=-127, help="schwaechere Geraete ignorieren, z.B. -75")

    w = sub.add_parser("watch", help="Advertisements eines Geraets mitschneiden")
    w.add_argument("target", help="MAC-Adresse oder Teil des Namens")
    w.add_argument("-t", "--time", type=float, default=300)
    w.add_argument("--every", action="store_true", help="auch unveraenderte Advertisements zeigen")

    def conn_opts(sp):
        sp.add_argument("target", help="MAC-Adresse oder Teil des Namens")
        sp.add_argument("--scan-timeout", type=float, default=20)
        sp.add_argument("--connect-timeout", type=float, default=20)
        sp.add_argument("--pair", action="store_true", help="nach dem Verbinden pairen")
        sp.add_argument("--direct", action="store_true",
                        help="nur Linux: ohne Scan direkt verbinden (fuer bereits gekoppelte Geraete)")

    d = sub.add_parser("dump", help="GATT-Struktur auslesen")
    conn_opts(d)
    d.add_argument("-l", "--listen", type=float, default=0, help="Sekunden Notifications mithoeren")

    wr = sub.add_parser("write", help="Wert auf Characteristic schreiben")
    conn_opts(wr)
    wr.add_argument("char", help="UUID der Characteristic")
    g = wr.add_mutually_exclusive_group(required=True)
    g.add_argument("--hex", help="Payload als Hex, z.B. '01 58 00'")
    g.add_argument("--text", help="Payload als Text, z.B. '1234cmd_off'")
    wr.add_argument("--response", action="store_true", help="Write-with-response verwenden")
    wr.add_argument("--read-back", action="store_true", help="danach dieselbe Characteristic lesen")
    wr.add_argument("-l", "--listen", type=float, default=5)

    args = p.parse_args()
    log = JsonLog(args.log or f"berbel_{args.cmd}_{datetime.datetime.now():%Y%m%d_%H%M%S}.jsonl")
    handler = {"scan": cmd_scan, "watch": cmd_watch, "dump": cmd_dump, "write": cmd_write}[args.cmd]
    try:
        asyncio.run(handler(args, log))
    except KeyboardInterrupt:
        print("\n# abgebrochen")
    finally:
        log.close()


if __name__ == "__main__":
    main()
