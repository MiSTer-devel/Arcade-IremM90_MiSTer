//============================================================================
//  Copyright (C) 2026 Martin Donlon
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <https://www.gnu.org/licenses/>.
//============================================================================

`timescale 1ns / 1ps

module ram_ss_adaptor #(
    parameter WIDTH = 8,
    parameter WIDTHAD = 10,
    parameter SS_IDX
) (
    input                     clk,

    input                     wren_in,
    input       [WIDTHAD-1:0] addr_in,
    input       [WIDTH-1:0]   data_in,

    output                    wren_out,
    output      [WIDTHAD-1:0] addr_out,
    output      [WIDTH-1:0]   data_out,

    input       [WIDTH-1:0]   q,

    ssbus_if.slave            ssbus
);

assign addr_out = ssbus.access(SS_IDX) ? ssbus.addr[WIDTHAD-1:0] : addr_in;
assign data_out = ssbus.access(SS_IDX) ? ssbus.data[WIDTH-1:0] : data_in;
assign wren_out = ssbus.access(SS_IDX) ? ssbus.write : wren_in;

wire [31:0] SIZE = 2**WIDTHAD;

// A read answers on the third clock of the access. The RAM (singleport_ram, altsyncram with
// outdata_reg_a = CLOCK0) registers the address on the first clock and the data on the
// second, so q holds the streamer's address only from then on. Between words the streamer
// drops `read` and the RAM's address goes back to addr_in, so answering any earlier returns
// the byte at the normal path's address (the parked CPU's, for work and sound RAM).
reg [1:0] read_delay;
always @(posedge clk) begin
    ssbus.setup(SS_IDX, SIZE, ((WIDTH + 7) / 8) - 1); // FIXME: this is wrong for widths > 16

    if (ssbus.access(SS_IDX)) begin
        if (ssbus.write) begin
            ssbus.write_ack(SS_IDX);
        end else if (ssbus.read) begin
            if (read_delay == 2'd2) begin
                ssbus.read_response(SS_IDX, { {64-WIDTH{1'd0}}, q });
            end else begin
                read_delay <= read_delay + 2'd1;
            end
        end
    end else begin
        read_delay <= 2'd0;
    end
end

endmodule

