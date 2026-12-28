// hermes_engine.v - one HERMES VLIW protocol engine (docs/hermes_isa.md v0.4).
// Mirrors engine_tick() in model/hermes_model.c; the lockstep harness checks them cycle by cycle.
`default_nettype none
module hermes_engine (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        en,          // 0 = frozen (test bus access): no state changes except bus ops
    input  wire        run,         // RUN bit for this engine (current value)
    input  wire        run_start,   // RUN 0->1 written this clock
    input  wire        go,
    input  wire [15:0] pads,        // synchronised pads: [7:0] ui_in, [15:8] uio
    // config bus
    input  wire        cfg_we,
    input  wire [4:0]  cfg_addr,    // write address
    input  wire [31:0] cfg_wdata,
    input  wire [17:0] cfg_rsel,    // one-hot read select (registered in the core); 0 = not read
    output reg  [31:0] cfg_rdata,
    // microcode write (only while stopped)
    input  wire        uc_we,
    input  wire [7:0]  uc_addr,
    input  wire [31:0] uc_wdata,
    // FIFOs
    input  wire        txf_hpush,   // host push (already qualified by the core)
    input  wire [31:0] txf_hdata,
    input  wire        link_in_push,
    input  wire        prev_links,  // previous engine's RX_DST = link: TXF data comes from it
    input  wire [31:0] link_in_data,
    output reg         link_out_push,
    output reg  [31:0] link_out_data,
    input  wire        next_txf_full,
    input  wire        rxf_hpop,
    output wire [31:0] rxf_head,
    output wire [2:0]  rxf_n,
    output wire [2:0]  txf_n,
    output wire        rx_dst_link,
    // neighbours and status
    input  wire        fprev,
    input  wire        fnext,
    input  wire        irq_clr,
    input  wire        ovf_clr,
    output reg         flag,
    output reg         irq,
    output reg         ovf,
    output reg         dout,
    output reg         doe,
    output reg         s0,
    output reg         s1
);
`include "hermes_defs.vh"

  // ---------------- configuration registers (implemented widths) ----------------
  reg [23:0] c_div;
  reg [14:0] c_shift;
  reg [10:0] c_coder;
  reg [31:0] c_crcpoly, c_crcinit, c_crcxor, c_crcres;
  reg [5:0]  c_crccfg;   // {refl, width-1}
  reg [31:0] c_match, c_mmask;
  reg [15:0] c_r0, c_r1;
  reg [30:0] c_lut0, c_lut1;
  reg [9:0]  c_lutx;
  reg [27:0] c_pccfg;
  reg        c_rxlink;
  reg [31:0] c_vpsel;

  always @* begin
    cfg_rdata =
        ({32{cfg_rsel[CFG_DIV]}} & {8'd0, c_div})
      | ({32{cfg_rsel[CFG_SHIFT]}} & {17'd0, c_shift})
      | ({32{cfg_rsel[CFG_CODER]}} & {21'd0, c_coder})
      | ({32{cfg_rsel[CFG_CRCPOLY]}} & c_crcpoly)
      | ({32{cfg_rsel[CFG_CRCINIT]}} & c_crcinit)
      | ({32{cfg_rsel[CFG_CRCXOR]}} & c_crcxor)
      | ({32{cfg_rsel[CFG_CRCRES]}} & c_crcres)
      | ({32{cfg_rsel[CFG_CRCCFG]}} & {25'd0, c_crccfg[5], 1'b0, c_crccfg[4:0]})
      | ({32{cfg_rsel[CFG_MATCH]}} & c_match)
      | ({32{cfg_rsel[CFG_MMASK]}} & c_mmask)
      | ({32{cfg_rsel[CFG_R0]}} & {16'd0, c_r0})
      | ({32{cfg_rsel[CFG_R1]}} & {16'd0, c_r1})
      | ({32{cfg_rsel[CFG_LUT0]}} & {1'b0, c_lut0})
      | ({32{cfg_rsel[CFG_LUT1]}} & {1'b0, c_lut1})
      | ({32{cfg_rsel[CFG_LUTX]}} & {22'd0, c_lutx})
      | ({32{cfg_rsel[CFG_PCCFG]}} & {4'd0, c_pccfg})
      | ({32{cfg_rsel[CFG_FIFOCFG]}} & {30'd0, c_rxlink, 1'b0})
      | ({32{cfg_rsel[CFG_VPSEL]}} & c_vpsel);
  end
  assign rx_dst_link = c_rxlink;

  // config fields
  wire       sh_lsb   = c_shift[0];
  wire [5:0] sh_w     = {1'b0, c_shift[5:1]} + 6'd1;
  wire       sh_fill  = c_shift[6];
  wire [1:0] sh_plen  = c_shift[8:7];
  wire [2:0] sh_pval  = c_shift[11:9];
  wire       sh_apull = c_shift[12];
  wire       sh_apush = c_shift[13];
  wire       sh_split = c_shift[14];
  wire [1:0] cd_mode  = c_coder[1:0];
  wire       cd_t     = c_coder[2];
  wire       cd_idle  = c_coder[3];
  wire [1:0] cd_stuff = c_coder[5:4];
  wire [7:0] cd_n     = {4'd0, c_coder[9:6]};
  wire       cd_inv   = c_coder[10];
  wire [5:0] crc_w    = {1'b0, c_crccfg[4:0]} + 6'd1;
  wire       crc_refl = c_crccfg[5];
  wire [24:0] period_raw = {1'b0, c_div[23:8], 8'd0} + {17'd0, c_div[7:0]};
  wire [24:0] period = (period_raw < 25'd512) ? 25'd512 : period_raw;   // v0.5: minimum tick 2 clocks

  function [31:0] wmask(input [5:0] w);
    wmask = (w >= 6'd32) ? 32'hFFFFFFFF : ((32'd1 << w) - 32'd1);
  endfunction

  // justify(d, w, plen, pval) - spec section 3 (mirrors justify() in the model).
  // LSB-first: [plen-1:0] = prefix, then w data bits; MSB-first: prefix bit i at SR[31-i], then
  // data MSB-first below it (data dropped if plen + w > 32). All other bits = fill.
  function [31:0] justify(input [31:0] d_in, input [5:0] w, input [1:0] plen, input [2:0] pval,
                          input lsb, input fill);
    reg [31:0] d, mpre, mdata, pre, dd;
    reg [5:0]  len, lo;
    begin
      d   = d_in & wmask(w);
      len = w + {4'd0, plen};
      if (lsb) begin
        pre     = {29'd0, pval & ~(3'b111 << plen)};
        justify = (fill ? ~wmask(len) : 32'd0) | (d << plen) | pre;
      end else begin
        mpre = ~(32'hFFFFFFFF >> plen);
        pre  = {pval[0], pval[1], pval[2], 29'd0} & mpre;
        if (len <= 6'd32) begin
          lo    = 6'd32 - len;
          mdata = wmask(w) << lo;
          dd    = d << lo;
        end else begin
          lo    = 6'd0;
          mdata = 32'd0;
          dd    = 32'd0;
        end
        justify = (fill ? ~(mpre | mdata) : 32'd0) | pre | dd;
      end
    end
  endfunction

  // ---------------- architectural state ----------------
  reg [7:0]  pc, stk0, stk1;
  reg        sp;
  reg [31:0] sr;
  reg [15:0] c0, c1;
  reg [31:0] crc;
  reg        crc_en;
  reg        nrzi_level, last, half, cerr;
  reg [7:0]  run_cnt, isc;
  reg [5:0]  orem;
  reg [1:0]  dly;
  reg [7:0]  vpprev;
  reg [24:0] acc;

  // ---------------- FIFOs ----------------
  reg         txf_pop;
  reg         rxf_push;
  reg  [31:0] rxf_pdata;
  wire [31:0] txf_head;
  hermes_fifo u_txf (.clk(clk), .rst_n(rst_n), .push(txf_hpush | link_in_push),
                     .din(prev_links ? link_in_data : txf_hdata), .pop(txf_pop),
                     .head(txf_head), .count(txf_n));
  hermes_fifo u_rxf (.clk(clk), .rst_n(rst_n), .push(rxf_push), .din(rxf_pdata),
                     .pop(rxf_hpop), .head(rxf_head), .count(rxf_n));

  // ---------------- microcode SRAM: address = next PC ----------------
  // v0.5: the SRAM word is latched into the instruction register one clock
  // after the read, and the engine executes from that register. Ticks are at
  // least 2 clocks apart (minimum DIV), so ins always holds mem[pc] on a tick,
  // and the SRAM access time is off the execute path.
  reg  [7:0]  pc_n;
  wire [31:0] ins_sram;
  reg  [31:0] ins;
  hermes_sram u_uc (.clk(clk), .we(uc_we & ~run), .addr((uc_we & ~run) ? uc_addr : pc_n),
                    .din(uc_wdata), .dout(ins_sram));
  always @(posedge clk) ins <= ins_sram;

  // ---------------- inputs / conditions ----------------
  reg [7:0] vp;
  integer k;
  always @* for (k = 0; k < 8; k = k + 1) vp[k] = pads[c_vpsel[4*k +: 4]];

  wire        rx_full = c_rxlink ? next_txf_full : (rxf_n == 3'd4);
  wire [31:0] crcmask = wmask(crc_w);
  reg  [31:0] cv_base, cv;
  reg  [3:0]  li0, li1;
  always @* begin
    cv_base = {vp ^ vpprev, vp, sr[0], sr[31], go, fnext, fprev, flag, cerr,
               ((crc ^ c_crcres) & crcmask) == 32'd0, rx_full, txf_n == 3'd0,
               ((sr ^ c_match) & c_mmask) == 32'd0, c1 == 16'd0, c0 == 16'd0, 2'b00, 1'b1};
    li0 = {cv_base[c_lutx[4:0]], cv_base[c_lut0[30:26]], cv_base[c_lut0[25:21]], cv_base[c_lut0[20:16]]};
    li1 = {cv_base[c_lutx[9:5]], cv_base[c_lut1[30:26]], cv_base[c_lut1[25:21]], cv_base[c_lut1[20:16]]};
    cv = cv_base;
    cv[1] = c_lut0[{1'b0, li0}];
    cv[2] = c_lut1[{1'b0, li1}];
  end

  wire [2:0] f_flow  = ins[31:29];
  wire [4:0] f_cond  = ins[28:24];
  wire [7:0] f_imm   = ins[23:16];
  wire [4:0] f_pin   = ins[15:11];
  wire [2:0] f_shift = ins[10:8];
  wire [2:0] f_ctr   = ins[7:5];
  wire [2:0] f_aux   = ins[4:2];
  wire [1:0] f_dly   = ins[1:0];

  wire [24:0] acc_inc = acc + 25'd256;
  reg         fhold;   // fetch clock (after a tick or RUN): no tick, see pc_n / ins above
  wire        tick = run & en & ~fhold & (acc_inc >= period);

  // ---------------- next state (one tick) ----------------
  reg [7:0]  stk0_n, stk1_n, run_cnt_n, isc_n;
  reg        sp_n, crc_en_n, nrzi_n, last_n, half_n, cerr_n, dout_n, doe_n, s0_n, s1_n, flag_n, irq_n, ovf_n;
  reg [31:0] sr_n, crc_n, match_n;
  reg [15:0] c0_n, c1_n;
  reg [5:0]  orem_n;
  reg [1:0]  dly_n;
  reg [7:0]  vpprev_n;
  reg        emitted, stall, replay, cbit, need_apull, b, rb, stuffed, drop, push_req;
  reg [7:0]  seq;

  // coder helpers operate on the *_n variables (blocking, in program order like the C model)
  task coder_emit(input x);
    begin
      case (cd_mode)
        2'd1: begin if (x == cd_t) nrzi_n = ~nrzi_n; dout_n = nrzi_n ^ cd_inv; end
        2'd2: begin dout_n = x ^ cd_inv; half_n = 1'b0; end
        default: dout_n = x ^ cd_inv;
      endcase
    end
  endtask
  task coder_tx(input bit_in, output stf);
    begin
      stf = 1'b0;
      case (cd_stuff)
        2'd1: if (cd_n != 8'd0 && run_cnt_n == cd_n) begin coder_emit(1'b0); run_cnt_n = 8'd0; stf = 1'b1; end
              else begin coder_emit(bit_in); run_cnt_n = bit_in ? run_cnt_n + 8'd1 : 8'd0; end
        2'd2: if (cd_n != 8'd0 && run_cnt_n == cd_n) begin last_n = ~last_n; coder_emit(last_n); run_cnt_n = 8'd1; stf = 1'b1; end
              else begin coder_emit(bit_in); if (bit_in == last_n) run_cnt_n = run_cnt_n + 8'd1; else begin last_n = bit_in; run_cnt_n = 8'd1; end end
        default: coder_emit(bit_in);
      endcase
    end
  endtask
  task coder_decode(input s_in, output b_out);
    reg sx;
    begin
      sx = s_in ^ cd_inv;
      if (cd_mode == 2'd1) begin b_out = (sx != nrzi_n) ? cd_t : ~cd_t; nrzi_n = sx; end
      else b_out = sx;
    end
  endtask
  task coder_destuff(input bit_in, output drp);
    begin
      drp = 1'b0;
      case (cd_stuff)
        2'd1: if (cd_n != 8'd0 && run_cnt_n == cd_n) begin if (bit_in) cerr_n = 1'b1; run_cnt_n = 8'd0; drp = 1'b1; end
              else run_cnt_n = bit_in ? run_cnt_n + 8'd1 : 8'd0;
        2'd2: if (cd_n != 8'd0 && run_cnt_n == cd_n) begin if (bit_in == last_n) cerr_n = 1'b1; last_n = bit_in; run_cnt_n = 8'd1; drp = 1'b1; end
              else if (bit_in == last_n) run_cnt_n = run_cnt_n + 8'd1; else begin last_n = bit_in; run_cnt_n = 8'd1; end
        default: ;
      endcase
    end
  endtask
  task crc_bit(input bit_in);
    reg fb;
    begin
      if (crc_en_n) begin
        if (crc_refl) begin fb = bit_in ^ crc_n[0]; crc_n = (crc_n >> 1) & crcmask; end
        else begin fb = bit_in ^ crc_n[c_crccfg[4:0]]; crc_n = (crc_n << 1) & crcmask; end
        if (fb) crc_n = crc_n ^ (c_crcpoly & crcmask);
      end
    end
  endtask
  /* verilator lint_off UNUSEDSIGNAL */
  function outbit(input [31:0] r); outbit = sh_lsb ? r[0] : r[31]; endfunction
  /* verilator lint_on UNUSEDSIGNAL */
  function [31:0] shifted(input [31:0] r, input inb); shifted = sh_lsb ? {inb, r[31:1]} : {r[30:0], inb}; endfunction
  function [31:0] extract(input [31:0] r); extract = sh_lsb ? ((sh_w == 6'd32) ? r : (r >> (6'd32 - sh_w))) : (r & wmask(sh_w)); endfunction
  // autopush after an input bit: sets push_req (data is extracted once, at the end)
  task in_done;
    begin
      isc_n = isc_n + 8'd1;
      if (sh_apush && isc_n >= {2'd0, sh_w}) begin
        if (rx_full) ovf_n = 1'b1;
        else push_req = 1'b1;
        isc_n = 8'd0;
      end
    end
  endtask

  // ---------------- shared datapath units (one instance each) ----------------
  wire is_tx = (f_shift == SH_OUT) || (f_shift == SH_XFER);
  wire is_rx = (f_shift == SH_IN) || (f_shift == SH_XFER);
  // justify units. Timing: the PULL/autopull unit depends only on registered state (TXF head
  // and config), never on the instruction word, so the SRAM -> SR path does not go through the
  // justify adder and barrel shifter. LDI folds to wiring (constant width); CRCL has its own.
  wire [31:0] ja_out = justify(txf_head, sh_w, sh_plen, sh_pval, sh_lsb, sh_fill);
  wire [5:0]  ja_len = sh_w + {4'd0, sh_plen};
  wire [31:0] jl_out = justify({24'd0, f_imm}, 6'd8, 2'd0, 3'd0, sh_lsb, sh_fill);
  wire [31:0] jc_out = justify((crc ^ c_crcxor) & crcmask, crc_w, 2'd0, 3'd0, sh_lsb, sh_fill);

  always @* begin
    pc_n = pc; stk0_n = stk0; stk1_n = stk1; sp_n = sp; sr_n = sr; c0_n = c0; c1_n = c1;
    crc_n = crc; crc_en_n = crc_en; nrzi_n = nrzi_level; last_n = last; half_n = half; cerr_n = cerr;
    run_cnt_n = run_cnt; isc_n = isc; orem_n = orem; dly_n = dly; vpprev_n = vpprev;
    dout_n = dout; doe_n = doe; s0_n = s0; s1_n = s1; flag_n = flag; irq_n = irq; ovf_n = ovf;
    match_n = c_match;
    txf_pop = 1'b0; push_req = 1'b0;
    emitted = 1'b0; stall = 1'b0; replay = 1'b0; cbit = 1'b0; need_apull = 1'b0;
    b = 1'b0; rb = 1'b0; stuffed = 1'b0; drop = 1'b0;
    seq = (c_pccfg[24] && pc == c_pccfg[23:16]) ? c_pccfg[15:8] : pc + 8'd1;

    if (tick) begin
      if (dly != 2'd0) begin
        dly_n = dly - 2'd1;
      end else begin
        // PIN field (every issue)
        if (f_pin[4]) begin s1_n = f_pin[3]; s0_n = f_pin[2]; end
        if (f_pin[1:0] == 2'd1) doe_n = 1'b1;
        else if (f_pin[1:0] == 2'd2) doe_n = 1'b0;
        cbit = cv[f_cond];
        if (f_flow == FL_WAITN) cbit = ~cbit;
        need_apull = sh_apull && is_tx && orem == 6'd0;
        stall = ((f_flow == FL_WAIT || f_flow == FL_WAITN) && !cbit) ||
                (f_shift == SH_PULL && txf_n == 3'd0) || (f_shift == SH_PUSH && rx_full) ||
                (need_apull && txf_n == 3'd0);
        if (!stall) begin
          // autopull refill (persists through a replay)
          if (need_apull) begin sr_n = ja_out; orem_n = ja_len; txf_pop = 1'b1; end
          // line coder: TX first, then RX readback (same order as the model's xfer)
          b = outbit(sr_n);
          if (is_tx) begin emitted = 1'b1; coder_tx(b, stuffed); end
          if (is_rx) coder_decode(vp[0], rb);
          if (f_shift == SH_IN) coder_destuff(rb, drop);
          replay = stuffed | drop;
          if (!replay) begin
            if (is_tx || is_rx) begin
              crc_bit((f_shift == SH_IN) ? rb : b);
              if (f_shift == SH_IN && sh_split) begin
                if (sh_lsb) sr_n[31] = rb; else sr_n[0] = rb;   // split duplex: fill, no shift
              end else
                sr_n = shifted(sr_n, (f_shift == SH_OUT) ? sh_fill : rb);
              if (is_tx && orem_n != 6'd0) orem_n = orem_n - 6'd1;
              if (is_rx) in_done;
            end
            case (f_shift)
              SH_PULL: begin sr_n = ja_out; orem_n = ja_len; txf_pop = 1'b1; end
              SH_LDI:  begin sr_n = jl_out; orem_n = 6'd8; end
              SH_CRCL: begin sr_n = jc_out; orem_n = crc_w; end
              SH_PUSH: begin push_req = 1'b1; isc_n = 8'd0; end
              default: ;
            endcase
            case (f_ctr)
              CT_DEC0:  c0_n = c0 - 16'd1;
              CT_DEC1:  c1_n = c1 - 16'd1;
              CT_DEC01: begin c0_n = c0 - 16'd1; c1_n = c1 - 16'd1; end
              CT_RLD0:  c0_n = c_r0;
              CT_RLD1:  c1_n = c_r1;
              CT_LDC0:  c0_n = {8'd0, f_imm};
              CT_LDC1:  c1_n = {8'd0, f_imm};
              default: ;
            endcase
            case (f_aux)
              AX_CRCINIT: begin crc_n = c_crcinit & crcmask; crc_en_n = 1'b1; end
              AX_CRCOFF:  crc_en_n = 1'b0;
              AX_CSYNC:   begin nrzi_n = cd_idle; run_cnt_n = 8'd0; last_n = cd_idle; half_n = 1'b1; cerr_n = 1'b0; isc_n = 8'd0; end
              AX_FSET:    flag_n = 1'b1;
              AX_FCLR:    flag_n = 1'b0;
              AX_IRQ:     irq_n = 1'b1;
              AX_MOVM:    match_n = sr_n;
              default: ;
            endcase
            case (f_flow)
              FL_JMP:  pc_n = (f_cond == 5'd0) ? f_imm : (f_imm | {6'd0, cv[2], cv[1]});
              FL_JC:   pc_n = cbit ? f_imm : seq;
              FL_JNC:  pc_n = !cbit ? f_imm : seq;
              FL_CALL: if (f_cond == 5'd0) begin
                         if (sp) stk1_n = seq; else stk0_n = seq;
                         sp_n = ~sp; pc_n = f_imm;
                       end else begin
                         sp_n = ~sp; pc_n = sp_n ? stk1 : stk0;
                       end
              default: pc_n = seq;
            endcase
          end
          dly_n = f_dly;   // issue (including a replay) keeps 1 + DLY ticks
        end
      end
      if (cd_mode == 2'd2 && !emitted && !half_n) begin dout_n = ~dout_n; half_n = 1'b1; end
      vpprev_n = vp;
    end
    if (run_start) pc_n = c_pccfg[7:0];
  end

  // Push data. Timing: computed as if the instruction issues (no stall, no replay), so it does
  // not wait for the condition / stall / replay logic. It only matters when push_req is set,
  // which implies the instruction issued, and then it equals extract(sr_n) above.
  wire        pd_apull = sh_apull && (f_shift == SH_XFER) && orem == 6'd0;
  wire [31:0] pd_sra   = pd_apull ? ja_out : sr;
  wire        pd_b     = outbit(pd_sra);
  wire        pd_lvl   = (f_shift == SH_XFER && cd_mode == 2'd1 && pd_b == cd_t) ? ~nrzi_level : nrzi_level;
  wire        pd_sx    = vp[0] ^ cd_inv;
  wire        pd_rb    = (cd_mode == 2'd1) ? ((pd_sx != pd_lvl) ? cd_t : ~cd_t) : pd_sx;
  reg  [31:0] pd_src;
  always @* begin
    if (f_shift == SH_PUSH) pd_src = sr;
    else if (f_shift == SH_IN && sh_split) begin
      pd_src = sr;
      if (sh_lsb) pd_src[31] = pd_rb; else pd_src[0] = pd_rb;
    end else pd_src = shifted(pd_sra, pd_rb);
  end
  wire [31:0] push_data = extract(pd_src);
  always @* begin
    rxf_push = push_req & ~c_rxlink;
    link_out_push = push_req & c_rxlink;
    rxf_pdata = push_data;
    link_out_data = push_data;
  end

  // ---------------- registers ----------------
  wire init_pins = run_start | (cfg_we && cfg_addr == CFG_PCCFG && !run);
  wire [2:0] pccfg_new = (cfg_we && cfg_addr == CFG_PCCFG) ? cfg_wdata[27:25] : c_pccfg[27:25];

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      c_div <= 0; c_shift <= 0; c_coder <= 0; c_crcpoly <= 0; c_crcinit <= 0; c_crcxor <= 0;
      c_crcres <= 0; c_crccfg <= 0; c_match <= 0; c_mmask <= 0; c_r0 <= 0; c_r1 <= 0;
      c_lut0 <= 0; c_lut1 <= 0; c_lutx <= 0; c_pccfg <= 0; c_rxlink <= 0; c_vpsel <= 0;
      pc <= 0; stk0 <= 0; stk1 <= 0; sp <= 0; sr <= 0; c0 <= 0; c1 <= 0; crc <= 0; crc_en <= 0;
      nrzi_level <= 0; last <= 0; half <= 1'b1; cerr <= 0; run_cnt <= 0; isc <= 0; orem <= 0;
      dly <= 0; vpprev <= 0; acc <= 0; fhold <= 1'b0;
      dout <= 0; doe <= 0; s0 <= 0; s1 <= 0; flag <= 0; irq <= 0; ovf <= 0;
    end else begin
      // engine state (only changes when ticking)
      if (tick) begin
        stk0 <= stk0_n; stk1 <= stk1_n; sp <= sp_n; sr <= sr_n; c0 <= c0_n; c1 <= c1_n;
        crc <= crc_n; crc_en <= crc_en_n; nrzi_level <= nrzi_n; last <= last_n; half <= half_n;
        cerr <= cerr_n; run_cnt <= run_cnt_n; isc <= isc_n; orem <= orem_n; dly <= dly_n;
        vpprev <= vpprev_n; dout <= dout_n; doe <= doe_n; s0 <= s0_n; s1 <= s1_n; flag <= flag_n;
        irq <= irq_n; ovf <= ovf_n;
        c_match <= match_n;
      end
      pc <= pc_n;
      if (run && en) acc <= tick ? acc_inc - period : acc_inc;
      if (run_start) fhold <= 1'b1;
      else if (run && en) fhold <= tick;
      // bus writes (after the engine, like the model's host link)
      if (cfg_we) begin
        case (cfg_addr)
          CFG_DIV:     c_div <= cfg_wdata[23:0];
          CFG_SHIFT:   c_shift <= cfg_wdata[14:0];
          CFG_CODER:   c_coder <= cfg_wdata[10:0];
          CFG_CRCPOLY: c_crcpoly <= cfg_wdata;
          CFG_CRCINIT: c_crcinit <= cfg_wdata;
          CFG_CRCXOR:  c_crcxor <= cfg_wdata;
          CFG_CRCRES:  c_crcres <= cfg_wdata;
          CFG_CRCCFG:  c_crccfg <= {cfg_wdata[6], cfg_wdata[4:0]};
          CFG_MATCH:   c_match <= cfg_wdata;
          CFG_MMASK:   c_mmask <= cfg_wdata;
          CFG_R0:      c_r0 <= cfg_wdata[15:0];
          CFG_R1:      c_r1 <= cfg_wdata[15:0];
          CFG_LUT0:    c_lut0 <= cfg_wdata[30:0];
          CFG_LUT1:    c_lut1 <= cfg_wdata[30:0];
          CFG_LUTX:    c_lutx <= cfg_wdata[9:0];
          CFG_PCCFG:   c_pccfg <= cfg_wdata[27:0];
          CFG_FIFOCFG: c_rxlink <= cfg_wdata[1];
          CFG_VPSEL:   c_vpsel <= cfg_wdata;
          default: ;
        endcase
      end
      if (irq_clr) irq <= 1'b0;
      if (ovf_clr) ovf <= 1'b0;
      if (init_pins) begin s0 <= pccfg_new[0]; s1 <= pccfg_new[1]; dout <= pccfg_new[2]; end
      if (run_start) begin
        dly <= 0; sp <= 0; orem <= 0; isc <= 0;
        nrzi_level <= c_coder[3]; run_cnt <= 0; last <= c_coder[3]; half <= 1'b1; cerr <= 0;
        acc <= period - 25'd512;   // first tick on the second clock after RUN
      end
    end
  end
endmodule
