//============================================================================
//  Irem M90 for MiSTer FPGA - Verilator simulation top
//
//  Replaces the MiSTer emu/sys_top wrapper for simulation: instantiates the
//  m90 core and rom_loader directly, exposes the two SDRAM channels to the
//  C++ harness (SimSDRAM models the controller), and mirrors the essential
//  glue from Arcade-IremM90.sv (ch3 mux, input wiring, hiscore tie-off).
//
//  The video post-processing chain (irem_video: vshrink, rotation, scaler)
//  is MiSTer-side and not simulated; the C++ side samples the core's raw
//  RGB/blank/ce_pix outputs.
//============================================================================

import board_pkg::*;

module sim_top(
    input             clk_sys,        // 40MHz
    input             clk_ram,        // 120MHz
    input             reset,          // active high

    // video (straight off the core)
    output            ce_pixel,
    output            hsync,
    output            hblank,
    output            vsync,
    output            vblank,
    output      [7:0] red,
    output      [7:0] green,
    output      [7:0] blue,

    // inputs, active-high (as Arcade-IremM90.sv presents them to m90)
    // p*_input: {.., btn2, btn1, up, down, left, right}, MiSTer joystick order
    input       [9:0] p1_input,
    input       [9:0] p2_input,
    input       [9:0] p3_input,
    input       [9:0] p4_input,
    input       [3:0] start,
    input       [3:0] coin,
    input      [23:0] dipswitch,      // {dip_sw[2], dip_sw[1], dip_sw[0]}, raw MRA bytes

    // SDRAM ch1: background/sprite gfx, 32 or 64-bit read
    output     [24:0] sdr_bg_addr,
    input      [63:0] sdr_bg_dout,
    output            sdr_bg_req,
    input             sdr_bg_rdy,
    output            sdr_bg_64bit,

    // SDRAM ch3: cpu rom cache 64-bit reads, muxed with rom download 16-bit writes
    output     [24:0] sdr_ch3_addr,
    output     [15:0] sdr_ch3_din,
    input      [63:0] sdr_ch3_dout,
    output      [1:0] sdr_ch3_be,
    output            sdr_ch3_rnw,
    output            sdr_ch3_req,
    input             sdr_ch3_rdy,

    // DDR interface (savestate slot window, serviced by SimDDR).
    // Reserved for when the core gains savestate support; tied off unless
    // built with M90_SAVESTATES.
    output            ddr_acquire,
    output     [31:0] ddr_addr,
    output     [63:0] ddr_wdata,
    input      [63:0] ddr_rdata,
    output            ddr_read,
    output            ddr_write,
    output      [7:0] ddr_burstcnt,
    output      [7:0] ddr_byteenable,
    input             ddr_busy,
    input             ddr_read_complete,

    // savestate handshake (reserved, see above)
    input             ss_do_save,
    input             ss_do_restore,
    input       [1:0] ss_index,
    output      [3:0] ss_state_out,

    // IOCTL (index 0 = ROM stream)
    input             ioctl_download,
    input       [7:0] ioctl_index,
    input             ioctl_wr,
    input       [7:0] ioctl_dout,
    output            ioctl_wait,

    output     [15:0] audio_l,
    output     [15:0] audio_r,

    // debug/config toggles (mirrors the OSD debug page)
    input       [1:0] dbg_en_layers,
    input             dbg_solid_sprites,

    input             pause,
    output            cpu_paused
);

///////////////////////////////////////////////////////////////////////
// ROM loading (mirrors Arcade-IremM90.sv, minus the DDR download adaptor:
// the sim streams ioctl bytes straight into rom_loader)
///////////////////////////////////////////////////////////////////////

wire [19:0] bram_addr;
wire [7:0] bram_data;
wire [4:0] bram_cs;
wire bram_wr;

board_cfg_t board_cfg;

wire [24:0] sdr_rom_addr;
wire [15:0] sdr_rom_data;
wire [1:0] sdr_rom_be;
wire sdr_rom_req;

wire sdr_rom_write = ioctl_download && (ioctl_index == 0);

wire [24:0] sdr_cpu_addr;
wire sdr_cpu_req;

