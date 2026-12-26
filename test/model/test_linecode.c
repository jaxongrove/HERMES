/* test_linecode.c - golden-model experiments for the ISA v0.2 open questions.
 *  1. Flow: waitn, 4-way disp on LUTs, 2-level call/ret.
 *  2. 5 Mbit/s Manchester at 60 MHz (v0.5: 2-clock minimum tick): microcode RX with edge jitter
 *     of up to one RX tick (2 clocks) and TX clock offset.
 *  3. USB-LS style NRZI + bit stuffing + CRC16, checked by an independent pin-level decoder. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hermes_model.h"

static int failures;
#define CHECK(cond, ...)                                                   \
  do {                                                                     \
    if (!(cond)) {                                                         \
      failures++;                                                          \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
      printf(__VA_ARGS__);                                                 \
      printf("\n");                                                        \
    }                                                                      \
  } while (0)

static uint32_t pincfg(int eng, int role, int inv, int gate, int od, int idle) {
  return (uint32_t)eng | (uint32_t)role << 2 | (uint32_t)inv << 4 | (uint32_t)gate << 5 |
         (uint32_t)od << 6 | (uint32_t)idle << 7 | 1u << 8;
}
static int txf_full(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (12 + e)) & 1; }
static int rxf_avail(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (8 + e)) & 1; }

/* ---------------- 1. flow ---------------- */
static void test_flow(void) {
  for (int sel = 0; sel < 4; sel++) {
    pe_chip_t c;
    pe_reset(&c);
    CHECK(pe_load_image(&c, 0, "build/flow_test.img") == 0, "load flow_test");
    pe_write(&c, PE_A_ENG(0) + CFG_VPSEL, 0x210); /* VP0=ui0, VP1=ui1, VP2=ui2 */
    uint8_t ui = (uint8_t)(sel | 4);              /* p2 high: must hold at waitn */
    for (int i = 0; i < 4; i++) pe_clock(&c, ui, 0); /* let the synchronisers settle first */
    pe_write(&c, PE_A_CTRL, 0x11);                /* run + go engine 0 */
    for (int i = 0; i < 20; i++) pe_clock(&c, ui, 0);
    CHECK(!rxf_avail(&c, 0), "sel %d: passed 'wait !p2' while p2 high", sel);
    ui = (uint8_t)sel;
    for (int i = 0; i < 30; i++) pe_clock(&c, ui, 0);
    CHECK(rxf_avail(&c, 0), "sel %d: no result", sel);
    uint32_t v = pe_read(&c, PE_A_ENG(0) + CFG_FIFO);
    CHECK(v == (0xA0u + (uint32_t)sel) << 24, "sel %d: got %08x want %02x000000", sel, v, 0xA0 + sel);
  }
  printf("flow: waitn / disp / call-ret checked for 4 dispatch values\n");
}

