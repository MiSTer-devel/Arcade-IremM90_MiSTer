# Savestates

The design is Arcade-IremM72's (itself from Arcade-IGSPGM). Each hardware block shows its state
as a numbered section on an internal savestate bus (`ssbus_if`, `rtl/savestates.sv`).
`memory_stream.sv` gathers the sections into a stream of chunks in a DDR window, or scatters
them back. The window is 4 slots of 4MB from `SS_DDR_BASE` = 3E000000h (`rtl/board_pkg.sv`).
The host keeps the slots: MiSTer saves them through the OSD (`SS3E000000:400000` in
`CONF_STR`), and the simulator writes them to `.m90state` files.

## The controller (rtl/m90.sv)

1. **Park.** `ss_do_save` or `ss_do_restore` raises the V35's `ss_req`. The core runs to its
   next instruction boundary, where its bus is at rest, and freezes. It then rotates its state
   into a shadow RAM and raises `ss_parked` (`rtl/V35/v35_ss.sv`; `CORE_NOTES.md`, work orders
   54 and 55). The CPU's clock enable runs through the park even under the OSD pause.
2. **Pause.** `ss_paused` stops everything the OSD pause stops (the CPU's clock train, the sound
   CPU and YM2151, the GA25's scroll replay). The beam position is recorded as the pause point.
   The GA25's video timing keeps running, so the screen keeps its sync.
3. **Stream.** After a short settle, `save_state_data` queries the sections and streams them to
   the DDR slot, or reads them back from it. A section that does not answer its query is
   skipped.
4. **Resume.** The controller goes idle. `ss_paused`, and with it the V35's `ss_req`, drops when
   the beam reaches the pause point again (after a restore, the point read back from the
   state). The V35 resumes a fixed 557 clocks after `ss_req` falls, the same at a save as at a
   restore. The CPU and pixel clock-enable dividers run freely, so their phase against the beam
   can differ by a clock or two from the original. A restored run is therefore not
   clock-exact: the sound CPU can take an interrupt an instruction earlier or later. Matching
   the phases too would make it exact, but it would hold the resume for up to 5 frames.
5. **Cache flush.** While paused, `rom_cache` clears every line's valid bit and `sample_cache`
   drops its lines, so a save and its restore resume with the same empty caches.

## Sections

`SSIDX_*` in `rtl/board_pkg.sv`. A restore writes them in this order.

| # | Section | Contents |
| --- | --- | --- |
| 0 | GLOBAL | bank select, the CE debt (`deferred_ce`), the pause point (beam V, H) |
| 1, 2 | WORK_RAM_L / _H | 32K x 8 each, the two byte lanes |
| 3 | V35 | the state port's words 000h-117h, 16 bits each (format word 5302h; the shift path; the register RAM; the SFR bytes and pin keepers) |
| 4 | VRAM | 32K x 16 |
| 5 | PALRAM | 2K x 16 |
| 6 | GA25_REGS | the two layers' X/Y scroll and control, the video control |
| 7 | Z80 | `tv80_auto_ss` through `auto_save_adaptor2` |
| 8 | JT51 | `jt51_auto_ss` through `auto_save_adaptor2` |
| 9 | SOUND_RAM | 64K x 8 (the Z80's ROM and RAM) |
| 10 | SOUND_REGS | the sound latch and its flag, the NMI, the NMI timer, the sample address, play flag and output, the sound clock divider's phase |
| 11 | VERSION | the build date, kept as `ss_restored_version` on a restore |

The Z80 section is restored before the sound RAM. A Z80 frozen in a write keeps its strobe
asserted through the pause, and once restored it rewrites the byte that the saved RAM already
holds for it.

`ram_ss_adaptor` (`rtl/ram.sv`) answers a read on the third clock of the access, because the
RAM (`singleport_ram`, with a registered output) returns data two clocks after the address. The
sim model of `singleport_ram` has the same two-clock latency. With one clock it hid a bug in
which the hardware saved each RAM as the byte at the normal path's address, repeated.

These are not saved, because they are rebuilt within a line or a frame, or are constant:
- the GA25's row scroll and row select, the object fetch, the line buffers and the scroll replay table;
- the ROM cache and the sample cache;
- the pixel and CPU dividers' phases (free-running). The sound divider stops with the pause
  and is saved: `rtl/jtframe_frac_cen.v` has a local `ss_state` / `ss_wr` port for this;
- the audio filters;
- the ROMs and the opcode table.

## Simulator

- `state.save` / `state.load` (and the GUI's state window) drive the same handshake. They write
  `states/<game>/NNN.m90state`.
- `make SAVESTATES=0` leaves those methods out of the harness.
- `make USE_AUTO_SS=0` builds the plain tv80 and jt51, whose state is then not saved.
- File layout: an 8-byte slot header, then for each chunk a 64-bit header
  `{index[63:56], width[33:32], count[31:0]}` and its data, packed. Each chunk starts on a 64-bit
  word. An all-FF word ends the stream.
- Signals for `signal.read`: `ss_state_out`, `ss_paused`, `v35_ss_parked`, `ss_read`, `ss_write`.
- Environment: `M90_STATE_TIMEOUT_TICKS`, `M90_STATE_PROGRESS_TICKS`.

## Generated auto_ss cores (Z80, YM2151)

`rtl/tv80_auto_ss.sv` and `rtl/jt51_auto_ss.sv` are copied from Arcade-IremM72. jotego's
savestate generator (`util/state_module.py` there) made them from the vendored `rtl/tv80` and
`rtl/jt51`. These directories are identical to M72's, local jt51 patches included, so the copies
match. After an update of either core, regenerate the files in M72 (its `docs/savestates.md`
has the command and the patches to carry) and copy them again. The sections' entry counts
change, which invalidates existing states.

They replace the plain cores under `USE_AUTO_SS` (`files.qip`, `sim/Makefile`).

## FPGA (Arcade-IremM90.sv)

- **OSD:** savestate slot and autoincrement, `R[43]` save, `R[44]` restore.
- **Hotkeys** (`savestate_ui`): Alt-F1 saves, F1 restores.
- **SS button** (joystick bit 14, "SS" in the MRAs): with the D-pad it picks a slot; with
  Start + D-pad it saves or loads.
- **DDR:** the ROM download has it while it runs (the core is in reset). Otherwise `ddr_mux`
  gives it to the savestate streamer while that holds `acquire`, and to the rotation
  framebuffer the rest of the time.

## Known gaps

- **FPGA hardware:** tested on a DE10 with Bomber Man: a save loads back on the MiSTer, the
  `.ss` file loads in the simulator, and the RAM sections match. Only that game and the
  attract/title screens have been tried.
- **Missed sound latch write:** a save or restore taken under the OSD pause runs the CPU to its
  next instruction boundary with the sound side paused. A sound latch write in that instruction
  is lost.
- **V35 park limits** (`CORE_NOTES.md`, work order 54): no park in STOP, under bus hold, or while
  POLL waits. The M90 games use none of these. A REP string with 4 or more prefixes, parked in
  the middle, loses the leading prefixes.
- **Version stamp not checked:** a state from another build is loaded as is.
