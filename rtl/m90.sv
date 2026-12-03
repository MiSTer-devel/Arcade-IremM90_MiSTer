//============================================================================
//  Irem M90 for MiSTer FPGA - Main module
//
//  Copyright (C) 2023 Martin Donlon
//
//  This program is free software; you can redistribute it and/or modify it
//  under the terms of the GNU General Public License as published by the Free
//  Software Foundation; either version 2 of the License, or (at your option)
//  any later version.
//
//  This program is distributed in the hope that it will be useful, but WITHOUT
//  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
//  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
//  more details.
//
//  You should have received a copy of the GNU General Public License along
//  with this program; if not, write to the Free Software Foundation, Inc.,
//  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//============================================================================

import board_pkg::*;

module m90 #(
    parameter [63:0] SS_VERSION = 64'd0
) (
    input clk_sys,
    input clk_ram,

    input reset_n,
    output ce_pix,

    input board_cfg_t board_cfg,
    
    input z80_reset_n,

    output [7:0] R,
    output [7:0] G,
    output [7:0] B,

    output HSync,
    output VSync,
    output HBlank,
    output VBlank,

    output [15:0] AUDIO_L,
    output [15:0] AUDIO_R,

    input [3:0] coin,
    input [3:0] start_buttons,
    
    input [9:0] p1_input,
    input [9:0] p2_input,
    input [9:0] p3_input,
    input [9:0] p4_input,

    input [23:0] dip_sw,

    input pause_rq,
    output cpu_paused,

    input cpu_turbo,

    output [24:0] sdr_bg_addr,
    input [63:0] sdr_bg_dout,
    output sdr_bg_req,
    input sdr_bg_rdy,
    output sdr_bg_64bit,

    output reg [24:0] sdr_cpu_addr,
    input [63:0] sdr_cpu_dout,
    output reg sdr_cpu_req,
    input sdr_cpu_rdy,

    output [24:0] sdr_sample_addr,
    input [63:0] sdr_sample_dout,
    output sdr_sample_req,
    input sdr_sample_rdy,

    input clk_bram,
    input bram_wr,
    input [7:0] bram_data,
    input [19:0] bram_addr,
    input [4:0] bram_cs,

    input ioctl_download,
    input [15:0] ioctl_index,
	input ioctl_wr,
	input [26:0] ioctl_addr,
	input [7:0] ioctl_dout,
	
    input ioctl_upload,
    output [7:0] ioctl_upload_index,
	output [7:0] ioctl_din,
	input ioctl_rd,
    output ioctl_upload_req,

    input [19:0]     hs_address,
    input [7:0]      hs_din,
    output [7:0]      hs_dout,
    input hs_write,
    input hs_read,

    input [1:0] dbg_en_layers,
    input dbg_solid_sprites,

    // savestates (docs/savestates.md)
    ddr_if.to_host ddr,
    input [1:0] ss_index,
    input ss_do_save,
    input ss_do_restore,
    output [3:0] ss_state_out
);

assign ioctl_upload_index = 8'd1;

wire [15:0] rgb_color = palram_dout;
assign R = { rgb_color[4:0], rgb_color[4:2] };
assign G = { rgb_color[9:5], rgb_color[9:7] };
assign B = { rgb_color[14:10], rgb_color[14:12] };

reg paused = 0;
assign cpu_paused = paused;

always @(posedge clk_sys) begin
    if (pause_rq & ~paused) begin
        if (vsync) begin
            paused <= 1;
        end
    end else if (~pause_rq & paused) begin
        paused <= ~vsync;
    end
end

// The OSD pause or a savestate's. Everything `paused` stopped stops for either; the hiscore
// module only uses the OSD's (cpu_paused).
reg ss_paused /* verilator public_flat_rd */ = 0;
wire sys_paused = paused | ss_paused;

// Savestate fabric and controller state (the logic is at the end of the module)
wire [9:0] beam_h, beam_v;

