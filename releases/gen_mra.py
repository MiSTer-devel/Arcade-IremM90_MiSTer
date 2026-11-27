#!/usr/bin/env python3
"""Generates the ROM block of an M90 MRA from MAME's driver (irem/m90.cpp) and its V35
decryption tables (irem/irem_cpu.cpp).

    releases/gen_mra.py SET [--mame ~/Source/mame]          # print SET's <rom index="0"> block
    releases/gen_mra.py --check [--mame ...]                # compare with the MRAs in releases/
    releases/gen_mra.py --update [--mame ...]               # replace their ROM blocks with these

The block is what rtl/rom.sv's loader reads: the board configuration byte (board_pkg's
board_cfg_t: 80h secure, 20h M99 sound, 10h a 2 Mbit (256K) CPU ROM, mirrored), then per region
its index and 24-bit size, then the data. Regions: 00 CPU ROM (ROM_LOAD16_BYTE pairs), 01 GFX (the
four planes interleaved into 32-bit words), 02 sound CPU (its first 64K), 03 samples, 04 the
secure mode's opcode table.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

# The sets the core runs, with their MAME machine config. The V30 bootlegs (dynablstb*, bomblord:
# different video and interrupt hardware) and quizf1 (1M of banked code above the 512K main ROM,
# past the core's 20-bit ROM address) are left out.
MACHINE_TABLE = {
    "hasamu": "gunforce", "bombrman": "bomberman", "bbmanwj": "dynablaster", "bbmanw": "dynablaster",
    "riskchal": "gussun", "matchit2": "matchit2", "dicegame": None,
}
M99_MACHINES = {"bbmanw"}


def parse_driver(text: str):
    games = {}
    for m in re.finditer(r"^GAME\(\s*(\d+),\s*(\w+),\s*(\w+),\s*(\w+),\s*(\w+),\s*\w+,\s*\w+,\s*\w+,\s*"
                         r"\"([^\"]*)\",\s*\"([^\"]*)\"", text, re.M):
        year, name, parent, machine, inputs, maker, title = m.groups()
        games[name] = dict(year=year, parent=None if parent == "0" else parent, machine=machine,
                           inputs=inputs, maker=maker, title=title)
    roms = {}
    for m in re.finditer(r"^ROM_START\(\s*(\w+)\s*\)(.*?)^ROM_END", text, re.M | re.S):
        regions, cur = {}, None
        for line in m.group(2).splitlines():
            r = re.search(r"ROM_REGION(?:16_LE)?\(\s*(\w+),\s*\"(\w+)\"", line)
            if r:
                cur = r.group(2)
                regions[cur] = dict(files=[])
                continue
            r = re.search(r"ROM_LOAD(16_BYTE)?\(\s*\"([^\"]+)\",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*CRC\((\w+)\)", line)
            if r and cur:
                regions[cur]["files"].append(dict(name=r.group(2), offset=int(r.group(3), 16),
                                                  size=int(r.group(4), 16), crc=r.group(5).lower(),
                                                  byte16=bool(r.group(1))))
        roms[m.group(1)] = regions
    return games, roms


def parse_tables(text: str):
    tables = {}
    for m in re.finditer(r"const uint8_t (\w+)_decryption_table\[256\]\s*=\s*\{(.*?)\};", text, re.S):
        body = re.sub(r"/\*.*?\*/|//[^\n]*", "", m.group(2), flags=re.S)
        vals = [0x90 if v == "xxxx" else int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]{2}|xxxx", body)]
        assert len(vals) == 256, m.group(1)
        tables[m.group(1)] = vals
    return tables


def size_part(region: int, size: int) -> str:
    return f"{region:02x} {size >> 16 & 0xff:02x} {size >> 8 & 0xff:02x} {size & 0xff:02x}"


def rom_block(name: str, games, roms, tables, indent="    ") -> str:
    g = games[name]
    regions = roms[name]
    # a clone's file with the parent's CRC is only in the parent's zip (split sets), under its name
    if g["parent"]:
        parent_names = {f["crc"]: f["name"] for r in roms[g["parent"]].values() for f in r["files"]}
        for r in regions.values():
            for f in r["files"]:
                f["name"] = parent_names.get(f["crc"], f["name"])
    table = MACHINE_TABLE[g["machine"]]
    cpu = regions["maincpu"]["files"]
    cpu_size = sum(f["size"] for f in cpu)
    cfg = (0x80 if table else 0) | (0x20 if g["machine"] in M99_MACHINES else 0) | (0x10 if cpu_size == 0x40000 else 0)
    notes = ", ".join(n for n, on in (("secure", cfg & 0x80), ("m99", cfg & 0x20), ("2mbit", cfg & 0x10)) if on)
    zips = [f"{g['parent']}.zip", f"{name}.zip"] if g["parent"] else [f"{name}.zip"]

    i1, i2, i3 = indent, indent * 2, indent * 3
    out = [f'{i1}<rom index="0" zip="{"|".join(zips)}" md5="None" address="0x30000000">',
           f"{i2}<!-- board type -->", f"{i2}<part>{cfg:02x}</part>" + (f" <!-- {notes} -->" if notes else ""), ""]

    out += [f"{i2}<!-- maincpu -->", f"{i2}<part>{size_part(0, cpu_size)}</part>"]
    pairs = {}
    for f in cpu:
        pairs.setdefault(f["offset"] & ~1, {})[f["offset"] & 1] = f
    for base in sorted(pairs):
        out.append(f'{i2}<interleave output="16">')
        for lane, mp in ((1, "10"), (0, "01")):
            f = pairs[base][lane]
            out.append(f'{i3}<part name="{f["name"]}" crc="{f["crc"]}" map="{mp}"/>')
        out.append(f"{i2}</interleave>")
    out.append("")

    gfx = sorted(regions["gfx1"]["files"], key=lambda f: f["offset"])
    assert len(gfx) == 4
    out += [f"{i2}<!-- gfx -->", f"{i2}<part>{size_part(1, sum(f['size'] for f in gfx))}</part>",
            f'{i2}<interleave output="32">']
    for f, mp in zip(gfx, ("0001", "0010", "0100", "1000")):
        out.append(f'{i3}<part name="{f["name"]}" crc="{f["crc"]}" map="{mp}" />')
    out += [f"{i2}</interleave>", ""]

    (snd,) = regions["soundcpu"]["files"]
    length = min(snd["size"], 0x10000)  # the Z80's ROM; dicegame's is 128K, of which it maps 64K
    out += [f"{i2}<!-- sound cpu -->", f"{i2}<part>{size_part(2, length)}</part>",
            f'{i2}<part name="{snd["name"]}" crc="{snd["crc"]}"' + (f' length="0x{length:x}"' if length != snd["size"] else "") + " />", ""]

    samples = regions.get("m72", {"files": []})["files"]
    if samples:
        (smp,) = samples
        out += [f"{i2}<!-- sound samples -->", f"{i2}<part>{size_part(3, smp['size'])}</part>",
                f'{i2}<part name="{smp["name"]}" crc="{smp["crc"]}" />', ""]

    if table:
        vals = tables[table]
        out += [f"{i2}<!-- cpu key -->", f"{i2}<part>{size_part(4, 256)}</part>", f"{i2}<part>"]
        out += [f"{i3}" + " ".join(f"{v:02x}" for v in vals[r:r + 16]) for r in range(0, 256, 16)]
        out.append(f"{i2}</part>")
    if out[-1] == "":
        out.pop()
    out.append(f"{i1}</rom>")
    return "\n".join(out)


def mra_rom_facts(text: str):
    """The board byte, each named part's (name, crc), the size headers and the key bytes of an MRA's ROM 0 block"""
    m = re.search(r'<rom index="0".*?</rom>', text, re.S)
    block = re.sub(r"<!--.*?-->", "", m.group(0), flags=re.S)
    parts = re.findall(r"<part([^>]*?)/>|<part([^>]*)>(.*?)</part>", block, re.S)
    named, raw = [], []
    for attrs2, attrs, body in parts:
        a = attrs or attrs2
        n = re.search(r'name="([^"]+)"', a)
        if n:
            named.append((n.group(1), re.search(r'crc="(\w+)"', a).group(1).lower()))
        else:
            raw.append(" ".join(body.split()).lower())
    return named, raw


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("set", nargs="?")
    ap.add_argument("--mame", default=str(Path.home() / "Source/mame"))
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--update", action="store_true")
    args = ap.parse_args()
    irem = Path(args.mame) / "src/mame/irem"
    games, roms = parse_driver((irem / "m90.cpp").read_text())
    tables = parse_tables((irem / "irem_cpu.cpp").read_text())

    if args.update:
        for f in sorted(Path(__file__).parent.rglob("*.mra")):
            text = f.read_text()
            name = re.search(r"<setname>(\w+)</setname>", text).group(1)
            if name in games and games[name]["machine"] in MACHINE_TABLE:
                new = re.sub(r'[ \t]*<rom index="0".*?</rom>', lambda _: rom_block(name, games, roms, tables), text,
                             count=1, flags=re.S)
                if new != text:
                    f.write_text(new)
                    print(f"updated {f.relative_to(Path(__file__).parent)}")
        return 0

    if args.check:
        bad = 0
        for f in sorted(Path(__file__).parent.rglob("*.mra")):
            text = f.read_text()
            name = re.search(r"<setname>(\w+)</setname>", text).group(1)
            if name not in games or games[name]["machine"] not in MACHINE_TABLE:
                print(f"{f.name}: {name} not generated")
                continue
            got = mra_rom_facts(text)
            want = mra_rom_facts(rom_block(name, games, roms, tables))
            ok = got == want
            bad += not ok
            print(f"{'ok  ' if ok else 'DIFF'} {name:9s} {f.name}")
            if not ok:
                print(f"     mra: {got}\n     gen: {want}")
        return 1 if bad else 0

    if not args.set:
        ap.error("give a set, or --check")
    print(rom_block(args.set, games, roms, tables))
    return 0


if __name__ == "__main__":
    sys.exit(main())
