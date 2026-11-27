#!/usr/bin/env python3
"""Reads the timing test's results over the debug link (src/debug_link.c), from the simulator or
from the real board through the PicoROM in the even-byte CPU ROM socket.

    bin/timing_link.py --sim [--frames N]     # runs sim/sim --server with the timing program
    bin/timing_link.py --hw [--device cpu_l0] # the board, running `make picorom`'s upload
    options: --json (print the results as JSON), --peek SEG:OFF:COUNT (dump memory instead)

The program serves requests between passes (about 12 frames apart), so each request waits up to
a pass. Protocol (src/timing.c): request 'TM' ver seq cmd len payload, response 'tm' ver seq
status len payload, little-endian values.
"""

from __future__ import annotations

import argparse
import json
import struct
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

COMMS_ADDR = 0x1F800  # the PicoROM device address (DEBUG_LINK_DEVICE_ADDR)
VERSION = 1
PING_MAGIC = 0x9035

CMD_PING = 0x01
CMD_GET_RESULTS = 0x10
CMD_READ_MEM = 0x20

STATUS_NAMES = {0x00: "OK", 0x02: "BAD_VERSION", 0x03: "BAD_LENGTH", 0x04: "BAD_CMD"}

# struct results in src/timing.c
FIELDS = """magic pass frame_ticks vblank_ticks tm1_delay tm1_ticks loop alu mul ram_rd ram_wr rom_rd
rom_miss code_miss pal_rd_vbl pal_rd_act pal_wr_vbl pal_wr_act vram_rd_vbl vram_rd_act vram_wr_vbl
vram_wr_act timed_vram_wr""".split()
PAD_NOPS = (0, 2, 4, 6, 8, 10, 12, 16)
FIELDS += [f"pal_wr_pad{n}" for n in PAD_NOPS] + [f"vram_wr_pad{n}" for n in PAD_NOPS]
# write style tests (src/tests.S test_st_*): name, the instruction, operations per iteration
STYLES = [
    ("mov_b", "mov [si],al", 16),
    ("mov_d8", "mov [si+2],ax", 16),
    ("mov_acc_dir", "mov [d16],ax (A3)", 16),
    ("mov_reg_dir", "mov [d16],dx (89 16)", 16),
    ("mov_imm", "mov word [si],imm16", 16),
    ("push", "push ax", 16),
    ("stosb", "stosb", 16),
    ("stosw", "stosw", 16),
    ("rep_stosw16", "rep stosw, cx 16", 16),
    ("rep_stosw64", "rep stosw, cx 64", 64),
    ("rep_stosb64", "rep stosb, cx 64", 64),
    ("lodsw", "lodsw", 16),
    ("rep_lodsw64", "rep lodsw, cx 64", 64),
    ("rep_movsw32", "rep movsw, cx 32", 32),
]
FIELDS += [f"st_{name}" for name, _, _ in STYLES]

SIM_TICKS_PER_FRAME = 666_000


class LinkError(RuntimeError):
    pass


