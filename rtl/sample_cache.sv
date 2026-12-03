//============================================================================
//  Irem M90 for MiSTer FPGA - sample ROM cache
//
//  This program is free software; you can redistribute it and/or modify it
//  under the terms of the GNU General Public License as published by the Free
//  Software Foundation; either version 2 of the License, or (at your option)
//  any later version.
//============================================================================

import board_pkg::*;

// The sample ROM (up to 256KB) lives in SDRAM (REGION_SOUND_SAMPLES) behind this cache: 16
// direct-mapped lines of 8 bytes, one SDRAM burst each. The line holding `addr` is fetched when
// it is missing, and once it is present the following line is prefetched, so a sample played
// in sequence finds its bytes already cached. `valid` is high while `data` is the byte at
// `addr`.
//
// `flush` (reset, savestates) invalidates every line and holds off new fetches, so a save and
// its restore resume with the same empty cache.
module sample_cache(
    input clk,
    input clk_ram,
    input flush,

    input [17:0] addr,
    output [7:0] data,
    output valid,

    output reg [24:0] sdr_addr,
    input [63:0] sdr_data,
    output reg sdr_req,
    input sdr_rdy
);

localparam LINES_WIDTH = 4;
localparam TAG_WIDTH = 18 - 3 - LINES_WIDTH;

reg [63:0] line_data[2**LINES_WIDTH];
reg [TAG_WIDTH-1:0] line_tag[2**LINES_WIDTH];
reg [2**LINES_WIDTH-1:0] line_valid = 0;

wire [14:0] cur_line = addr[17:3];
wire [14:0] next_line = cur_line + 15'd1;

wire [LINES_WIDTH-1:0] cur_index = cur_line[LINES_WIDTH-1:0];
wire [LINES_WIDTH-1:0] next_index = next_line[LINES_WIDTH-1:0];

wire cur_hit = line_valid[cur_index] && line_tag[cur_index] == cur_line[14:LINES_WIDTH];
wire next_hit = line_valid[next_index] && line_tag[next_index] == next_line[14:LINES_WIDTH];

wire [63:0] cur_data = line_data[cur_index];
assign data = cur_data[addr[2:0] * 8 +: 8];
assign valid = cur_hit;

reg busy = 0;
reg [14:0] fill_line;
reg read_req = 0, read_ack = 0;
reg [63:0] fill_data;

always_ff @(posedge clk) begin
    if (flush) begin
        line_valid <= 0;
        if (busy && read_req == read_ack) busy <= 0;
    end else if (busy) begin
        if (read_req == read_ack) begin
            line_data[fill_line[LINES_WIDTH-1:0]] <= fill_data;
            line_tag[fill_line[LINES_WIDTH-1:0]] <= fill_line[14:LINES_WIDTH];
            line_valid[fill_line[LINES_WIDTH-1:0]] <= 1;
            busy <= 0;
        end
    end else if (~cur_hit | ~next_hit) begin
        fill_line <= cur_hit ? next_line : cur_line;
        sdr_addr <= REGION_SOUND_SAMPLES.base_addr + { 7'd0, cur_hit ? next_line : cur_line, 3'b000 };
        read_req <= ~read_req;
        busy <= 1;
    end
end

// clk_ram is a 3x multiple of clk, from the same PLL
reg read_req_prev = 0;
always_ff @(posedge clk_ram) begin
    sdr_req <= 0;
    read_req_prev <= read_req;

    if (sdr_rdy) begin
        fill_data <= sdr_data;
        read_ack <= read_req;
    end

    if (read_req != read_req_prev) sdr_req <= 1;
end

endmodule
