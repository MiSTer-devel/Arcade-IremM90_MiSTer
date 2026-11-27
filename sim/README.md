# M90 Simulator

A Verilator-based simulator for the Irem M90 core, for running and testing the
core without FPGA hardware. Ported from the Arcade-IremM72 simulator.

## Building

Requirements (homebrew): `verilator`, `sdl2`, and optionally `capstone` (for
disassembly in the CPU window).

```sh
cd sim
make sim          # builds ./sim
```

The V35 (the nuBoard V35S core v2, see `../rtl/V35/README.md`), tv80 (Z80)
and jt51 cores are all Verilog/SystemVerilog and are compiled directly. The
V35's microcode is loaded at startup from `../rtl/V35/*.hex`, so run `./sim`
from this directory. `singleport_ram` (`rtl/dpramv.sv`) uses a behavioural model
under `` `ifdef VERILATOR `` in place of the Quartus `altsyncram`.

## Running

```sh
./sim                 # GUI, loads dynablst by default
./sim bbmanw          # GUI, named game
./sim path/to.mra     # GUI, arbitrary MRA
./sim --server        # headless JSON server on stdin/stdout
```

Games are loaded from zips in `../roms` (override with `M90_ROM_DIR`) using the
MRAs in `../releases`. Registered games: `dynablst`, `atompunk`, `bombrman`,
`bbmanw`, `bbmanwj`, `bbmanwja`, `newapunk`, `riskchal`, `gussun`, `hasamu`, `dicegame`,
`matchit2`, `shisen2`. The MRAs
specify a DDR load address (the hardware replays the stream through
`ddr_download_adaptor`); the sim streams the bytes straight into `rom_loader`.

`hello` and `timing` run the homebrew programs in `../testroms` (build them
first with `make -C ../testroms`; needs `ia16-elf-gcc`) on Bomber Man's
graphics and sound from `dynablst.zip`. `timing` keeps its results at work RAM
offset 0 (`memory.read` of `WORK_RAM`); see `../testroms/README.md`.

GUI keys (player 1): arrows = joystick, LShift/Z/X/C = buttons, `1`/`2` =
start 1/2, `5`/`6` = coin 1/2, F12 = screenshot.

## Headless server

One JSON object per line on stdin, one response per line on stdout:

```sh
printf '%s\n' \
  '{"id":1,"method":"sim.initialize","params":{"headless":true}}' \
  '{"id":2,"method":"sim.load_game","params":{"name":"dynablst"}}' \
  '{"id":3,"method":"sim.reset","params":{"cycles":100}}' \
  '{"id":4,"method":"sim.run_frames","params":{"count":600}}' \
  '{"id":5,"method":"video.screenshot","params":{"path":"shot.png"}}' \
  | ./sim --server
```

Method families:
- `sim.*`: `initialize`, `load_game`, `load_mra`, `reset`, `run_cycles`, `run_frames`, `run_until`, `status`, `shutdown`.
- `cpu.get_state`: V35 registers in the order AW, CW, DW, BW, SP, BP, IX, IY, DS1, PS, SS, DS0, PC, PSW, plus the linear PC. PC is the offset of the instruction the core last started; the general registers are read from the current register bank (PSW.RB).
- `memory.*`: `read`, `write`, `list_regions`. The regions are `CPU_ROM`, `GFX_ROM`, `WORK_RAM`, `VRAM`, `PALETTE_RAM`, `SOUND_RAM` and `SAMPLE_ROM`.
- `signal.*`: `read`, `list`. Takes VPI hierarchical names or the built-in aliases.
- `input.*`: `set`, `clear`, `press`, `set_dipswitch`, `get_state`. Input names are `left`, `right`, `up`, `down` and `button1`..`button4`, optionally prefixed `p2_`..`p4_` for the other players. `start`/`coin` act on player 1; `start1`..`start4` and `coin1`..`coin4` address a player directly.
- `trace.*`: FST tracing.
- `audio_capture.start`/`stop`: WAV output; `start` takes `filename`.
- `video.screenshot`, `video.set_flip`.
- `state.*`, `nvram.*`: see the notes below.
- `debug_link.*`: `start` (`comms_addr`, the PicoROM device address, default 1F800h), `stop`,
  `write` (`data_hex`), `read` (`max_bytes`, `min_bytes`, `timeout_cycles`; runs the simulation
  until `min_bytes` have arrived). These emulate a PicoROM comms session on the even-byte CPU ROM
  socket, for the test ROMs' debug link (`../testroms/src/debug_link.c`). Call `start` after
  `load_game`, since loading rewrites the ROM.
- `sdram.set_latency` (`channel` `cpu` or `gfx`, `fixed`, `jitter`) adds SDRAM latency;
  `check.rom_reads` (`reset`) reports V35 ROM reads that took stale data;
  `check.write_stats` (`reset`) counts the V35's memory writes by WTC field, region and byte
  lanes, and its I/O writes. Its `ga25` table counts GA25 cycles by key
  `"<wr|rd> <clocks> <pc> <bytes>"`:
  - `clocks`: the CPU clocks READY was low, to the half clock.
  - `pc`: the linear address of the instruction that made the request.
  - `bytes`: its opcode, translated in secure mode, then the next two bytes as stored. Prefixes
    found before the opcode are shown in brackets.

`sim.run_until` takes a condition tree:
- Signal tests: `signal_equals`, `not_equals`, `less_than`, `less_equal`, `greater_than`, `greater_equal` (params `signal`, `value`).
- PC tests: `cpu_pc_equals`, `cpu_pc_in_range`, `cpu_pc_out_of_range`, using the linear PC `(ps<<4)+pc`.
- Combinators: `and`, `or`, `not`.

## Notes / current limitations

- **Save states**: the core does not support them yet. The sim keeps the
  plumbing so that adding them is mostly RTL work: `sim_top` has the DDR and
  `ss_*` ports, plus `SimDDR`, `SimState`, the `state.*` methods and the GUI
  section (`states/<game>/NNN.m90state`). It is all disabled unless built with
  `make SAVESTATES=1`. That defines `M90_SAVESTATES` for Verilator and
  `SIM_HAS_SAVESTATES` for the harness. Until the core is wired up in
  `sim_top.sv`, that build stops with a Verilog `` `error ``. In the default
  build, `state.*` returns `unsupported`.
- nvram/hiscore: not wired into the sim.
- The CPU window disassembles with capstone in x86-16 mode. All the games use
  V35 opcode encryption, so the listing shows the encrypted bytes as stored
  in ROM and is approximate.
- Video is sampled from the core's raw outputs at 320x240. The MiSTer-side
  `irem_video` chain (vshrink, rotation, scaler) is not simulated.
- Audio capture writes 50 kHz stereo WAV.
- One sim tick = one clk_sys (40 MHz) cycle, which is three clk_ram (120 MHz)
  cycles. `sim.run_cycles` counts these ticks. A frame is about 666K ticks.
