// hermes_core.v - HERMES chip core: 3 engines, link ring, pin crossbar, global registers,
// input synchronisers and the host link (docs/hermes_isa.md v0.4).
// Mirrors pe_clock()/pe_write()/pe_read()/compute_outputs() in model/hermes_model.c.
//
// Test bus (simulation / bring-up only; tied off in tt_um_hermes): while tb_frz = 1 the chip
// is frozen (engines, dividers, synchronisers and host link hold) and the clock edge performs
// only the tb_* bus operation. This is how the lockstep harness mirrors the model's
// pe_write()/pe_read(), which happen between clocks.
`default_nettype none
module hermes_core (
    input  wire        clk,
    input  wire        rst_n,
    input  wire [7:0]  ui_in,
    output wire [7:0]  uo_out,
    input  wire [7:0]  uio_in,
    output wire [7:0]  uio_out,
    output wire [7:0]  uio_oe,
    input  wire        tb_frz,
    input  wire        tb_we,
    input  wire        tb_re,       // read strobe: pops when tb_addr is a FIFO port
    input  wire [15:0] tb_addr,
    input  wire [31:0] tb_wdata,
    output wire [31:0] tb_rdata
);
  localparam [31:0] HERMES_ID = 32'h48524D05; // keep in sync with hermes_defs.vh / model
  localparam NENG = 3;                          // engines (PE_NUM_ENGINES); engine 3 is absent

  wire en = ~tb_frz;

  // ---------------- input synchronisers ----------------
  reg [15:0] sync1, sync2;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      sync1 <= 16'd0;
      sync2 <= 16'd0;
    end else if (en) begin
      sync2 <= sync1;
      sync1 <= {uio_in, ui_in};
    end
  end

  // ---------------- global registers ----------------
  reg [NENG-1:0] run, go;
  reg [4:0] irqpin;
  reg [8:0] pincfg [0:14];

  // ---------------- internal bus (host link, or test bus when frozen) ----------------
  wire [15:0] hl_addr, hl_addr_n;
  wire        hl_we, hl_pop;
  wire [31:0] hl_wdata;
  wire        miso;
  wire [31:0] bus_rdata;

  wire [15:0] bus_addr  = tb_frz ? tb_addr : hl_addr;
  wire        bus_we    = tb_frz ? tb_we : hl_we;
  wire [31:0] bus_wdata = tb_frz ? tb_wdata : hl_wdata;
  wire        bus_rpop  = tb_frz ? tb_re : hl_pop;
  assign tb_rdata = bus_rdata;

  hermes_hostlink u_hl (.clk(clk), .rst_n(rst_n), .en(en), .sck(sync2[7]), .csn(sync2[6]),
                        .mosi(sync2[5]), .bus_addr(hl_addr), .bus_addr_n(hl_addr_n),
                        .bus_rdata(bus_rdata),
                        .bus_we(hl_we), .bus_wdata(hl_wdata), .bus_pop(hl_pop), .miso(miso));

  // address decode
  wire       a_eng  = bus_addr[15:12] == 4'h0 && bus_addr[11:8] >= 4'h1 && bus_addr[11:8] <= 4'h3;
  wire [1:0] a_eidx = bus_addr[9:8] - 2'd1;                 // valid when a_eng
  wire       a_fifo = a_eng && bus_addr[7:0] == 8'h3f;
  wire       a_cfg  = a_eng && bus_addr[7:5] == 3'd0 && bus_addr[4:0] < 5'd18;
  wire       a_uc   = bus_addr[15:10] == 6'b000100 && bus_addr[9:8] != 2'd3; // 0x1000 .. 0x12ff
  wire       a_pin  = bus_addr[15:4] == 12'h001 && bus_addr[3:0] != 4'hf;

  genvar g;

  // ---------------- registered config-read address ----------------
  // The engines' config read mux is driven from registers loaded with the address the host link
  // will hold next clock, so they always equal the decode of bus_addr and reads are unchanged;
  // the address decode and its chip-wide fan-out no longer sit in front of the read mux
  // (slow-corner timing). cfg_ra_q is 31 (reads 0) unless the address is a config register, so
  // it is not a duplicate of the address flops. The test bus (tied off on silicon) decodes
  // tb_addr combinationally. lockstep.cpp checks both registers every clock.
  function cfg_hit;   // address is a config register of an engine
    input [15:0] a;
    cfg_hit = a[15:12] == 4'h0 && a[11:8] >= 4'h1 && a[11:8] <= 4'h3 && a[7:5] == 3'd0 &&
              a[4:0] < 5'd18;
  endfunction
  reg  [4:0]      cfg_ra_q;
  reg  [NENG-1:0] cfg_rs_q;
  wire [1:0]      n_eidx = hl_addr_n[9:8] - 2'd1;
  integer cq;
  always @(posedge clk or negedge rst_n)
    if (!rst_n) begin
      cfg_ra_q <= 5'd31; cfg_rs_q <= {NENG{1'b0}};
    end else begin
      cfg_ra_q <= cfg_hit(hl_addr_n) ? hl_addr_n[4:0] : 5'd31;
      for (cq = 0; cq < NENG; cq = cq + 1) cfg_rs_q[cq] <= cfg_hit(hl_addr_n) && {30'd0, n_eidx} == cq;
    end
  wire [4:0]      cfg_ra = tb_frz ? (a_cfg ? bus_addr[4:0] : 5'd31) : cfg_ra_q;
  wire [NENG-1:0] cfg_rs;
  generate
    for (g = 0; g < NENG; g = g + 1) begin : crs
      assign cfg_rs[g] = tb_frz ? (a_cfg && a_eidx == g) : cfg_rs_q[g];
    end
  endgenerate

  // ---------------- engines ----------------
  wire [31:0] e_cfg_rdata [0:NENG-1];
  wire [31:0] e_rxf_head [0:NENG-1];
  wire [2:0]  e_rxf_n [0:NENG-1];
  wire [2:0]  e_txf_n [0:NENG-1];
  wire [NENG-1:0] e_rxlink, e_flag, e_irq, e_ovf, e_dout, e_doe, e_s0, e_s1, e_lpush;
  wire [31:0] e_ldata [0:NENG-1];

  wire        w_ctrl     = bus_we && bus_addr == 16'h0001;
  wire [NENG-1:0] run_start = w_ctrl ? (bus_wdata[NENG-1:0] & ~run) : {NENG{1'b0}};
  wire        w_irqclr   = bus_we && bus_addr == 16'h0003;

  generate
    for (g = 0; g < NENG; g = g + 1) begin : eng
      localparam integer PREV = (g + NENG - 1) % NENG, NEXT = (g + 1) % NENG;
      wire sel = a_eng && a_eidx == g;
      hermes_engine u_e (
          .clk(clk), .rst_n(rst_n), .en(en), .run(run[g]), .run_start(run_start[g]), .go(go[g]),
          .pads(sync2),
          .cfg_we(bus_we && a_cfg && sel), .cfg_addr(bus_addr[4:0]), .cfg_wdata(bus_wdata),
          .cfg_raddr(cfg_ra), .cfg_rdata(e_cfg_rdata[g]),
          .uc_we(bus_we && a_uc && bus_addr[9:8] == g), .uc_addr(bus_addr[7:0]), .uc_wdata(bus_wdata),
          .txf_hpush(bus_we && a_fifo && sel && !e_rxlink[PREV] && e_txf_n[g] != 3'd4),
          .txf_hdata(bus_wdata),
          .link_in_push(e_lpush[PREV]), .prev_links(e_rxlink[PREV]), .link_in_data(e_ldata[PREV]),
          .link_out_push(e_lpush[g]), .link_out_data(e_ldata[g]),
          .next_txf_full(e_txf_n[NEXT] == 3'd4),
          .rxf_hpop(bus_rpop && a_fifo && sel), .rxf_head(e_rxf_head[g]), .rxf_n(e_rxf_n[g]),
          .txf_n(e_txf_n[g]), .rx_dst_link(e_rxlink[g]),
          .fprev(e_flag[PREV]), .fnext(e_flag[NEXT]),
          .irq_clr(w_irqclr && bus_wdata[g]), .ovf_clr(w_irqclr && bus_wdata[16 + g]),
          .flag(e_flag[g]), .irq(e_irq[g]), .ovf(e_ovf[g]),
          .dout(e_dout[g]), .doe(e_doe[g]), .s0(e_s0[g]), .s1(e_s1[g]));
    end
  endgenerate

  // ---------------- global register writes ----------------
  integer p;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      run <= {NENG{1'b0}}; go <= {NENG{1'b0}}; irqpin <= 5'd0;
      for (p = 0; p < 15; p = p + 1) pincfg[p] <= 9'd0;
    end else if (bus_we) begin
      if (bus_addr == 16'h0001) begin run <= bus_wdata[NENG-1:0]; go <= bus_wdata[4+NENG-1:4]; end
      if (bus_addr == 16'h0004) irqpin <= bus_wdata[4:0];
      if (a_pin) pincfg[bus_addr[3:0]] <= bus_wdata[8:0];
    end
  end

  // ---------------- bus read (combinational, no side effects) ----------------
  wire [31:0] status;
  generate
    for (g = 0; g < 4; g = g + 1) begin : st
      if (g < NENG) begin : present
        assign status[g]      = e_irq[g];
        assign status[4 + g]  = e_txf_n[g] == 3'd0;
        assign status[8 + g]  = e_rxf_n[g] != 3'd0;
        assign status[12 + g] = e_txf_n[g] == 3'd4;
        assign status[16 + g] = e_ovf[g];
      end else begin : absent
        assign {status[g], status[4 + g], status[8 + g], status[12 + g], status[16 + g]} = 5'd0;
      end
    end
  endgenerate
  assign status[31:20] = 12'd0;

  reg [31:0] rd;
  integer r;
  always @* begin
    rd = 32'd0;
    if (bus_addr == 16'h0000) rd = HERMES_ID;
    else if (bus_addr == 16'h0001) rd = {24'd0, {(4-NENG){1'b0}}, go, {(4-NENG){1'b0}}, run};
    else if (bus_addr == 16'h0002) rd = status;
    else if (bus_addr == 16'h0004) rd = {27'd0, irqpin};
    else if (a_pin) rd = {23'd0, pincfg[bus_addr[3:0]]};
    else if (a_fifo) rd = e_rxf_head[a_eidx];
    else begin
      for (r = 0; r < NENG; r = r + 1) if (cfg_rs[r]) rd = e_cfg_rdata[r];
    end
    // microcode is write-only (0)
  end
  assign bus_rdata = rd;

  // ---------------- pin crossbar ----------------
  wire [3:0] irq_sub = irqpin[4:1] - 4'd7;
  wire [2:0] irq_uio = irq_sub[2:0];
  wire       _unused = irq_sub[3];
  // engine signals padded to 4 entries: ENG = 3 selects no engine (the pin is unused)
  wire [3:0] x_dout = {{(4-NENG){1'b0}}, e_dout}, x_doe = {{(4-NENG){1'b0}}, e_doe};
  wire [3:0] x_s0 = {{(4-NENG){1'b0}}, e_s0}, x_s1 = {{(4-NENG){1'b0}}, e_s1};
  wire [3:0] x_flag = {{(4-NENG){1'b0}}, e_flag};
  reg [6:0] uo;
  reg [7:0] uio, oe;
  reg       v, released, o;
  reg [8:0] c;
  reg [1:0] ei;
  integer q;
  always @* begin
    uo = 7'd0; uio = 8'd0; oe = 8'd0; v = 1'b0; released = 1'b0; o = 1'b0; c = 9'd0; ei = 2'd0;
    for (q = 0; q < 15; q = q + 1) begin
      c = pincfg[q];
      ei = c[1:0];
      if (c[8] && c[1:0] < NENG) begin
        released = (c[3:2] == 2'd0) && !x_doe[ei];
        if (released) v = c[7];
        else begin
          case (c[3:2])
            2'd0: v = x_dout[ei];
            2'd1: v = x_s0[ei];
            2'd2: v = x_s1[ei];
            default: v = x_flag[ei];
          endcase
          if (c[4]) v = ~v;
          if (c[5]) v = v & x_s1[ei];
        end
        if (q < 7) uo[q] = v;
        else begin
          if (c[6]) begin o = released ? 1'b0 : ~v; v = 1'b0; end
          else o = ~released;
          uio[q - 7] = v;
          oe[q - 7]  = o;
        end
      end
    end
    if (irqpin[0]) begin
      if (irqpin[4:1] < 4'd7) uo[irqpin[3:1]] = |e_irq;
      else if (irqpin[4:1] < 4'd15) begin
        uio[irq_uio] = |e_irq;
        oe[irq_uio]  = 1'b1;
      end
    end
  end
  assign uo_out  = {miso, uo};
  assign uio_out = uio;
  assign uio_oe  = oe;
endmodule