/* ---------------- 2. Manchester 5 Mbit/s ---------------- */
static int manchester_run(int tx_frac_int, int tx_frac, int jitter, unsigned seed) {
  pe_chip_t c;
  pe_reset(&c);
  if (pe_load_image(&c, 0, "build/man5_tx.img") || pe_load_image(&c, 1, "build/man5_rx.img")) return -1;
  enum { PRE = 7, PAY = 64 };
  uint8_t frame[PRE + 1 + PAY], got[PAY];
  srand(seed);
  for (int i = 0; i < PRE; i++) frame[i] = 0x55;
  frame[PRE] = 0xD5;
  for (int i = 0; i < PAY; i++) frame[PRE + 1 + i] = (uint8_t)rand();
  int nbits = (int)sizeof frame * 8;
  pe_write(&c, PE_A_ENG(0) + CFG_DIV, (uint32_t)(tx_frac_int << 8 | tx_frac));
  pe_write(&c, PE_A_ENG(0) + CFG_R0, (uint32_t)nbits - 1);
  pe_write(&c, PE_A_ENG(1) + CFG_R0, PAY * 8);
  pe_write(&c, PE_A_PINCFG + 0, pincfg(0, 0, 0, 0, 0, 0)); /* uo_out[0] = TX, idle low */
  pe_write(&c, PE_A_CTRL, 0x3 | 0x10);
  int sent = 0, rcvd = 0;
  int line_in = 0, pending = -1, pend_val = 0, prev_tx = 0;
  for (long cyc = 0; cyc < 40000 && !c.e[1].irq; cyc++) {
    while (sent < (int)sizeof frame && !txf_full(&c, 0)) pe_write(&c, PE_A_ENG(0) + CFG_FIFO, frame[sent++]);
    while (rcvd < PAY && rxf_avail(&c, 1)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(1) + CFG_FIFO);
    pe_clock(&c, (uint8_t)line_in, 0);
    int tx = c.uo_out & 1;
    if (tx != prev_tx) { /* schedule the edge 0..jitter clocks later */
      pending = jitter ? rand() % (jitter + 1) : 0;
      pend_val = tx;
      prev_tx = tx;
    }
    if (pending == 0) { line_in = pend_val; pending = -1; }
    else if (pending > 0) pending--;
  }
  while (rcvd < PAY && rxf_avail(&c, 1)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(1) + CFG_FIFO);
  int errs = rcvd == PAY ? 0 : PAY;
  for (int i = 0; i < rcvd; i++) errs += got[i] != frame[PRE + 1 + i];
  return errs;
}

static void test_manchester(void) {
  /* Edge-arrival jitter models the sampling quantisation of an asynchronous sender.
     Row 0 is the requirement (must pass); the others measure margin and are reported only.
     A fractional TX divider adds a whole-clock step to some half-bits, i.e. one more clock of jitter. */
  struct { int i, f, j; const char *name; } cfg[] = {
      {6, 0, 2, "0..2 clk jitter"}, {6, 0, 4, "0..4 clk jitter"},
      {6, 2, 2, "0..2 jitter + TX frac div"}, {5, 254, 2, "0..2 jitter + TX frac div (fast)"}};
  for (unsigned k = 0; k < sizeof cfg / sizeof cfg[0]; k++) {
    int bad = 0;
    for (unsigned seed = 1; seed <= 50; seed++) bad += manchester_run(cfg[k].i, cfg[k].f, cfg[k].j, seed) != 0;
    printf("manchester 5M @60MHz, %-35s %2d/50 frames failed%s\n", cfg[k].name, bad, k ? " (margin probe)" : "");
    if (k == 0) CHECK(bad == 0, "manchester %s: %d frames failed", cfg[k].name, bad);
  }
}

/* ---------------- 3. USB-LS style NRZI + stuffing + CRC16 ---------------- */
static uint16_t crc16_usb(const uint8_t *d, int n) { /* reference: reflected 0x8005, init/xorout FFFF */
  uint16_t crc = 0xFFFF;
  for (int i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
  }
  return (uint16_t)~crc;
}

