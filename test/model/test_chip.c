/* test_chip.c - chip-level testbenches: the connections between parts.
 * Pin crossbar (every role/mode against an independent truth table), IRQ pin, input
 * synchroniser latency, VP input selection incl. uio readback, the bit-level SPI host link,
 * engine-to-engine link FIFOs and cross-engine flag timing. */
#include "tb.h"

static pe_chip_t C;

/* ======================= pin crossbar ======================= */
/* Independent statement of spec section 6 for one pin. */
static void xbar_ref(uint32_t cfg, int is_uio, int dout, int doe, int s0, int s1, int flag, int *val, int *oe) {
  if (!(cfg >> 8 & 1)) { *val = 0; *oe = 0; return; }
  int role = cfg >> 2 & 3, released = role == 0 && !doe;
  int v = role == 0 ? dout : role == 1 ? s0 : role == 2 ? s1 : flag;
  if (cfg >> 4 & 1) v = !v;
  if (cfg >> 5 & 1) v = v && s1;
  if (released) v = cfg >> 7 & 1;
  if (!is_uio) { *val = v; *oe = 1; return; }
  if (cfg >> 6 & 1) { *oe = released ? 0 : !v; *val = 0; }
  else { *oe = !released; *val = v; }
}

static void test_crossbar(void) {
  int bad = 0, total = 0;
  for (uint32_t cfg = 0; cfg < 512; cfg++) {         /* every config word (ENG 0..3) */
    for (int st = 0; st < 32; st++) {                 /* every dout/doe/s0/s1/flag combination */
      pe_reset(&C);
      int eng = cfg & 3;
      if (eng >= PE_NUM_ENGINES) { /* ENG = 3: no engine, the pin behaves as unused */
        int pu = (int)(cfg % 7), pb = (int)(cfg % 8);
        pe_write(&C, PE_A_PINCFG + pu, cfg);
        pe_write(&C, PE_A_PINCFG + 7 + pb, cfg);
        if ((C.uo_out >> pu) & 1) bad++;
        if ((C.uio_oe >> pb) & 1) bad++;
        total += 2;
        continue;
      }
      pe_engine_t *E = &C.e[eng];
      E->dout = st & 1; E->doe = st >> 1 & 1; E->s0 = st >> 2 & 1; E->s1 = st >> 3 & 1; E->flag = st >> 4 & 1;
      int pin_uo = (int)(cfg % 7), pin_uio = 7 + (int)(cfg % 8);
      pe_write(&C, PE_A_PINCFG + pin_uo, cfg);
      pe_write(&C, PE_A_PINCFG + pin_uio, cfg);
      int v, oe;
      xbar_ref(cfg, 0, E->dout, E->doe, E->s0, E->s1, E->flag, &v, &oe);
      if (((C.uo_out >> pin_uo) & 1) != v) bad++;
      xbar_ref(cfg, 1, E->dout, E->doe, E->s0, E->s1, E->flag, &v, &oe);
      int b = pin_uio - 7;
      if (((C.uio_oe >> b) & 1) != oe || (oe && ((C.uio_out >> b) & 1) != v)) bad++;
      total += 2;
    }
  }
  CHECK(bad == 0, "crossbar: %d of %d pin states differ from the spec truth table", bad, total);
  /* unconfigured pins: uo low, uio hi-Z */
  pe_reset(&C);
  CHECK(C.uo_out == 0 && C.uio_oe == 0, "reset: no pin driven");
  /* IRQ pin overrides a pin with OR of engine IRQs */
  pe_write(&C, PE_A_IRQPIN, 1u | 9u << 1); /* uio[2] */
  CHECK((C.uio_oe >> 2 & 1) == 1 && (C.uio_out >> 2 & 1) == 0, "irq pin idle low, driven");
  C.e[2].irq = 1;
  pe_write(&C, PE_A_IRQPIN, 1u | 9u << 1);
  CHECK((C.uio_out >> 2 & 1) == 1, "irq pin high when engine 2 irq");
  pe_write(&C, PE_A_IRQCLR, 4);
  CHECK((C.uio_out >> 2 & 1) == 0, "irq pin low after clear");
  pe_write(&C, PE_A_IRQPIN, 1u | 4u << 1); /* uo_out[4] */
  C.e[1].irq = 1;
  pe_write(&C, PE_A_IRQPIN, 1u | 4u << 1);
  CHECK((C.uo_out >> 4 & 1) == 1, "irq on uo_out[4]");
}

