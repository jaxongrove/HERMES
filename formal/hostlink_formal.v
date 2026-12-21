// hostlink_formal.v - formal harness for hermes_hostlink: reset in the first cycle, then free
// pin and bus inputs. Properties are in src/hermes_hostlink.v under `ifdef FORMAL.
`default_nettype none
module hostlink_formal (
    input wire        clk,
    input wire        en,
    input wire        sck,
    input wire        csn,
    input wire        mosi,
    input wire [31:0] bus_rdata
);
  reg rst_n = 1'b0;
  always @(posedge clk) rst_n <= 1'b1;
  wire [15:0] bus_addr;
  wire        bus_we, bus_pop, miso;
  wire [31:0] bus_wdata;
  hermes_hostlink dut (.clk(clk), .rst_n(rst_n), .en(en), .sck(sck), .csn(csn), .mosi(mosi),
                       .bus_addr(bus_addr), .bus_rdata(bus_rdata), .bus_we(bus_we),
                       .bus_wdata(bus_wdata), .bus_pop(bus_pop), .miso(miso));
endmodule
