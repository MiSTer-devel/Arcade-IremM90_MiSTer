# Test ROMs

Homebrew V35 programs for the M90 core, for the simulator and the real board. The runtime
(`entry.S`, `playfield.c`, `util.h`, `v35_sfr.h`, `obj.h`) is from the m107_testbed repository's
m90 branch. `make` builds them all with `ia16-elf-gcc`; each is `build/<name>/cpu.bin`, a 256K
CPU ROM image, and `build/<name>/testrom.mra`, which loads it with Bomber Man's graphics and
sound ROMs from `dynablst.zip` on an unencrypted 2 Mbit board (board type `10`). In the
simulator they are the games `hello` and `timing`.

On the real board the image goes in the two CPU ROM sockets, split into even and odd bytes by
`make`: `build/<name>/bbm-p0.ic65` (low) and `bbm-p1.ic62` (high), 128K each. With PicoROMs
named `cpu_l0` and `cpu_h0` in those sockets, `make picorom` builds and uploads `timing` (or
`make picorom TARGET=<name>` another program) as 1 Mbit ROMs. The image is not stored in the
PicoROMs' flash, so it is lost when they power off.

## hello

Prints HELLO WORLD.

## timing

Measures throughput against the video timing. The time base is the vertical blank on INTP0: the
handler switches the edge it waits for, so both the start and the end of vblank are interrupts.
TM0 runs free at CPU clock / 6 and is read at each edge, so every window also has a length in
timer ticks. At each vblank end TM1 is started with half the active period; its interrupt turns
the background blue, so the screen is split where the timer fired, and the GA25 write test then
runs from there to the next vblank.

Each test is one loop (`src/tests.S`, aligned to 16 bytes, since the fetch timing depends on
it) run until an interrupt's event count changes; the result
is the number of iterations, each 16 copies of the operation (`ROM MISS`: 8 pairs of reads 800h
apart, every one a `rom_cache` miss; `CODE`: one far call through 64 jumps 1K apart, every
fetch a miss; `LOOP`: the loop alone).

| Screen | Result | Window |
|---|---|---|
| `TM0 TICKS FRAME`, `VBLANK` | `frame_ticks`, `vblank_ticks` | vblank start to start; start to end |
| `TM1 DELAY SET`, `TOOK` | `tm1_delay`, `tm1_ticks` | TM1's period; vblank end to its interrupt |
| `LOOP` `ALU` `MUL` | `loop`, `alu`, `mul` | one frame: register add, 16-bit multiply |
| `RAM RD` `RAM WR` | `ram_rd`, `ram_wr` | one frame, work RAM |
| `ROM RD` `MISS` `CODE` | `rom_rd`, `rom_miss`, `code_miss` | one frame, CPU ROM |
| `PAL RD/WR`, `VRAM RD/WR` | `*_vbl`, `*_act` | vblank, then the active display of the same frame |
| `VRAM WR AFTER TM1` | `timed_vram_wr` | TM1's interrupt to the next vblank |

The padded write tests (`PAD_NOPS`, over the link only) repeat the palette and VRAM writes
with 0-16 NOPs after each: the palette's cost rises with every NOP, the GA25's in steps of its
CPU slot. Build with `make CFLAGS="... -DRFM_VALUE=0xEC"` (the default CFLAGS plus the define)
to turn the V35's refresh off, which the core does not model.

All values are hex. The results are the `struct results` in `src/timing.c`, at A0000h (the
simulator's `WORK_RAM` offset 0), with `magic` 4D54h once a pass has finished. The tests
run back to back, one frame each, and the screen is updated after each pass (about 12 frames).

### Reading the results over the debug link

`bin/timing_link.py` fetches the results from the simulator or the board:

```sh
bin/timing_link.py --sim               # runs ../sim/sim --server with the timing program
bin/timing_link.py --hw                # the board, after `make picorom`; resets it first
bin/timing_link.py --hw --json         # as JSON
bin/timing_link.py --hw --passes 5     # waits until 5 passes are done
bin/timing_link.py --hw --peek A000:0:2E   # dumps memory, SEG:OFF:COUNT in hex
```

The link (`src/debug_link.c`, ported from the PGM test ROMs) runs over the comms session of
the PicoROM in the even-byte socket (`cpu_l0`, pypicorom `start_comms(0x1F800)`). The
PicoROM keeps its registers in a 1K block of its ROM image. Each of its bytes is the low byte
of a V35 ROM word, so the block covers CPU ROM 3F000h-3F7FFh, which the programs leave unused.
The program reads `in_byte` to take the host's bytes, and sends byte b by reading
`out_area[b]`. The simulator's `debug_link.*` server methods emulate the PicoROM, including
the copy of the registers in `rom_cache`, so the same code runs in both.

A new PicoROM session restarts the link's sequence counts, so `--hw` holds the board in reset
(through `cpu_l0`'s reset pin) while it starts one, and the program starts over.

`timing` answers requests between passes. Its protocol is at `serve_link` in `src/timing.c`:
`PING`, `GET_RESULTS` (the `struct results` bytes) and `READ_MEM`, with little-endian values.