/* ======================= synchroniser latency ======================= */
static void test_sync(void) {
  /* 0: wait p0   1: fset   2: jmp 2 */
  pe_reset(&C);
  const uint32_t p[] = {ENC(FL_WAIT, CD_P0, 0, 0, 0, 0, 0, 0), ENC(0, 0, 0, 0, 0, 0, AX_FSET, 0), I_JMP(2)};
  tb_prog(&C, 0, p, 3);
  tb_run(&C, 4, 0, 0);
  tb_start(&C, 1, 0);
  tb_run(&C, 5, 0, 0);
  int k = -1;
  for (int i = 0; i < 10; i++) {
    pe_clock(&C, 1, 0); /* pad high from this edge on */
    if (C.e[0].flag && k < 0) k = i;
  }
  /* edge 0 samples the pad, edge 1 moves it to sync2, edge 2 'wait' completes (a tick: ticks
     are on even clocks after RUN with the 2-clock minimum period), edge 4 is the next tick: fset */
  CHECK(k == 4, "pad->state latency: flag set at edge %d after the pad changed, want 4", k);
}

/* ======================= VP selection & uio readback ======================= */
static void test_vpsel(void) {
  int bad = 0;
  for (int src = 0; src < 16; src++) {
    for (int lvl = 0; lvl < 2; lvl++) {
      pe_reset(&C);
      tb_cfg(&C, 0, CFG_VPSEL, (uint32_t)src << 8); /* VP2 = src */
      uint8_t ui = src < 8 ? (uint8_t)(lvl << src) : 0;
      uint8_t ext = src >= 8 ? (uint8_t)(lvl << (src - 8)) : 0;
      const uint32_t p[] = {ENC(FL_JC, CD_P0 + 2, 3, 0, 0, 0, 0, 0), ENC(0, 0, 0, 0, 0, 0, AX_FCLR, 0), I_JMP(2), ENC(0, 0, 0, 0, 0, 0, AX_FSET, 0), I_JMP(4)};
      tb_prog(&C, 0, p, 5);
      tb_run(&C, 3, ui, ext);
      tb_start(&C, 1, 0);
      tb_ticks(&C, 0, 3, ui, ext);
      if (C.e[0].flag != lvl) bad++;
    }
  }
  CHECK(bad == 0, "VPSEL: %d of 32 source/level combinations wrong", bad);
  /* open-drain uio pin pulled low by an engine reads back low even though the pull-up says 1 */
  pe_reset(&C);
  pe_write(&C, PE_A_PINCFG + 7 + 5, pincfg(1, 1, 0, 0, 1, 0)); /* uio5 = E1 S0, open drain */
  C.e[1].s0 = 0;
  pe_write(&C, PE_A_PINCFG + 7 + 5, pincfg(1, 1, 0, 0, 1, 0));
  CHECK(pe_uio_pad(&C, 0xff) == (uint8_t)~(1 << 5), "OD low readback: pad=%02x", pe_uio_pad(&C, 0xff));
  C.e[1].s0 = 1;
  pe_write(&C, PE_A_PINCFG + 7 + 5, pincfg(1, 1, 0, 0, 1, 0));
  CHECK(pe_uio_pad(&C, 0xff) == 0xff, "OD released reads pull-up");
}

