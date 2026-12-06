#!/usr/bin/env python3
"""Free play, package 0: read from your own EU ROM what free play needs to know.

    python3 eu/tools/freeplay_probe.py <rom.z64|.v64|.n64|.zip> [-o report.txt]

Python standard library only; nothing is built and the ROM is not changed. The
report lists, per island and vehicle, which missions give a takeoff pad, and
which level files hold the textures of the gyrocopter's missile effects. It
holds values read from the ROM: keep it out of the repository.

The ROM layout follows the decompilation (n64decomp / gcsmith Pilotwings64Decomp:
kernel/filesystem.c, kernel/texture.c, app/task.c, app/level.c); the two ROM
offsets are those of eu/config/thermic64.eu.yaml.
"""

import argparse
import hashlib
import struct
import sys
import zipfile
from pathlib import Path

EU_SHA1 = "fa4e0a1941eea83e09ca00197569e2464d70ecb0"
FILETABLE = 0xE02A0
FILESYS = 0xE12D0

ISLANDS = ["Holiday", "Crescent", "Little States", "Ever-Frost"]  # task map index
VEHICLES = ["Drachen", "Raketenrucksack", "Gyrocopter", "Cannonball",
            "Fallschirm", "Jumble Hopper", "Birdman"]
FREEPLAY_VEHICLES = [0, 1, 2, 4, 5, 6]

# Kinds in the file table that are not "user files" (kernel/texture.c).
KERNEL_TAGS = {b"UVSY", b"UVAN", b"UVFT", b"UVBT", b"UVMD", b"UVCT", b"UVTX",
               b"UVEN", b"UVLT", b"UVLV", b"UVSQ", b"UVTR", b"UVTP", b"UVSX"}

# levelLoad() and levelComputeAppend() (app/level.c), pilot Lark.
BASE_LEVELS = {"Basis": [0x1A, 0x0C, 0x0D, 0x2E]}
ISLAND_LEVELS = {0: 1, 1: 3, 2: 5, 3: 10}
VEHICLE_LEVELS = {0: [0x1B, 0x1C], 1: [0x22], 2: [0x28], 3: [0x2F],
                  4: [0x3B], 5: [0x41], 6: [0x1B, 0x35]}
LEVEL_LISTS = ["terra", "light", "environment", "model", "contour", "texture",
               "sequence", "animation", "font", "blit"]
MISSILE_TEXTURES = [0x147]  # smoke trail, app/code_7CF30.c


def be32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def load_rom(path):
    path = Path(path)
    if path.suffix.lower() == ".zip":
        with zipfile.ZipFile(path) as archive:
            names = [n for n in archive.namelist()
                     if n.lower().endswith((".z64", ".v64", ".n64"))]
            if len(names) != 1:
                sys.exit("Die ZIP-Datei muss genau eine ROM enthalten.")
            data = archive.read(names[0])
    else:
        data = path.read_bytes()
    magic = data[:4]
    if magic == b"\x80\x37\x12\x40":
        return bytes(data)
    out = bytearray(data[:len(data) & ~3])
    if magic == b"\x37\x80\x40\x12":  # .v64: 16-bit swapped
        out[0::2], out[1::2] = out[1::2], out[0::2]
    elif magic == b"\x40\x12\x37\x80":  # .n64: 32-bit little endian
        out[0::4], out[1::4], out[2::4], out[3::4] = out[3::4], out[2::4], out[1::4], out[0::4]
    else:
        sys.exit("Das ist keine N64-ROM (unbekannter Anfang der Datei).")
    return bytes(out)