static void test_usb(const uint8_t *data, int n, const char *name) {
  pe_chip_t c;
  pe_reset(&c);
  CHECK(pe_load_image(&c, 0, "build/usbls_tx.img") == 0, "load usbls_tx");
  CHECK(pe_load_image(&c, 1, "build/usbls_rx.img") == 0, "load usbls_rx");
  pe_write(&c, PE_A_ENG(0) + CFG_R0, (uint32_t)(n * 8 - 2));
  pe_write(&c, PE_A_ENG(1) + CFG_R0, (uint32_t)(n * 8 + 16 - 1));
  pe_write(&c, PE_A_PINCFG + 0, pincfg(0, 0, 0, 1, 0, 1)); /* D+ = DOUT & S1, idle J(1) */
  pe_write(&c, PE_A_PINCFG + 1, pincfg(0, 0, 1, 1, 0, 0)); /* D- = !DOUT & S1, idle 0 */
  pe_write(&c, PE_A_CTRL, 0x3 | 0x10);

  /* expected on-wire bits: SYNC, data, CRC (LSB-first), stuffed, NRZI */
  uint8_t bytes[64];
  bytes[0] = 0x80;
  memcpy(bytes + 1, data, (size_t)n);
  uint16_t crc = crc16_usb(data, n);
  bytes[n + 1] = (uint8_t)crc;
  bytes[n + 2] = (uint8_t)(crc >> 8);
  int raw[1024], nr = 0, ones = 0;
  for (int i = 0; i < n + 3; i++)
    for (int b = 0; b < 8; b++) {
      int bit = (bytes[i] >> b) & 1;
      raw[nr++] = bit;
      ones = bit ? ones + 1 : 0;
      if (ones == 6 && !(i == n + 2 && b == 7)) { raw[nr++] = 0; ones = 0; } /* see WIP: trailing stuff */
    }
  int level = 1, wire[1024];
  for (int i = 0; i < nr; i++) { if (raw[i] == 0) level ^= 1; wire[i] = level; }

  uint8_t got[64];
  int rcvd = 0, sent = 0, first = -1, nsamp = 0, mism = 0, se0 = 0, se0_start = -1;
  for (long cyc = 0; cyc < 40 * 8 * 40 && !(c.e[1].irq && c.e[0].irq); cyc++) {
    while (sent < n + 1 && !txf_full(&c, 0)) pe_write(&c, PE_A_ENG(0) + CFG_FIFO, bytes[sent++]);
    while (rcvd < 64 && rxf_avail(&c, 1)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(1) + CFG_FIFO);
    pe_clock(&c, (uint8_t)(c.uo_out & 1), 0);
    int dp = c.uo_out & 1, dm = (c.uo_out >> 1) & 1;
    if (first < 0 && dp == 0 && dm == 1) first = (int)cyc;
    if (first >= 0 && cyc == first + 20 + 40 * nsamp && nsamp < nr) { /* independent mid-bit sampler */
      if (dp != wire[nsamp] || dm != !wire[nsamp]) mism++;
      nsamp++;
    }
    if (nsamp == nr && !dp && !dm) { if (se0_start < 0) se0_start = (int)cyc; se0++; }
  }
  while (rcvd < 64 && rxf_avail(&c, 1)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(1) + CFG_FIFO);
  CHECK(nsamp == nr && mism == 0, "usb %s: %d/%d wire bits wrong (sampled %d)", name, mism, nr, nsamp);
  CHECK(se0 == 80, "usb %s: SE0 lasted %d clk, want 80 (2 bit times)", name, se0);
  CHECK(se0_start == first + 40 * nr, "usb %s: EOP starts at %d, want %d", name, se0_start - first, 40 * nr);
  CHECK(rcvd == n + 3, "usb %s: RX pushed %d bytes, want %d", name, rcvd, n + 3);
  for (int i = 0; i < rcvd && i < n + 3; i++) CHECK(got[i] == bytes[i], "usb %s: RX byte %d %02x want %02x", name, i, got[i], bytes[i]);
  CHECK(c.e[1].flag == 1, "usb %s: RX CRC residue check failed", name);
  CHECK(c.e[1].cerr == 0, "usb %s: RX stuff error", name);
  printf("usb-ls %-10s %2d bytes, %3d wire bits (%d stuffed), CRC %04x: %s\n", name, n, nr, nr - 8 * (n + 3), crc,
         (mism == 0 && c.e[1].flag) ? "ok" : "BAD");
}

int main(void) {
  test_flow();
  test_manchester();
  const uint8_t a[] = {0x69, 0x00, 0x10, 0x23, 0x45, 0x67, 0x89, 0xab};
  const uint8_t b[] = {0xff, 0xff, 0xff, 0x3f, 0x80, 0xfe, 0x7f, 0x01};
  test_usb(a, 8, "mixed");
  test_usb(b, 8, "many-ones");
  if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
  printf("ALL PASS\n");
  return 0;
}