/* ======================= host link ======================= */
static void test_hostlink(void) {
  pe_reset(&C);
  hl_ui_base = 0;
  CHECK(hl_read1(&C, PE_A_ID) == PE_ID_VALUE, "ID over SPI: %08x", hl_read1(&C, PE_A_ID));
  /* single write/read of a config register */
  hl_write1(&C, PE_A_ENG(2) + CFG_MATCH, 0xCAFEF00D);
  CHECK(C.e[2].cfg[CFG_MATCH] == 0xCAFEF00D, "SPI write landed");
  CHECK(hl_read1(&C, PE_A_ENG(2) + CFG_MATCH) == 0xCAFEF00D, "SPI read back");
  /* burst write with auto-increment: 16 microcode words */
  uint32_t w[16], r[16];
  for (int i = 0; i < 16; i++) w[i] = 0x01010101u * (uint32_t)i ^ 0x80000000u;
  hl_write(&C, PE_A_UC(1) + 8, w, 16);
  int ok = 1;
  for (int i = 0; i < 16; i++) ok &= C.e[1].uc[8 + i] == w[i];
  CHECK(ok, "burst microcode write with auto-increment");
  CHECK(hl_read1(&C, PE_A_UC(1) + 8) == 0, "microcode is write-only (reads 0)");
  uint32_t pc_w[15], pc_r[15];
  for (int i = 0; i < 15; i++) pc_w[i] = (0x5Au * (uint32_t)i + 3) & 0x1ff; /* 9 implemented bits */
  hl_write(&C, PE_A_PINCFG, pc_w, 15);
  hl_read(&C, PE_A_PINCFG, pc_r, 15);
  CHECK(!memcmp(pc_r, pc_w, sizeof pc_w), "burst read with auto-increment (pin config)");
  (void)r;
  /* FIFO port: burst write does not increment (4 words into TXF) */
  uint32_t f[4] = {11, 22, 33, 44};
  hl_write(&C, PE_A_ENG(0) + CFG_FIFO, f, 4);
  CHECK(C.e[0].txf.n == 4 && C.e[0].txf.d[0] == 11 && C.e[0].txf.d[3] == 44, "FIFO port burst write: n=%d", C.e[0].txf.n);
  /* FIFO read: early termination must not lose data */
  for (int i = 0; i < 3; i++) { C.e[2].rxf.d[i] = 100u + (uint32_t)i; } C.e[2].rxf.n = 3; C.e[2].rxf.rd = 0;
  CHECK(hl_read1(&C, PE_A_ENG(2) + CFG_FIFO) == 100, "FIFO read word 0");
  CHECK(C.e[2].rxf.n == 2, "one word popped, n=%d", C.e[2].rxf.n);
  uint32_t two[2];
  hl_read(&C, PE_A_ENG(2) + CFG_FIFO, two, 2);
  CHECK(two[0] == 101 && two[1] == 102 && C.e[2].rxf.n == 0, "FIFO burst read %u %u n=%d", two[0], two[1], C.e[2].rxf.n);
  /* status and control through the link */
  hl_write1(&C, PE_A_CTRL, 0x21);
  CHECK(C.run == 1 && C.go == 2, "CTRL over SPI: run=%x go=%x", C.run, C.go);
  /* frames interleaved with engine activity: CS high mid-frame aborts cleanly */
  hl_cs(&C, 0);
  hl_word(&C, 0x02, 8);
  hl_word(&C, PE_A_ENG(2) + CFG_R0, 16);
  hl_word(&C, 0x1234, 20); /* only 20 of 32 bits */
  hl_cs(&C, 1);
  CHECK(C.e[2].cfg[CFG_R0] == 0, "aborted write frame has no effect");
  CHECK(hl_read1(&C, PE_A_ENG(2) + CFG_MATCH) == 0xCAFEF00D, "link works after an aborted frame");
}