def mio0(data):
    if data[:4] != b"MIO0":
        raise ValueError("MIO0-Kennung fehlt")
    size, comp, raw = struct.unpack_from(">III", data, 4)
    out = bytearray()
    bit = 0
    while len(out) < size:
        if data[16 + bit // 8] & (0x80 >> (bit % 8)):
            out.append(data[raw])
            raw += 1
        else:
            pair = struct.unpack_from(">H", data, comp)[0]
            comp += 2
            start = len(out) - (pair & 0x0FFF) - 1
            if start < 0:
                raise ValueError("MIO0 verweist vor den Anfang")
            for i in range((pair >> 12) + 3):
                out.append(out[start + i])
        bit += 1
    return bytes(out[:size])


def blocks(data, base=0):
    """Yields (tag, payload) of the IFF file that starts at data[base]."""
    end = base + be32(data, base + 4) + 8
    offset = base + 12
    while offset + 8 <= min(end, len(data)):
        tag = data[offset:offset + 4]
        size = be32(data, offset + 4)
        if tag == b"\0\0\0\0":
            return
        payload = data[offset + 8:offset + 8 + size]
        if tag == b"GZIP":
            tag, payload = payload[:4], mio0(payload[8:])
        yield tag, payload
        offset += size + 8


def file_table(rom, table=FILETABLE, filesys=FILESYS):
    """Returns (user file offsets, offset of the level file)."""
    users, level_file = [], None
    offset = filesys
    for tag, payload in blocks(rom, table):
        if tag != b"TABL":
            continue
        for pos in range(0, len(payload) - 7, 8):
            kind, size = payload[pos:pos + 4], be32(payload, pos + 4)
            if kind == b"\0\0\0\0":
                continue
            if kind == b"UVLV":
                level_file = offset
            elif kind not in KERNEL_TAGS:
                users.append(offset)
            offset += size
    return users, level_file


def read_task(rom, offset):
    """The task held by the user file at offset, or None if it is none."""
    try:
        data, base = rom, offset
        if rom[offset + 8:offset + 12] == b"UVRW":
            inner = dict(blocks(rom, offset)).get(b"COMM")
            if inner is None:
                return None
            data, base = inner, 0
        found = dict(blocks(data, base))
    except (struct.error, ValueError, IndexError):
        return None
    if not {b"COMM", b"NAME", b"JPTX"} <= set(found):
        return None
    comm = found[b"COMM"]
    cls, veh, test, island = comm[0], comm[1], comm[2], comm[3]
    if cls > 3 or veh > 6 or island > 3:
        return None

    def vectors(tag, record):
        block = found.get(tag, b"")
        return [struct.unpack_from(">6f", block, i)
                for i in range(0, len(block) - record + 1, record)]

    return {
        "cls": cls, "veh": veh, "test": test, "island": island,
        "id": found[b"JPTX"].split(b"\0")[0].decode("ascii", "replace"),
        "tpad": vectors(b"TPAD", 0x30),
        "lpad": vectors(b"LPAD", 0x30),
        "lstp": len(found.get(b"LSTP", b"")) // 0x24,
    }


def read_levels(rom, offset):
    levels = []
    for tag, payload in blocks(rom, offset):
        if tag != b"COMM":
            continue
        lists, pos = {}, 0
        for name in LEVEL_LISTS:
            count = struct.unpack_from(">H", payload, pos)[0]
            lists[name] = list(struct.unpack_from(f">{count}H", payload, pos + 2))
            pos += 2 + 2 * count
        levels.append(lists)
    return levels


def point(values):
    x, y, z, a, b, c = values
    return f"pos=({x:.1f}, {y:.1f}, {z:.1f}) winkel=({a:.2f}, {b:.2f}, {c:.2f})"


def report(tasks, levels):
    lines = [f"Aufgaben gefunden: {len(tasks)} (erwartet: 61)", ""]

    lines.append("Aufgaben mit Startplatz (TPAD) je Insel; in Klammern Aufgaben insgesamt")
    lines.append(f"{'Fahrzeug':18}" + "".join(f"{n:>16}" for n in ISLANDS))
    for veh, name in enumerate(VEHICLES):
        cells = []
        for island in range(4):
            here = [t for t in tasks if t["veh"] == veh and t["island"] == island]
            cells.append(f"{sum(1 for t in here if t['tpad'])} ({len(here)})")
        lines.append(f"{name:18}" + "".join(f"{c:>16}" for c in cells))

    lines += ["", "Erster Startplatz je Insel und Fahrzeug"]
    missing = []
    for island, island_name in enumerate(ISLANDS):
        for veh in FREEPLAY_VEHICLES:
            here = sorted((t for t in tasks if t["veh"] == veh and t["island"] == island),
                          key=lambda t: (t["cls"], t["test"]))
            with_pad = [t for t in here if t["tpad"]]
            label = f"{island_name} / {VEHICLES[veh]}"
            if with_pad:
                task = with_pad[0]
                lines.append(f"  {label}: {task['id']} {point(task['tpad'][0])}")
            elif here:
                task = here[0]
                extra = point(task["lpad"][0]) if task["lpad"] else "ohne Landeplatz"
                lines.append(f"  {label}: {task['id']} kein TPAD; LPAD {extra}")
                missing.append(label)
            else:
                lines.append(f"  {label}: keine Aufgabe")
                missing.append(label)
    lines += ["", f"Ohne eigenen Startplatz: {len(missing)}"]
    lines += [f"  {m}" for m in missing]

    lines += ["", "Birdman: Klasse -> Insel (alle Aufgaben)"]
    for task in sorted((t for t in tasks if t["veh"] == 6), key=lambda t: (t["cls"], t["test"])):
        lines.append(f"  Klasse {task['cls']} Aufgabe {task['test']}: "
                     f"{ISLANDS[task['island']]}, TPAD {len(task['tpad'])}")

    lines += ["", f"Level-Dateien: {len(levels)}"]
    for texture in MISSILE_TEXTURES:
        holders = [i for i, level in enumerate(levels) if texture in level["texture"]]
        lines.append(f"Raketentextur 0x{texture:X} in Level: "
                     + (", ".join(f"0x{i:X}" for i in holders) or "keinem"))

    def textures(ids):
        return set().union(*(set(levels[i]["texture"]) for i in ids if i < len(levels)))

    base = textures(BASE_LEVELS["Basis"])
    for island, level in ISLAND_LEVELS.items():
        have = base | textures([level])
        lacking = [f"0x{t:X}" for t in MISSILE_TEXTURES if t not in have]
        lines.append(f"  {ISLANDS[island]} + Basis: "
                     + (f"fehlt {', '.join(lacking)}" if lacking else "vorhanden"))
    for veh, ids in VEHICLE_LEVELS.items():
        have = base | textures(ids)
        lacking = [f"0x{t:X}" for t in MISSILE_TEXTURES if t not in have]
        lines.append(f"  {VEHICLES[veh]} (Lark) + Basis: "
                     + (f"fehlt {', '.join(lacking)}" if lacking else "vorhanden"))
    gyro_only = textures(VEHICLE_LEVELS[2]) - base
    for veh in FREEPLAY_VEHICLES:
        if veh != 2:
            gyro_only -= textures(VEHICLE_LEVELS[veh])
    lines.append("Texturen nur beim Gyrocopter: "
                 + (", ".join(f"0x{t:X}" for t in sorted(gyro_only)) or "keine"))
    return "\n".join(lines) + "\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("rom")
    parser.add_argument("-o", "--output", default="freeplay_probe.txt")
    args = parser.parse_args(argv)

    rom = load_rom(args.rom)
    digest = hashlib.sha1(rom).hexdigest()
    if digest != EU_SHA1:
        sys.exit(f"Falsche ROM (SHA-1 {digest}). Gebraucht wird die europäische Version.")
    users, level_file = file_table(rom)
    if level_file is None:
        sys.exit("Dateitabelle nicht lesbar: kein Level-Eintrag gefunden.")
    tasks = [t for t in (read_task(rom, offset) for offset in users) if t]
    text = report(tasks, read_levels(rom, level_file))
    Path(args.output).write_text(text, encoding="utf-8")
    print(text)
    print(f"Gespeichert: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
