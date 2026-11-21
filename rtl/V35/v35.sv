// M90 adapter for the nuBoard V35S core v2 (v35_top.sv and the files beside it, from
// https://github.com/wickerwaka/nuBoard, branch v35s-harness, fpga/v35s/core).
//
// v35_top is a pin-level model of the uPD70337 (V35 with Software Guard). This module keeps the
// port list of the core it replaced, so m90.sv uses it unchanged, and turns the V35's pins into
// that interface:
//
// - Address. The V35 multiplexes A1-A17 onto nine pins, DRAM style: A9-A17 (with A18 on the
//   A18//UBE pin) while /MREQ falls, then A1-A9 (and /UBE) from the B2 edge on, under /MSTB or
//   /IOSTB. The row is latched on /MREQ's falling edge, before the pins change to the column.
//   `addr` is only valid while a strobe is low, so n_mreq is also only asserted then. n_bcyc is
//   low for the whole cycle; addr[19:9] are valid while it is.
// - Clock. `ce` is each edge of X1 (32 MHz for M90's 16 MHz X1), passed to the core as x_rise
//   and x_fall alternately. The core's clock is X1 divided by 2, 4 or 8 per PRC (by 8 from reset
//   until the program writes PRC). Holding `ce` low freezes the core.
// - Inputs. The core reads INTP0-2, NMI, INT and N/S through its port-pin inputs. N/S low
//   (`secure`) starts the core in secure mode (PSW.MD 0), translating opcodes through the table
//   written over secure_wr while reset is held.
// - READY is pin P17. The core only waits for it once the program sets PMC1 bit 7 and the
//   cycle's WTC field to 3, as on the real part; the M90 games do this for the GA25's block.
module V35(
    input               clk,
    input               ce,
    input               n_reset,

    // A0-19
    output      [19:0]  addr,

    // Memory access signals
    output              r_w,
    output              n_ube,
    output              n_iostb,
    output              n_mreq,
    output              n_mstb,
    output              n_bcyc,

    // Bus Control
    input               ready,
    input               n_poll,

    // D0-15
    output      [15:0]  dout,
    input       [15:0]  din,

    // Interrupts
    input               intreq, // INT
    output              n_intak,

    input               n_intp0,
    input               n_intp1,
    input               n_intp2,

    input               nmi,

    // Non-hardware
    input               turbo,  // unused: m90.sv runs `ce` faster instead

    input secure,

    input secure_wr,
    input [7:0] secure_addr,
    input [7:0] secure_byte
);

reg x1 = 1'b0;
always_ff @(posedge clk) begin
    if (~n_reset) x1 <= 1'b0;
    else if (ce) x1 <= ~x1;
end
wire x_rise = ce & ~x1;
wire x_fall = ce & x1;

wire        pin_a0, pin_a19, pin_a18_ube;
wire [8:0]  pin_mux;
wire        pin_mreq_n, pin_mstb_n, pin_iostb_n, pin_rw, pin_refrq_n, pin_intak_n;
wire [31:0] pins_out;

// N/S, NMI, INTP0-2, INT/POLL; DMARQ0-1 and HLDRQ low; RxD0-1 and /CTS0-1 idle high
wire [15:0] input_levels = {
    3'b000, 4'b1111, 1'b0, 2'b00, intreq, n_intp2, n_intp1, n_intp0, ~nmi, ~secure
};

// {P2, P1, P0}: P1 carries NMI, INTP0-2 and INT as above and READY on P17
wire [23:0] pins_in = {
    8'h00,
    ready, 2'b00, intreq, n_intp2, n_intp1, n_intp0, ~nmi,
    8'hff
};

// $readmemh paths: Quartus resolves them from the project directory, the simulator runs in sim/
`ifdef VERILATOR
localparam string UROM_DIR = "../rtl/V35/";
`else
localparam string UROM_DIR = "rtl/V35/";
`endif

v35_top #(.UROM_DIR(UROM_DIR)) core(
    .clock(clk),
    .x_rise(x_rise),
    .x_fall(x_fall),
    .reset_n(n_reset),
    .ready(ready),
    .data_in(din),
    .input_levels(input_levels),
    .a0(pin_a0),
    .a19(pin_a19),
    .a18_ube(pin_a18_ube),
    .mux_address(pin_mux),
    .data_out(dout),
    .mreq_n(pin_mreq_n),
    .mstb_n(pin_mstb_n),
    .iostb_n(pin_iostb_n),
    .read_write(pin_rw),
    .refrq_n(pin_refrq_n),
    .intak_n(pin_intak_n),
    .pins_in(pins_in),
    .pins(pins_out),
    .tt_we(secure_wr),
    .tt_a(secure_addr),
    .tt_d(secure_byte)
);

reg       mreq_n_q = 1'b1;
reg [8:0] row = 9'd0;
reg       row_a0 = 1'b0, row_a18 = 1'b0, row_a19 = 1'b0;

always_ff @(posedge clk) begin
    mreq_n_q <= pin_mreq_n;
    if (~pin_mreq_n & mreq_n_q) begin
        row <= pin_mux;
        row_a0 <= pin_a0;
        row_a18 <= pin_a18_ube;
        row_a19 <= pin_a19;
    end
end

wire strobe = ~pin_mstb_n | ~pin_iostb_n;

assign addr = { row_a19, row_a18, row, pin_mux[7:0], row_a0 };
assign n_mreq = pin_mreq_n | ~strobe;
// low for the whole bus cycle (the /MREQ pin) from the clock after the row is latched, so addr's
// upper bits are already valid
assign n_bcyc = pin_mreq_n | mreq_n_q;
assign n_mstb = pin_mstb_n;
assign n_iostb = pin_iostb_n;
assign r_w = pin_rw;
assign n_ube = strobe ? pin_a18_ube : 1'b1;
assign n_intak = pin_intak_n;

wire unused = &{1'b0, n_poll, turbo, pin_refrq_n, pins_out};

endmodule
