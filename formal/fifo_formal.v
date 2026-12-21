// fifo_formal.v - formal harness for hermes_fifo: reset in the first cycle, then free inputs.
// The properties live in src/hermes_fifo.v under `ifdef FORMAL (Yosys has no hierarchical refs).
`default_nettype none
module fifo_formal (
    input wire        clk,
    input wire        push,
    input wire        pop,
    input wire [31:0] din
);
  reg rst_n = 1'b0;
  always @(posedge clk) rst_n <= 1'b1;
  wire [31:0] head;
  wire [2:0]  count;
  hermes_fifo dut (.clk(clk), .rst_n(rst_n), .push(push), .din(din), .pop(pop), .head(head), .count(count));
endmodule