/* ======================= engine links & flags ======================= */
static void test_links(void) {
  /* E0: pull from host, push to E1 (RX_DST link). E1: pull, push to host. */
  pe_reset(&C);
  const uint32_t fwd[] = {ENC(0, 0, 0, 0, SH_PULL, 0, 0, 0), ENC(FL_JMP, 0, 0, 0, SH_PUSH, 0, 0, 0)};
  for (int e = 0; e < PE_NUM_ENGINES; e++) { tb_prog(&C, e, fwd, 2); tb_cfg(&C, e, CFG_SHIFT, shcfg(0, 32, 0, 0, 0, 0, 0, 0)); }
  tb_cfg(&C, 0, CFG_FIFOCFG, 2);
  tb_cfg(&C, 1, CFG_FIFOCFG, 2);
  /* chain 0 -> 1 -> 2 -> host */
  tb_start(&C, 0x7, 0);
  int sent = 0, got = 0, ok = 1;
  for (int i = 0; i < 2000 && got < 64; i++) {
    if (sent < 64 && !tb_txf_full(&C, 0)) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, 0xA0000000u + (uint32_t)sent++);
    if (tb_rxf_avail(&C, 2)) ok &= pe_read(&C, PE_A_ENG(2) + CFG_FIFO) == 0xA0000000u + (uint32_t)got++;
    pe_clock(&C, 0, 0);
  }
  CHECK(got == 64 && ok, "3-engine link chain delivered %d words in order (ok=%d)", got, ok);
  /* backpressure: E1 stopped, E0 fills E1's TXF then stalls */
  pe_reset(&C);
  tb_prog(&C, 0, fwd, 2);
  tb_cfg(&C, 0, CFG_SHIFT, shcfg(0, 32, 0, 0, 0, 0, 0, 0));
  tb_cfg(&C, 0, CFG_FIFOCFG, 2);
  for (int i = 0; i < 4; i++) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, (uint32_t)i);
  tb_start(&C, 1, 0);
  tb_ticks(&C, 0, 4, 0, 0);
  for (int i = 0; i < 2; i++) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, 10u + (uint32_t)i);
  tb_ticks(&C, 0, 20, 0, 0);
  CHECK(C.e[1].txf.n == 4 && C.e[0].stalls > 0 && C.e[0].txf.n == 1, "link backpressure: E1.txf=%d E0 stalls=%llu E0.txf=%d",
        C.e[1].txf.n, (unsigned long long)C.e[0].stalls, C.e[0].txf.n);
  /* ring wrap: E2 links into E0 */
  pe_reset(&C);
  tb_prog(&C, 2, fwd, 2);
  tb_cfg(&C, 2, CFG_SHIFT, shcfg(0, 32, 0, 0, 0, 0, 0, 0));
  tb_cfg(&C, 2, CFG_FIFOCFG, 2);
  pe_write(&C, PE_A_ENG(2) + CFG_FIFO, 0x77);
  tb_start(&C, 4, 0);
  tb_ticks(&C, 2, 4, 0, 0);
  CHECK(C.e[0].txf.n == 1 && C.e[0].txf.d[0] == 0x77, "E2 -> E0 ring link");
  /* engine 3 does not exist: its CTRL bits, registers and microcode are ignored */
  pe_reset(&C);
  pe_write(&C, PE_A_CTRL, 0xFF);
  CHECK(pe_read(&C, PE_A_CTRL) == 0x77, "CTRL keeps only engines 0-2: %x", pe_read(&C, PE_A_CTRL));
  pe_write(&C, PE_A_CTRL, 0);
  pe_write(&C, 0x0400 + CFG_MATCH, 0x1234);
  CHECK(pe_read(&C, 0x0400 + CFG_MATCH) == 0, "engine 3 config space reads 0");
  pe_write(&C, PE_A_PINCFG, 0x103); /* uo_out[0], EN, ENG=3 */
  CHECK(pe_read(&C, PE_A_PINCFG) == 0x103 && (C.uo_out & 1) == 0, "pin with ENG=3 stays unused");

  /* flag timing: E1 sets FLAG at its 3rd tick; E0 (fnext) and E2 (fprev) see it on the same tick */
  pe_reset(&C);
  const uint32_t setter[] = {I_NOP, I_NOP, ENC(0, 0, 0, 0, 0, 0, AX_FSET, 0), I_JMP(3)};
  const uint32_t w_next[] = {ENC(FL_WAIT, CD_FNEXT, 0, 0, 0, 0, AX_IRQ, 0), I_JMP(1)};
  const uint32_t w_prev[] = {ENC(FL_WAIT, CD_FPREV, 0, 0, 0, 0, AX_IRQ, 0), I_JMP(1)};
  tb_prog(&C, 1, setter, 4);
  tb_prog(&C, 0, w_next, 2);
  tb_prog(&C, 2, w_prev, 2);
  tb_start(&C, 0x7, 0);
  int t0 = -1, t2 = -1;
  for (int i = 0; i < 10; i++) { /* tick by tick (all three engines tick on the same clocks) */
    tb_ticks(&C, 1, 1, 0, 0);
    if (C.e[0].irq && t0 < 0) t0 = i;
    if (C.e[2].irq && t2 < 0) t2 = i;
  }
  CHECK(t0 == 3 && t2 == 3, "neighbour flag seen one tick after fset by both sides: E0 %d, E2 %d", t0, t2);
}

int main(void) {
  test_crossbar();
  test_sync();
  test_vpsel();
  test_hostlink();
  test_links();
  return tb_summary("chip");
}
