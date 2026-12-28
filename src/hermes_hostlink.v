// hermes_hostlink.v - host link SPI target (mode 0, MSB first) on the synchronised pins.
// Mirrors hostlink_pre()/hostlink_post() in model/hermes_model.c (docs/hermes_isa.md section 7).
// Frame: cmd(8) addr(16) then 32-bit words. cmd 0x02 = write, 0x03 = read (8 dummy bits first).
// Everything is decided on start-of-clock state; bus_we / bus_pop act on the same edge.
`default_nettype none
module hermes_hostlink (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        en,         // 0 = frozen (test bus access)
    input  wire        sck,        // sync2[7]
    input  wire        csn,        // sync2[6]
    input  wire        mosi,       // sync2[5]
    output wire [15:0] bus_addr,   // current address (peek, write and pop all use it)
    output wire [15:0] bus_addr_n, // value bus_addr takes at the next edge (registered read decode)
    input  wire [31:0] bus_rdata,  // read of bus_addr (no side effects); decode registered from bus_addr_n
    output wire        bus_we,
    output wire [31:0] bus_wdata,
    output wire        bus_pop,    // commit a FIFO pop at bus_addr
    output reg         miso
);
  reg        prev_sck, prev_cs;
  reg [6:0]  nbits;                // [0,95]; 96 wraps to 64 (only n mod 32 and small n matter)
  reg [31:0] shin, shout;
  wire _unused = shin[31];
  reg [7:0]  cmd;
  reg [15:0] addr;

  wire       is_fifo = (addr[15:12] == 4'h0) && (addr[11:8] >= 4'h1) && (addr[11:8] <= 4'h3) &&
                       (addr[7:0] == 8'h3f);
  wire       active  = !csn && !prev_cs;
  wire       rise    = active && !prev_sck && sck;
  wire       fall    = active && prev_sck && !sck;
  wire [6:0] n_inc   = nbits + 7'd1;
  wire [6:0] n       = (n_inc == 7'd96) ? 7'd64 : n_inc;
  wire [31:0] shin_n = {shin[30:0], mosi};
  wire       wr_word = rise && cmd == 8'h02 && n > 7'd24 && n[4:0] == 5'd24;
  wire       rd_bit  = rise && cmd == 8'h03 && n > 7'd32;   // host just sampled bit (n-33)%32
  wire       rd_first = rd_bit && n[4:0] == 5'd1;
  wire       rd_last  = rd_bit && n[4:0] == 5'd0;

  wire       addr_ld  = rise && n == 7'd24;
  wire       addr_inc = rise && !is_fifo && (wr_word || rd_last);
  wire [15:0] addr_n  = !en ? addr : addr_ld ? shin_n[15:0] : addr_inc ? addr + 16'd1 : addr;

  assign bus_addr  = addr;
  assign bus_addr_n = addr_n;
  assign bus_we    = en && wr_word;
  assign bus_wdata = shin_n;
  assign bus_pop   = en && rd_first && is_fifo;

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      prev_sck <= 1'b0; prev_cs <= 1'b1; nbits <= 7'd0; shin <= 32'd0; shout <= 32'd0;
      cmd <= 8'd0; addr <= 16'd0; miso <= 1'b0;
    end else if (en) begin
      addr <= addr_n;
      if (csn || prev_cs) begin
        nbits <= 7'd0;
        miso  <= 1'b0;
      end else if (rise) begin
        shin  <= shin_n;
        nbits <= n;
        if (n == 7'd8) cmd <= shin_n[7:0];
      end else if (fall && cmd == 8'h03 && nbits >= 7'd32) begin
        if (nbits[4:0] == 5'd0) begin
          shout <= bus_rdata;
          miso  <= bus_rdata[31];
        end else begin
          miso  <= shout[~nbits[4:0]];
        end
      end
      prev_sck <= sck;
      prev_cs  <= csn;
    end
  end
`ifdef FORMAL
  // Formal properties (formal/run.sh): bounded frame counter, no write and pop together, bus
  // strobes only inside a frame, and a write strobe only for the write command.
  reg f_past_rst = 1'b0;
  always @(posedge clk) f_past_rst <= rst_n;
  always @* if (rst_n && f_past_rst) begin
    assert (nbits <= 7'd95);
    assert (!(bus_we && bus_pop));
    assert (!(bus_we || bus_pop) || (!csn && !prev_cs));
    assert (!bus_we || cmd == 8'h02);
    assert (!bus_pop || (cmd == 8'h03 && is_fifo));
  end
`endif
endmodule
