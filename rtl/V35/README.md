# V35 CPU

The V35 is the nuBoard **V35S core v2**, a pin-level model of the NEC uPD70337 (V35 with
Software Guard) checked against the real part in nuBoard's differential harness.

- Source: https://github.com/wickerwaka/nuBoard, branch `v35s-harness`, commit
  `4a7ad91` (CLKOUT on P07, READY sampled 2 clocks after /MREQ falls), directory `fpga/v35s/core`.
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
  - it drives X1's rise and fall from alternate `ce` pulses;
  - it routes INTP0-2, NMI, INT, N/S and READY through the core's port-pin inputs;
  - it connects the secure-mode opcode table load port;
  - it adds `n_bcyc`, low for the whole bus cycle (the /MREQ pin), for early decodes.

## Notes

- `ce` is each X1 edge (32 MHz for M90's 16 MHz X1), alternately `x_rise` and `x_fall`. Holding it low freezes the core; `m90.sv` does this for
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
  - `m90.sv`: at /MREQ's fall the upper address bits (`n_bcyc`) mark a GA25 cycle. READY is low
    for it while the GA25 is busy, or while the cycle's strobe is out and not yet taken; the GA25
    takes the access at the strobe. READY is sampled one clock after a read's /MSTB falls, so a
    read waits for its own access; a write's /MSTB falls after the sample, so a write waits only
    for an earlier access and is posted (the GA25 latches its address and datum).
- CLKOUT is P07's alternate function (PMC0 bit 7); the M90 games never select it.
- In simulation (no `SYNTHESIS` define) `v35_useq` also loads `v35_urom_b0..b2.hex`, a 96-bit
  reference copy of the microcode that the `+v35_chk` plusarg checks against. Verilator warns
  that these files are shorter than the array; that is harmless.