class SimDevice:
    """The simulator's PicoROM emulation (debug_link.* server methods)."""

    def __init__(self, game: str = "timing"):
        self.proc = subprocess.Popen(["./sim", "--server"], cwd=REPO_ROOT / "sim", stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True)
        self.id = 0
        self.timeout_ticks = 120 * SIM_TICKS_PER_FRAME
        self.call("sim.initialize", headless=True)
        self.call("sim.load_game", name=game)
        self.call("debug_link.start", comms_addr=COMMS_ADDR)
        self.call("sim.reset", cycles=100)

    def call(self, method: str, **params):
        self.id += 1
        self.proc.stdin.write(json.dumps({"id": self.id, "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise LinkError("sim exited")
            if not line.startswith("{"):
                continue
            rsp = json.loads(line)
            if rsp.get("id") != self.id:
                continue
            if not rsp.get("ok"):
                raise LinkError(f"{method}: {rsp}")
            return rsp["result"]

    def write(self, data: bytes) -> None:
        self.call("debug_link.write", data_hex=data.hex())

    def read_exact(self, n: int) -> bytes:
        data = bytes.fromhex(self.call("debug_link.read", max_bytes=n, min_bytes=n,
                                       timeout_cycles=self.timeout_ticks)["data_hex"])
        if len(data) != n:
            raise LinkError(f"timed out: wanted {n} bytes, got {len(data)}")
        return data

    def close(self) -> None:
        self.proc.stdin.close()
        self.proc.wait(timeout=30)


class PicoRomDevice:
    """A PicoROM comms session (pypicorom).

    A new session starts the PicoROM's sequence counts at 0, which a program already talking over
    the link would not follow, so the board is held in reset (the PicoROM's reset pin) while the
    session starts, as in `make picorom`.
    """

    def __init__(self, name: str, reset: bool = True, timeout_s: float = 2.0):
        import pypicorom

        self.p = pypicorom.open(name)
        try:  # a session left over from an earlier run; none after the PicoROM powers up
            self.p.end_comms()
        except pypicorom.CommsStateError:
            pass
        if reset:
            self.p.set_parameter("reset", "low")
        self.p.start_comms(COMMS_ADDR)
        if reset:
            time.sleep(0.1)
            self.p.set_parameter("reset", "z")
        self.timeout_s = timeout_s

    def write(self, data: bytes) -> None:
        self.p.write(data)

    def read_exact(self, n: int) -> bytes:
        return bytes(self.p.read_exact(n, self.timeout_s))

    def close(self) -> None:
        self.p.end_comms()


class TimingLink:
    def __init__(self, dev):
        self.dev = dev
        self.seq = 0

    def request(self, cmd: int, payload: bytes = b"") -> bytes:
        self.seq = (self.seq + 1) & 0xFF
        self.dev.write(b"TM" + bytes([VERSION, self.seq, cmd, len(payload)]) + payload)
        # skip anything before our response (a late reply to an earlier, timed-out request)
        for _ in range(8):
            window = b""
            for _ in range(4096):
                window = (window + self.dev.read_exact(1))[-2:]
                if window == b"tm":
                    break
            else:
                raise LinkError("no response")
            _, seq, status, length = self.dev.read_exact(4)
            body = self.dev.read_exact(length) if length else b""
            if seq != self.seq:
                continue
            if status != 0:
                raise LinkError(f"command {cmd:#04x} failed: {STATUS_NAMES.get(status, hex(status))}")
            return body
        raise LinkError(f"no response with seq {self.seq}")

    def ping(self) -> int:
        magic, passes = struct.unpack("<HH", self.request(CMD_PING))
        if magic != PING_MAGIC:
            raise LinkError(f"bad ping magic {magic:#06x}")
        return passes

    def results(self) -> dict:
        body = self.request(CMD_GET_RESULTS)
        if len(body) != 2 * len(FIELDS):
            raise LinkError(f"results are {len(body)} bytes, expected {2 * len(FIELDS)}")
        return dict(zip(FIELDS, struct.unpack(f"<{len(FIELDS)}H", body)))

    def read_mem(self, seg: int, off: int, count: int) -> bytes:
        return self.request(CMD_READ_MEM, struct.pack("<HHB", off, seg, count))


def print_results(r: dict) -> None:
    print(f"pass {r['pass']}")
    print(f"TM0 ticks     frame {r['frame_ticks']:04X}  vblank {r['vblank_ticks']:04X}")
    print(f"TM1           set   {r['tm1_delay']:04X}  took   {r['tm1_ticks']:04X}")
    print("iterations per frame")
    print(f"  loop {r['loop']:04X}  alu {r['alu']:04X}  mul {r['mul']:04X}")
    print(f"  ram rd {r['ram_rd']:04X}  ram wr {r['ram_wr']:04X}")
    print(f"  rom rd {r['rom_rd']:04X}  miss {r['rom_miss']:04X}  code {r['code_miss']:04X}")
    print("              vblank  active")
    for name, key in (("pal rd", "pal_rd"), ("pal wr", "pal_wr"), ("vram rd", "vram_rd"), ("vram wr", "vram_wr")):
        print(f"  {name:10s}  {r[key + '_vbl']:04X}    {r[key + '_act']:04X}")
    print(f"vram wr after TM1  {r['timed_vram_wr']:04X}")
    # clocks per operation: the frame's CPU clocks (TM0 ticks x 6) over the iterations, less the
    # bare loop's iteration, over the operations in one
    clocks = r["frame_ticks"] * 6
    loop = clocks / r["loop"] if r["loop"] else 0
    print("write styles (ram)            iters  clocks/op")
    print(f"  {'mov [si],ax':26s}  {r['ram_wr']:04X}   {(clocks / r['ram_wr'] - loop) / 16:6.2f}" if r["ram_wr"] else "")
    for name, insn, ops in STYLES:
        n = r[f"st_{name}"]
        print(f"  {insn:26s}  {n:04X}   {(clocks / n - loop) / ops:6.2f}" if n else f"  {insn:26s}  {n:04X}")
    print("writes padded with N nops   " + " ".join(f"{n:4d}" for n in PAD_NOPS))
    for name in ("pal", "vram"):
        print(f"  {name:4s} wr                    " + " ".join(f"{r[f'{name}_wr_pad{n}']:04X}" for n in PAD_NOPS))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--sim", action="store_true", help="run the simulator")
    g.add_argument("--hw", action="store_true", help="talk to the board through a PicoROM")
    ap.add_argument("--device", default="cpu_l0", help="PicoROM name (default cpu_l0)")
    ap.add_argument("--no-reset", action="store_true",
                    help="don't reset the board; only for a program that hasn't used the link since its reset")
    ap.add_argument("--passes", type=int, default=1, help="wait until this many passes are done")
    ap.add_argument("--json", action="store_true", help="print the results as JSON")
    ap.add_argument("--peek", metavar="SEG:OFF:COUNT", help="dump memory (hex) instead of the results")
    args = ap.parse_args()

    dev = SimDevice() if args.sim else PicoRomDevice(args.device, reset=not args.no_reset)
    try:
        link = TimingLink(dev)
        # the program answers between passes, and keeps answering while requests keep coming, so
        # wait a few frames between pings
        deadline = time.monotonic() + 30 + args.passes
        for _ in range(4 * args.passes + 8):
            try:
                passes = link.ping()
            except LinkError as e:
                if args.sim or time.monotonic() > deadline:
                    raise
                print(f"ping: {e}", file=sys.stderr)
                continue
            if passes >= args.passes:
                break
            if args.sim:
                dev.call("sim.run_frames", count=4)
            elif time.monotonic() > deadline:
                raise LinkError(f"only {passes} passes done")
            else:
                time.sleep(0.1)
        else:
            raise LinkError(f"only {passes} passes done")

        if args.peek:
            seg, off, count = (int(x, 16) for x in args.peek.split(":"))
            print(link.read_mem(seg, off, count).hex(" "))
            return 0

        r = link.results()
        if r["magic"] != 0x4D54:
            raise LinkError(f"bad results magic {r['magic']:#06x}")
        if args.json:
            print(json.dumps(r))
        else:
            print_results(r)
    finally:
        try:
            dev.close()
        except Exception as e:  # don't hide the error that got us here
            print(f"close: {e}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
