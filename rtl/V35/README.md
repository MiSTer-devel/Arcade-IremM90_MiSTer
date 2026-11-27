# V35 CPU

The V35 is the nuBoard **V35S core v2**, a pin-level model of the NEC uPD70337 (V35 with
Software Guard) checked against the real part in nuBoard's differential harness.

- Source: https://github.com/wickerwaka/nuBoard, branch `v35s-harness`, commit
  `d624adc` (RAMEN clear: the read side, PUSH R, CALL and interrupt-entry pushes on silicon
  timing), directory `fpga/v35s/core`.
- `v35/*` from there are copied here unchanged, as are `v35_sfr.sv` and `v35_refresh.sv`.
  The microcode is in `urom/*.uasm` and the generated `*.hex`/`*.svh` files.
- `v35_trace.sv` is not copied; it is a harness-only trace hook.
- `CORE_NOTES.md` is the core's own README: its design log and divergence list.

## Local changes

- `v35_top.sv`: a `UROM_DIR` parameter, passed to `v35_useq`, so the microcode hex files are
  found from this project's directories.
- `v35.sv` (new): the `V35` module `m90.sv` instantiates. It keeps the port list of the
  previous core and adapts the pins:
  - it rebuilds the 20-bit address from the multiplexed row/column pins;
  - it drives X1's rising edge (`x_rise`) from `ce`;
  - it routes INTP0-2, NMI, INT, N/S and READY through the core's port-pin inputs;
  - it connects the secure-mode opcode table load port;
  - it adds `n_bcyc`, low for the whole bus cycle (the /MREQ pin), for early decodes.

## Notes

- `ce` is X1's rising edge (16 MHz on M90), driven to `x_rise`; the core ignores `x_fall`. Holding it low freezes the core; `m90.sv` does this for
  ROM-cache misses.
- READY (pin P17) only inserts waits once the program sets PMC1 bit 7 and the WTC field to 3,
  as on the real part.
- **Wait states.** Each memory cycle takes the WTC field of its own address's block: fields 0-5
  are the 128K blocks 00000-BFFFF, field 6 is C0000-FFFFF and field 7 is I/O. A field of 3 is
  2 waits plus READY, once PMC1 bit 7 makes P17 READY.
  - The games write IDB, then PMC1 = 80h (P17 as READY), then WTC, then PRC = 0Ch. Between the
    PMC1 and WTC writes WTC is still its reset value, FFFFh, so every cycle (the code fetches
    included) waits for READY.
  - dynablst writes WTC = 7055h: 1 wait for 00000-7FFFF and I/O, none for 80000-BFFFF, READY for
    C0000-FFFFF. bbmanw writes 3000h: no waits except READY for C0000-FFFFF. That READY region
    holds the GA25 (D0000-DFFFF), the palette RAM (E0000-EFFFF) and ROM mirrors.
  - `m90.sv`: at /MREQ's fall the upper address bits (`n_bcyc`) mark a GA25 cycle, and READY is
    the GA25's `mem_ready` for it. The GA25 has a CPU slot every 16 of its clocks; it holds a
    cycle, read or write, until the second slot point after the cycle starts, as the board does
    (measured with the timing test ROM's padded writes). A read is served at its first slot. A
    write's /MSTB falls after READY's sample, so the GA25 latches its address and datum at the
    strobe and writes them at the next slot.
- **Not modelled:**
  - **Refresh cycles.** The core serves none (`CORE_NOTES.md`, "Refresh timing"). The M90 games
    all write RFM = 00h (refresh off) while booting, so this only matters for a program that
    leaves RFM at its reset value, FCh. On the board that costs about 23% of the CPU's speed.
  - **Some instructions' timing with PRC.RAMEN = 0.** The games all run PRC = 0Ch. With RAMEN
    clear the real V35 goes on with the microprogram while a data access runs. The core models
    this for the stores, the reads, PUSH R, CALL, interrupt entry, RETI, POP R, RET far and the
    REP string moves and stores. REP CMPBK, REP CMPM, PUSH of a segment register and PREPARE
    still take the RAMEN = 1 timing, 1-3 clocks longer per access (`CORE_NOTES.md`).
- CLKOUT is P07's alternate function (PMC0 bit 7); the M90 games never select it.
- In simulation (no `SYNTHESIS` define) `v35_useq` also loads `v35_urom_b0..b2.hex`, a 96-bit
  reference copy of the microcode that the `+v35_chk` plusarg checks against. Verilator warns
  that these files are shorter than the array; that is harmless.