ssbus_if ssbus();
ssbus_if ssb[SSIDX_COUNT]();

typedef enum logic [3:0] {
    SST_IDLE         = 4'd0,
    SST_PARK         = 4'd1,
    SST_SETTLE       = 4'd2,
    SST_SAVE_WAIT    = 4'd3,
    SST_RESTORE_WAIT = 4'd4
} ss_state_t;

ss_state_t ss_state /* verilator public_flat_rd */ = SST_IDLE;
wire ss_parking = ss_state == SST_PARK;

// The V35 is held parked through the pause, so it resumes with the rest: its resume is a fixed
// 557 clocks after ss_req falls, at a save as at a restore.
wire v35_ss_req = ss_state != SST_IDLE | ss_paused;
wire v35_ss_parked /* verilator public_flat_rd */;

reg [9:0] v35_ss_addr;
reg [15:0] v35_ss_din;
reg v35_ss_we, v35_ss_rd;
wire [15:0] v35_ss_dout;
wire v35_ss_valid;
reg v35_ss_pending;

// GLOBAL section restore writes, decoded here for the blocks that own the registers
wire ss_glb_wr = ssb[SSIDX_GLOBAL].access(SSIDX_GLOBAL) & ssb[SSIDX_GLOBAL].write;
wire [2:0] ss_glb_addr = ssb[SSIDX_GLOBAL].addr[2:0];
wire [63:0] ss_glb_data = ssb[SSIDX_GLOBAL].data;