assign sdr_ch3_addr = sdr_rom_write ? sdr_rom_addr : sdr_cpu_addr;
assign sdr_ch3_din = sdr_rom_data;
assign sdr_ch3_be = sdr_rom_write ? sdr_rom_be : 2'b00;
assign sdr_ch3_rnw = sdr_rom_write ? 1'b0 : 1'b1;
assign sdr_ch3_req = sdr_rom_write ? sdr_rom_req : sdr_cpu_req;
wire sdr_cpu_rdy = sdr_ch3_rdy;
wire sdr_rom_rdy = sdr_ch3_rdy;

rom_loader rom_loader(
    .sys_clk(clk_sys),
    .ram_clk(clk_ram),

    .ioctl_wr(ioctl_wr && !ioctl_index),
    .ioctl_data(ioctl_dout[7:0]),

    .ioctl_wait(ioctl_wait),

    .sdr_addr(sdr_rom_addr),
    .sdr_data(sdr_rom_data),
    .sdr_be(sdr_rom_be),
    .sdr_req(sdr_rom_req),
    .sdr_rdy(sdr_rom_rdy),

    .bram_addr(bram_addr),
    .bram_data(bram_data),
    .bram_cs(bram_cs),
    .bram_wr(bram_wr),

    .board_cfg(board_cfg)
);

///////////////////////////////////////////////////////////////////////
// Savestates (not yet implemented in the core)
///////////////////////////////////////////////////////////////////////

`ifdef M90_SAVESTATES
// When the core grows ssbus/DDR savestate support, instantiate its ddr_if
// here and connect it to the ddr_* ports, as the M72 sim_top does.
`error "M90_SAVESTATES: core savestate support not wired up yet"
`else
assign ddr_acquire = 1'b0;
assign ddr_addr = 32'd0;
assign ddr_wdata = 64'd0;
assign ddr_read = 1'b0;
assign ddr_write = 1'b0;
assign ddr_burstcnt = 8'd0;
assign ddr_byteenable = 8'd0;
assign ss_state_out = 4'd0;
`endif

///////////////////////////////////////////////////////////////////////
// Core
///////////////////////////////////////////////////////////////////////

m90 m90_inst(
    .clk_sys(clk_sys),
    .clk_ram(clk_ram),
    .ce_pix(ce_pixel),
    .reset_n(~reset),
    .z80_reset_n(~reset),
    .HBlank(hblank),
    .VBlank(vblank),
    .HSync(hsync),
    .VSync(vsync),
    .R(red),
    .G(green),
    .B(blue),
    .AUDIO_L(audio_l),
    .AUDIO_R(audio_r),

    .board_cfg(board_cfg),

    .coin(coin),
    .start_buttons(start),

    .p1_input(p1_input),
    .p2_input(p2_input),
    .p3_input(p3_input),
    .p4_input(p4_input),

    .dip_sw(dipswitch),

    .sdr_bg_addr(sdr_bg_addr),
    .sdr_bg_dout(sdr_bg_dout),
    .sdr_bg_req(sdr_bg_req),
    .sdr_bg_rdy(sdr_bg_rdy),
    .sdr_bg_64bit(sdr_bg_64bit),

    .sdr_cpu_dout(sdr_ch3_dout),
    .sdr_cpu_addr(sdr_cpu_addr),
    .sdr_cpu_req(sdr_cpu_req),
    .sdr_cpu_rdy(sdr_cpu_rdy),

    .clk_bram(clk_sys),
    .bram_addr(bram_addr),
    .bram_data(bram_data),
    .bram_cs(bram_cs),
    .bram_wr(bram_wr),

    .ioctl_download(ioctl_download),
    .ioctl_index({8'd0, ioctl_index}),
    .ioctl_wr(ioctl_wr),
    .ioctl_addr(27'd0),
    .ioctl_dout(ioctl_dout),

    // nvram upload unused in sim
    .ioctl_upload(1'b0),
    .ioctl_upload_index(),
    .ioctl_din(),
    .ioctl_rd(1'b0),
    .ioctl_upload_req(),

    .pause_rq(pause),
    .cpu_paused(cpu_paused),
    .cpu_turbo(1'b0),

    // hiscore unused in sim
    .hs_address(20'd0),
    .hs_din(8'd0),
    .hs_dout(),
    .hs_write(1'b0),
    .hs_read(1'b0),

    .dbg_en_layers(dbg_en_layers),
    .dbg_solid_sprites(dbg_solid_sprites)
);

endmodule