wire ce_6m;
wire ce_13m;
jtframe_frac_cen #(2) pixel_cen
(
    .clk(clk_sys),
    .cen_in(1),
    .n(10'd1),
    .m(10'd3),
    .cen({ce_6m, ce_13m}),
    .cenb(),
    .ss_state(),
    .ss_wr(1'b0),       // free-running
    .ss_din(14'd0)
);

// The V35's X1 is 16 MHz: ce_16m is its rising edge
wire ce_8m, ce_16m;
jtframe_frac_cen #(2) cpu_cen
(
    .clk(clk_sys),
    .cen_in(1),
    .n(10'd2),
    .m(10'd5),
    .cen({ce_8m, ce_16m}),
    .cenb(),
    .ss_state(),
    .ss_wr(1'b0),       // free-running
    .ss_din(14'd0)
);
wire clock = clk_sys;


wire dma_busy;

wire [15:0] cpu_mem_out;
wire [19:0] cpu_mem_addr;

wire [15:0] cpu_mem_in;

/* Global signals from schematics */
wire cpu_n_mreq, cpu_n_mstb, cpu_n_intak, cpu_n_bcyc;
wire cpu_n_ube, cpu_r_w, cpu_n_iostb;

wire IOWR = ~cpu_n_iostb & ~cpu_r_w; // IO Write
wire IORD = ~cpu_n_iostb & cpu_r_w; // IO Read
wire MWR = ~cpu_n_mreq & ~cpu_n_mstb & ~cpu_r_w; // Mem Write
wire MRD = ~cpu_n_mreq & cpu_n_iostb & cpu_r_w; // Mem Read

wire INTACK = ~cpu_n_intak;

wire [19:0] cpu_word_addr = { cpu_mem_addr[19:1], 1'b0 };
wire [15:0] cpu_rom_data;
wire [15:0] cpu_ram_dout;
wire [19:0] cpu_rom_addr;

wire cpu_rom_memrq;
wire cpu_ram_memrq;
wire ga25_memrq;
wire palram_memrq;

wire [7:0] snd_latch_dout;
wire snd_latch_rdy;

reg [15:0] deferred_ce;
wire cpu_rom_ready;


// The CPU is frozen (ce_cpu held low) while rom_cache looks up a ROM read and while a miss is
// filled. The ce_16m clocks lost are owed in deferred_ce and repaid with extra clocks between
// ce_16m ones, one owed clock per extra clock.
wire cpu_rom_read = MRD & cpu_rom_memrq;

// GA25 accesses wait on the V35's READY (the games give C0000-FFFFF READY waits in WTC). At
// /MREQ's fall the upper address bits (n_bcyc) tell whether the cycle is the GA25's, and the GA25
// holds READY low from there until it releases the cycle (ga25.sv, mem_ready).
wire cpu_ga25_cycle = ga25_memrq & ~cpu_n_bcyc;
wire ga25_mem_ready;
wire cpu_ready = ~cpu_ga25_cycle | ga25_mem_ready;

always @(posedge clk_sys) begin
    if (!reset_n) begin
        deferred_ce <= 16'd0;
    end else begin
        if (ce_16m) begin
            if (~cpu_rom_ready & ~&deferred_ce) deferred_ce <= deferred_ce + 16'd1;
        end else if (cpu_rom_ready & ~sys_paused & |deferred_ce) begin
            deferred_ce <= deferred_ce - 16'd1;
        end
        if (ss_glb_wr && ss_glb_addr == 3'd1) deferred_ce <= ss_glb_data[15:0];
    end
end

// A savestate's park runs the CPU to its next instruction boundary, also under the OSD pause
wire ce_cpu = (~sys_paused | ss_parking) & cpu_rom_ready & (ce_16m | cpu_turbo | |deferred_ce);

wire hs_access = hs_read | hs_write;
assign hs_dout = hs_address[0] ? cpu_ram_dout[15:8] : cpu_ram_dout[7:0];

// Work RAM, a byte lane each. The savestate streamer takes a lane's port while it reads or
// writes its section (the CPU is parked).
wire [14:0] cpu_ram_addr[2];
wire [7:0] cpu_ram_data[2];
wire cpu_ram_we[2];

ram_ss_adaptor #(.WIDTH(8), .WIDTHAD(15), .SS_IDX(SSIDX_WORK_RAM_L)) cpu_ram_0_ss(
    .clk(clk_sys),
    .wren_in(hs_access ? (hs_write & ~hs_address[0]) : (cpu_ram_memrq & MWR & ~cpu_mem_addr[0])),
    .addr_in(hs_access ? hs_address[15:1] : cpu_mem_addr[15:1]),
    .data_in(hs_access ? hs_din : cpu_mem_out[7:0]),
    .wren_out(cpu_ram_we[0]),
    .addr_out(cpu_ram_addr[0]),
    .data_out(cpu_ram_data[0]),
    .q(cpu_ram_dout[7:0]),
    .ssbus(ssb[SSIDX_WORK_RAM_L])
);

ram_ss_adaptor #(.WIDTH(8), .WIDTHAD(15), .SS_IDX(SSIDX_WORK_RAM_H)) cpu_ram_1_ss(
    .clk(clk_sys),
    .wren_in(hs_access ? (hs_write & hs_address[0]) : (cpu_ram_memrq & MWR & ~cpu_n_ube)),
    .addr_in(hs_access ? hs_address[15:1] : cpu_mem_addr[15:1]),
    .data_in(hs_access ? hs_din : cpu_mem_out[15:8]),
    .wren_out(cpu_ram_we[1]),
    .addr_out(cpu_ram_addr[1]),
    .data_out(cpu_ram_data[1]),
    .q(cpu_ram_dout[15:8]),
    .ssbus(ssb[SSIDX_WORK_RAM_H])
);

singleport_ram #(.widthad(15), .width(8), .name("CPU0")) cpu_ram_0(
    .clock(clk_sys),
    .address(cpu_ram_addr[0]),
    .q(cpu_ram_dout[7:0]),
    .wren(cpu_ram_we[0]),
    .data(cpu_ram_data[0])
);

singleport_ram #(.widthad(15), .width(8), .name("CPU1")) cpu_ram_1(
    .clock(clk_sys),
    .address(cpu_ram_addr[1]),
    .q(cpu_ram_dout[15:8]),
    .wren(cpu_ram_we[1]),
    .data(cpu_ram_data[1])
);

rom_cache rom_cache(
    .clk(clk_sys),
    .ce(1),
    .reset(~reset_n),

    .clk_ram(clk_ram),
    
    .sdr_addr(sdr_cpu_addr),
    .sdr_data(sdr_cpu_dout),
    .sdr_req(sdr_cpu_req),
    .sdr_rdy(sdr_cpu_rdy),

    .flush(ss_paused),
    .read(cpu_rom_read),
    .rom_word_addr(cpu_rom_addr[19:1]),
    .rom_data(cpu_rom_data),
    .rom_ready(cpu_rom_ready)
);

wire rom0_ce, rom1_ce, ram_cs2;

reg [3:0] bank_select = 4'd0;


// TODO - needs to be adjusted
wire [7:0] switches_p1 = { p1_input[4], p1_input[5], p1_input[6], p1_input[7],      p1_input[3], p1_input[2], p1_input[1], p1_input[0] };
wire [7:0] switches_p2 = { p2_input[4], p2_input[5], p2_input[6], p2_input[7],      p2_input[3], p2_input[2], p2_input[1], p2_input[0] };
wire [7:0] switches_p3 = { p3_input[4], p3_input[5], coin[2],     start_buttons[2], p3_input[3], p3_input[2], p3_input[1], p3_input[0] };
wire [7:0] switches_p4 = { p4_input[4], p4_input[5], coin[3],     start_buttons[3], p4_input[3], p4_input[2], p4_input[1], p4_input[0] };

wire [15:0] switches_p1_p2 = { ~switches_p2, ~switches_p1 };
wire [15:0] switches_p3_p4 = { ~switches_p4, ~switches_p3 };

wire [15:0] flags = { 8'h00, 1'b0, 1'b1, 1'b1 /*TEST*/, 1'b1 /*R*/, ~coin[1:0], ~start_buttons[1:0] };

wire NL = dip_sw[8];

reg sound_reset = 0;

// TODO BANK, CBLK, NL
always @(posedge clk_sys) begin
    if (~reset_n) begin
        bank_select <= 4'd0;
    end else begin
        if (IOWR && cpu_word_addr == 8'h04) bank_select <= cpu_mem_out[3:0];
        if (ss_glb_wr && ss_glb_addr == 3'd0) bank_select <= ss_glb_data[3:0];
    end
end

wire [15:0] ga25_dout, palram_dout;

// mux io and memory reads
always_comb begin
    if (INTACK) begin
        cpu_mem_in = { 8'd0, int_vector };
    end else if (MRD) begin
        if (ga25_memrq) cpu_mem_in = ga25_dout;
        else if (palram_memrq) cpu_mem_in = palram_dout;
        else if (cpu_rom_memrq) cpu_mem_in = cpu_rom_data;
        else cpu_mem_in = cpu_ram_dout;
    end else if (IORD) begin
        case ({cpu_word_addr[7:0]})
        8'h00: cpu_mem_in = switches_p1_p2;
        8'h02: cpu_mem_in = flags;
        8'h04: cpu_mem_in = ~dip_sw[15:0];
        8'h06: cpu_mem_in = switches_p3_p4;
        default: cpu_mem_in = 16'hffff;
        endcase
    end else begin
        cpu_mem_in = 16'hffff;
    end
end

wire int_req;
wire [7:0] int_vector;

V35 v35(
    .clk(clk_sys),
    .ce(ce_cpu),

    // Pins
    .n_reset(reset_n),
    .ready(cpu_ready),
    .n_poll(1),

    .n_ube(cpu_n_ube),
    .r_w(cpu_r_w),
    .n_iostb(cpu_n_iostb),
    .n_mstb(cpu_n_mstb),
    .n_mreq(cpu_n_mreq),
    .n_bcyc(cpu_n_bcyc),

    .n_intak(cpu_n_intak),
    .intreq(0),
    .nmi(0),

    .n_intp0(~vblank),
    .n_intp1(1),
    .n_intp2(1),

    .addr(cpu_mem_addr),
    .dout(cpu_mem_out),
    .din(cpu_mem_in),

    .turbo(cpu_turbo),

    .secure(board_cfg.secure),
    .secure_wr(bram_wr & bram_cs[0]),
    .secure_addr(bram_addr[7:0]),
    .secure_byte(bram_data[7:0]),

    .ss_req(v35_ss_req),
    .ss_parked(v35_ss_parked),
    .ss_addr(v35_ss_addr),
    .ss_din(v35_ss_din),
    .ss_we(v35_ss_we),
    .ss_rd(v35_ss_rd),
    .ss_dout(v35_ss_dout),
    .ss_valid(v35_ss_valid)
);

address_translator address_translator(
    .A(cpu_mem_addr),
    .board_cfg(board_cfg),
    .cpu_rom_memrq(cpu_rom_memrq),
    .cpu_ram_memrq(cpu_ram_memrq),
    .rom_addr(cpu_rom_addr),

    .ga25_memrq,
    .palram_memrq,

    .bank_select
);

wire vblank, hblank, vsync, hsync;

assign HSync = hsync;
assign HBlank = hblank;
assign VSync = vsync;
assign VBlank = vblank;

wire [10:0] ga25_color;

wire [10:0] palram_addr;
wire [15:0] palram_data;
wire palram_we;

ram_ss_adaptor #(.WIDTH(16), .WIDTHAD(11), .SS_IDX(SSIDX_PALRAM)) palram_ss(
    .clk(clk_sys),
    .wren_in(MWR & palram_memrq),
    .addr_in(palram_memrq ? cpu_mem_addr[11:1] : ga25_color),
    .data_in(cpu_mem_out),
    .wren_out(palram_we),
    .addr_out(palram_addr),
    .data_out(palram_data),
    .q(palram_dout),
    .ssbus(ssb[SSIDX_PALRAM])
);

singleport_ram #(.widthad(11), .width(16), .name("PALRAM")) palram(
    .clock(clk_sys),
    .address(palram_addr),
    .q(palram_dout),
    .wren(palram_we),
    .data(palram_data)
);



GA25 ga25(
    .clk(clk_sys),
    .clk_ram(clk_ram),

    .ce(ce_13m),
    .ce_pix(ce_pix),

    .reset(~reset_n),

    .paused(sys_paused),

    .mem_cs(ga25_memrq),
    .cpu_cycle(cpu_ga25_cycle),
    .mem_wr(MWR),
    .mem_rd(MRD),
    .io_wr(IOWR),

    .mem_ready(ga25_mem_ready),

    .addr(cpu_mem_addr),
    .cpu_din(cpu_mem_out),
    .cpu_dout(ga25_dout),
    

    .NL(NL),

    .sdr_data(sdr_bg_dout),
    .sdr_addr(sdr_bg_addr),
    .sdr_req(sdr_bg_req),
    .sdr_rdy(sdr_bg_rdy),
    .sdr_64bit(sdr_bg_64bit),

    .vblank(vblank),
    .hblank(hblank),
    .vsync(vsync),
    .hsync(hsync),

    .color_out(ga25_color),

    .hpos(beam_h),
    .vpos(beam_v),

    .dbg_en_layers(dbg_en_layers),
    .dbg_solid_sprites(dbg_solid_sprites),

    .ssbus_vram(ssb[SSIDX_VRAM]),
    .ssbus_regs(ssb[SSIDX_GA25_REGS])
);

wire [15:0] sound_sample;
sound sound(
    .clk(clk_sys),
    .reset(~reset_n),

    .paused(sys_paused),

    .m99(board_cfg.m99),

    .latch_wr(IOWR & cpu_word_addr[7:0] == 8'h00),
    .latch_din(cpu_mem_out[7:0]),
    
    .bram_addr(bram_addr),
    .bram_data(bram_data),
    .bram_wr(bram_wr),
    .bram_z80_cs(bram_cs[1]),

    .clk_ram(clk_ram),
    .sdr_sample_addr(sdr_sample_addr),
    .sdr_sample_data(sdr_sample_dout),
    .sdr_sample_req(sdr_sample_req),
    .sdr_sample_rdy(sdr_sample_rdy),
    .sample_flush(ss_paused),

    .sound_out(sound_sample),

    .ssbus_ram(ssb[SSIDX_SOUND_RAM]),
    .ssbus_regs(ssb[SSIDX_SOUND_REGS]),
    .ssbus_z80(ssb[SSIDX_Z80]),
    .ssbus_jt51(ssb[SSIDX_JT51])
);

assign AUDIO_L = sound_sample;
assign AUDIO_R = sound_sample;

///////////////////////////////////////////////////////////////////////
// Savestates
//
// The ssbus fabric from Arcade-IremM72 (rtl/savestates.sv): memory_stream, in save_state_data,
// gathers the sections into a DDR slot or scatters them back. The controller parks the V35
// (its state port, held high to ss_parked), then pauses the rest, streams, and resumes when
// the beam is back where it paused (docs/savestates.md).
///////////////////////////////////////////////////////////////////////

reg ss_write /* verilator public_flat_rd */ = 0;
reg ss_read /* verilator public_flat_rd */ = 0;
wire ss_busy;
reg [63:0] ss_restored_version /* verilator public_flat */ = 0;

ssbus_mux #(.COUNT(SSIDX_COUNT)) ssmux(
    .clk(clk_sys),
    .slave(ssbus),
    .masters(ssb)
);

save_state_data save_state_data(
    .clk(clk_sys),
    .reset(~reset_n),
    .ddr(ddr),
    .index(ss_index),
    .read_start(ss_read),
    .write_start(ss_write),
    .busy(ss_busy),
    .ssbus(ssbus)
);

assign ss_state_out = ss_state;

reg ss_restore;
reg [2:0] ss_counter;
// The pause point: the beam position. The resume is at its first clock, so the free-running
// CPU and pixel clock enables can be a clock or two from where they were against the beam.
reg [9:0] paused_v, paused_h;
wire at_pause_point = beam_v == paused_v && beam_h == paused_h;

always @(posedge clk_sys) begin
    if (~reset_n) begin
        ss_state <= SST_IDLE;
        ss_paused <= 0;
        ss_write <= 0;
        ss_read <= 0;
    end else begin
        case (ss_state)
            SST_IDLE: begin
                if (ss_do_save | ss_do_restore) begin
                    ss_restore <= ss_do_restore;
                    ss_state <= SST_PARK;
                end else if (ss_paused && at_pause_point) begin
                    ss_paused <= 0;
                end
            end

            // the V35 runs to an instruction boundary and freezes, its bus at rest
            SST_PARK: begin
                ss_counter <= 0;
                if (v35_ss_parked) begin
                    if (~ss_paused) begin
                        ss_paused <= 1;
                        paused_v <= beam_v;
                        paused_h <= beam_h;
                    end
                    ss_state <= SST_SETTLE;
                end
            end

            SST_SETTLE: begin
                ss_counter <= ss_counter + 3'd1;
                if (&ss_counter) begin
                    if (ss_restore) begin
                        ss_read <= 1;
                        ss_state <= SST_RESTORE_WAIT;
                    end else begin
                        ss_write <= 1;
                        ss_state <= SST_SAVE_WAIT;
                    end
                end
            end

            SST_SAVE_WAIT, SST_RESTORE_WAIT: begin
                if (ss_busy & (ss_write | ss_read)) begin
                    ss_write <= 0;
                    ss_read <= 0;
                end else if (~ss_busy & ~ss_write & ~ss_read) begin
                    ss_state <= SST_IDLE;
                end
            end

            default: ss_state <= SST_IDLE;
        endcase

        if (ss_glb_wr) begin
            case (ss_glb_addr)
            3'd2: paused_v <= ss_glb_data[9:0];
            3'd3: paused_h <= ss_glb_data[9:0];
            default: begin end
            endcase
        end
    end
end

// GLOBAL: the bank select, the CE debt and the pause point
always @(posedge clk_sys) begin
    ssb[SSIDX_GLOBAL].setup(SSIDX_GLOBAL, 4, 1);
    if (ssb[SSIDX_GLOBAL].access(SSIDX_GLOBAL)) begin
        if (ssb[SSIDX_GLOBAL].read) begin
            case (ssb[SSIDX_GLOBAL].addr[2:0])
            3'd0: ssb[SSIDX_GLOBAL].read_response(SSIDX_GLOBAL, {60'd0, bank_select});
            3'd1: ssb[SSIDX_GLOBAL].read_response(SSIDX_GLOBAL, {48'd0, deferred_ce});
            3'd2: ssb[SSIDX_GLOBAL].read_response(SSIDX_GLOBAL, {54'd0, paused_v});
            default: ssb[SSIDX_GLOBAL].read_response(SSIDX_GLOBAL, {54'd0, paused_h});
            endcase
        end else if (ssb[SSIDX_GLOBAL].write) begin
            ssb[SSIDX_GLOBAL].write_ack(SSIDX_GLOBAL);
        end
    end
end

// VERSION: the build stamp, round-tripped so a restore can be checked against the build
always @(posedge clk_sys) begin
    ssb[SSIDX_VERSION].setup(SSIDX_VERSION, 1, 3);
    if (ssb[SSIDX_VERSION].access(SSIDX_VERSION)) begin
        if (ssb[SSIDX_VERSION].read) begin
            ssb[SSIDX_VERSION].read_response(SSIDX_VERSION, SS_VERSION);
        end else if (ssb[SSIDX_VERSION].write) begin
            ss_restored_version <= ssb[SSIDX_VERSION].data;
            ssb[SSIDX_VERSION].write_ack(SSIDX_VERSION);
        end
    end
end

// V35: the core's state port, 118h words (000h the format, 001h-023h the shift path, 080h-0FFh
// the register RAM, 100h-117h the SFR bytes and pin keepers; the rest read 0 and ignore
// writes). A read is answered when ss_valid comes back, four clocks after ss_rd; a write is
// acked at once (a repeat while the streamer drops its request rewrites the same word).
localparam int V35_SS_WORDS = 'h118;

always @(posedge clk_sys) begin
    ssb[SSIDX_V35].setup(SSIDX_V35, V35_SS_WORDS, 1);
    v35_ss_we <= 0;
    v35_ss_rd <= 0;

    if (ssb[SSIDX_V35].access(SSIDX_V35)) begin
        if (ssb[SSIDX_V35].write) begin
            v35_ss_addr <= ssb[SSIDX_V35].addr[9:0];
            v35_ss_din <= ssb[SSIDX_V35].data[15:0];
            v35_ss_we <= 1;
            ssb[SSIDX_V35].write_ack(SSIDX_V35);
        end else if (ssb[SSIDX_V35].read) begin
            if (~v35_ss_pending) begin
                v35_ss_addr <= ssb[SSIDX_V35].addr[9:0];
                v35_ss_rd <= 1;
                v35_ss_pending <= 1;
            end else if (v35_ss_valid) begin
                ssb[SSIDX_V35].read_response(SSIDX_V35, {48'd0, v35_ss_dout});
            end
        end
    end else begin
        v35_ss_pending <= 0;
    end
end

endmodule
