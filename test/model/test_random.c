/* test_random.c - constrained-random protocol tests on the golden model.
 *
 * Every scenario draws its parameters from a seeded PRNG inside legal ranges (constrained random):
 * which engines, which pins, baud/clock divisors, data, and the host's polling pattern
 * (random gaps, so FIFOs fill and stall). Pins are checked by independent reference models,
 * never by reading model state. Like every test_*.c, this file also re-runs in lockstep against
 * the RTL (make test-rtl), so each random scenario checks the RTL clock by clock too.
 *
 *   1. UART TX -> UART RX:  random engines, divisor, output pin (uo or uio), loopback path, data
 *   2. SPI controller:      random engine, SCK half period, pins, data; reference target checks
 *   3. Link chain:          random words through E0 -> E1 -> E2 with random host timing
 *   4. Host link:           random register writes over SPI, read back over SPI, vs a shadow map
 *
 * Usage: test_random [scenarios-per-test] [first-seed]   (defaults keep `make test` fast)
 */
#include "tb.h"

static uint64_t rs;
static uint32_t rnd(void) { /* xorshift64* */
  rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
  return (uint32_t)((rs * 0x2545F4914F6CDD1Dull) >> 32);
}
static int rn(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); } /* inclusive */
static void seed(unsigned s, unsigned salt) { rs = 0x9E3779B97F4A7C15ull * (s * 7919u + salt) + 1; }

static pe_chip_t C;

/* ---------------- independent UART decoder (samples mid-bit) ---------------- */
typedef struct {
  int bitclk, state, cnt, bit, prev, n, ferr;
  uint8_t sh, out[64];
} uref_t;
static void uref_clock(uref_t *u, int line) {
  if (!u->state) {
    if (u->prev == 1 && line == 0) { u->state = 1; u->cnt = 0; u->bit = 0; }
  } else if (++u->cnt == u->bitclk / 2 + u->bit * u->bitclk) {
    if (u->bit == 0) { if (line) u->state = 0; }
    else if (u->bit <= 8) u->sh = (uint8_t)(u->sh >> 1 | line << 7);
    else { if (!line) u->ferr++; if (u->n < 64) u->out[u->n] = u->sh; u->n++; u->state = 0; }
    u->bit++;
  }
  u->prev = line;
}

/* ---------------- 1. UART ---------------- */
static int uart_scenario(unsigned s) {
  seed(s, 1);
  pe_reset(&C);
  int tx = rn(0, 2), rx = (tx + rn(1, 2)) % 3;
  int rdiv = rn(2, 12), tdiv = 4 * rdiv;               /* RX program oversamples 4x */
  int use_uio = rn(0, 1), pin = use_uio ? rn(0, 7) : rn(0, 6), lb = rn(0, 4);
  int nb = rn(4, 24), poll = rn(1, 6);                 /* host checks FIFOs every `poll` clocks */
  uint8_t msg[24], got[24];
  for (int i = 0; i < nb; i++) msg[i] = (uint8_t)rnd();
  int ok = pe_load_image(&C, tx, "build/uart_tx.img") == 0 && pe_load_image(&C, rx, "build/uart_rx.img") == 0;
  tb_cfg(&C, tx, CFG_DIV, (uint32_t)tdiv << 8);
  tb_cfg(&C, rx, CFG_DIV, (uint32_t)rdiv << 8);
  /* uo pin: loop it back to ui_in[lb] outside the chip. uio pin: the pad reads itself back. */
  pe_write(&C, (uint16_t)(PE_A_PINCFG + (use_uio ? 7 + pin : pin)), pincfg(tx, 0, 0, 0, 0, 1));
  tb_cfg(&C, rx, CFG_VPSEL, (uint32_t)(use_uio ? 8 + pin : lb));
  tb_start(&C, (uint8_t)(1u << tx | 1u << rx), 0);
  uref_t ref = {.bitclk = tdiv, .prev = 1};
  int sent = 0, n = 0;
  long limit = (long)nb * 10 * tdiv * 2 + 4000;
  for (long cyc = 0; cyc < limit && n < nb; cyc++) {
    if (cyc % poll == 0) {
      if (sent < nb && !tb_txf_full(&C, tx)) pe_write(&C, (uint16_t)(PE_A_ENG(tx) + CFG_FIFO), msg[sent++]);
      if (tb_rxf_avail(&C, rx)) got[n++] = (uint8_t)pe_read(&C, (uint16_t)(PE_A_ENG(rx) + CFG_FIFO));
    }
    int line = use_uio ? (C.uio_out >> pin & 1) : (C.uo_out >> pin & 1);
    pe_clock(&C, (uint8_t)(use_uio ? 0 : line << lb), 0xff);
    uref_clock(&ref, use_uio ? (C.uio_out >> pin & 1) : (C.uo_out >> pin & 1));
  }
  ok &= n == nb && ref.n == nb && ref.ferr == 0 && !memcmp(got, msg, (size_t)nb) && !memcmp(ref.out, msg, (size_t)nb);
  ok &= C.e[rx].irq == 0;
  if (!ok)
    printf("  uart seed %u: E%d->E%d div %d/%d %s%d lb %d nb %d poll %d: rx %d ref %d ferr %d\n", s, tx, rx, tdiv,
           rdiv, use_uio ? "uio" : "uo", pin, lb, nb, poll, n, ref.n, ref.ferr);
  return ok;
}

/* ---------------- 2. SPI controller vs a reference target ---------------- */
typedef struct {
  int psck, pcs, bit, n;
  uint8_t rx, tx, miso, next, got[64];
} stgt_t;
static void stgt_eval(stgt_t *t, int cs, int sck, int mosi) {
  if (t->pcs && !cs) { t->bit = 0; t->rx = 0; t->tx = t->next; t->miso = t->tx >> 7; }
  if (!cs) {
    if (!t->psck && sck) {
      t->rx = (uint8_t)(t->rx << 1 | mosi);
      if (++t->bit == 8) { if (t->n < 64) t->got[t->n] = t->rx; t->n++; t->next = (uint8_t)(t->rx * 3 + 1); }
    }
    if (t->psck && !sck) { t->tx <<= 1; t->miso = t->tx >> 7; }
  }
  t->psck = sck; t->pcs = cs;
}
static int spi_scenario(unsigned s) {
  seed(s, 2);
  pe_reset(&C);
  int e = rn(0, 2), half = rn(2, 10), nb = rn(2, 20), poll = rn(1, 5);
  int p_sck = rn(0, 6), p_cs, p_mosi, p_miso = rn(0, 4);
  do p_cs = rn(0, 6); while (p_cs == p_sck);
  do p_mosi = rn(0, 6); while (p_mosi == p_sck || p_mosi == p_cs);
  uint8_t msg[20], got[20];
  for (int i = 0; i < nb; i++) msg[i] = (uint8_t)rnd();
  int ok = pe_load_image(&C, e, "build/spi_ctrl_mode0.img") == 0;
  tb_cfg(&C, e, CFG_DIV, (uint32_t)half << 8);
  tb_cfg(&C, e, CFG_VPSEL, (uint32_t)p_miso);
  pe_write(&C, (uint16_t)(PE_A_PINCFG + p_sck), pincfg(e, 1, 0, 0, 0, 0));
  pe_write(&C, (uint16_t)(PE_A_PINCFG + p_cs), pincfg(e, 2, 0, 0, 0, 1));
  pe_write(&C, (uint16_t)(PE_A_PINCFG + p_mosi), pincfg(e, 0, 0, 0, 0, 0));
  tb_start(&C, (uint8_t)(1u << e), 0);
  stgt_t t = {.pcs = 1, .next = 0xA5};
  int sent = 0, n = 0, rises = 0, psck = 0, bad_period = 0;
  long last_rise = -1;
  for (long cyc = 0; cyc < (long)nb * 40 * half + 2000 && n < nb; cyc++) {
    if (cyc % poll == 0) {
      if (sent < nb && !tb_txf_full(&C, e)) pe_write(&C, (uint16_t)(PE_A_ENG(e) + CFG_FIFO), msg[sent++]);
      if (tb_rxf_avail(&C, e)) got[n++] = (uint8_t)pe_read(&C, (uint16_t)(PE_A_ENG(e) + CFG_FIFO));
    }
    pe_clock(&C, (uint8_t)(t.miso << p_miso), 0xff);
    int sck = C.uo_out >> p_sck & 1, cs = C.uo_out >> p_cs & 1, mosi = C.uo_out >> p_mosi & 1;
    if (sck && !psck) {
      if (last_rise >= 0 && t.bit > 0 && t.bit < 8 && cyc - last_rise != 2 * half) bad_period++;
      last_rise = cyc;
      rises++;
    }
    psck = sck;
    stgt_eval(&t, cs, sck, mosi);
  }
  ok &= n == nb && t.n == nb && rises == 8 * nb && !bad_period && !memcmp(t.got, msg, (size_t)nb);
  for (int i = 0; ok && i < nb; i++) ok &= got[i] == (i == 0 ? 0xA5 : (uint8_t)(msg[i - 1] * 3 + 1));
  if (!ok)
    printf("  spi seed %u: E%d half %d pins sck%d cs%d mosi%d miso%d nb %d: host %d target %d rises %d bad %d\n", s, e,
           half, p_sck, p_cs, p_mosi, p_miso, nb, n, t.n, rises, bad_period);
  return ok;
}

/* ---------------- 3. link chain E0 -> E1 -> E2 -> host ---------------- */
static int link_scenario(unsigned s) {
  seed(s, 3);
  pe_reset(&C);
  const uint32_t fwd[] = {ENC(0, 0, 0, 0, SH_PULL, 0, 0, 0), ENC(FL_JMP, 0, 0, 0, SH_PUSH, 0, 0, 0)};
  for (int e = 0; e < PE_NUM_ENGINES; e++) {
    tb_prog(&C, e, fwd, 2);
    tb_cfg(&C, e, CFG_SHIFT, shcfg(0, 32, 0, 0, 0, 0, 0, 0));
    tb_cfg(&C, e, CFG_DIV, (uint32_t)rn(1, 4) << 8 | (uint32_t)rn(0, 255)); /* random fractional tick rates */
  }
  tb_cfg(&C, 0, CFG_FIFOCFG, 2);
  tb_cfg(&C, 1, CFG_FIFOCFG, 2);
  tb_start(&C, 0x7, 0);
  int nw = rn(8, 48), pw = rn(0, 3), pr = rn(0, 3), sent = 0, got = 0, ok = 1;
  uint32_t base = rnd();
  for (long cyc = 0; cyc < 20000 && got < nw; cyc++) {
    if (sent < nw && rn(0, pw) == 0 && !tb_txf_full(&C, 0)) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, base + (uint32_t)sent++ * 0x01010101u);
    if (rn(0, pr) == 0 && tb_rxf_avail(&C, 2)) ok &= pe_read(&C, PE_A_ENG(2) + CFG_FIFO) == base + (uint32_t)got++ * 0x01010101u;
    pe_clock(&C, 0, 0xff);
  }
  ok &= got == nw;
  if (!ok) printf("  link seed %u: %d of %d words, in order %d\n", s, got, nw, ok);
  return ok;
}

/* ---------------- 4. host link: random register traffic over SPI ---------------- */
static int hostlink_scenario(unsigned s) {
  seed(s, 4);
  pe_reset(&C);
  hl_ui_base = 0;
  /* shadow of what the spec says each register holds (implemented widths only) */
  uint32_t shadow_cfg[PE_NUM_ENGINES][CFG_NREGS], shadow_pin[PE_NUM_OUTPINS];
  memset(shadow_cfg, 0, sizeof shadow_cfg);
  for (int e = 0; e < PE_NUM_ENGINES; e++)
    for (int r = 0; r < CFG_NREGS; r++) shadow_cfg[e][r] = C.e[e].cfg[r]; /* reset values */
  memset(shadow_pin, 0, sizeof shadow_pin);
  int ok = 1, nops = rn(10, 30);
  for (int k = 0; k < nops; k++) {
    int kind = rn(0, 2);
    if (kind == 0) { /* config register (FIFO port excluded) */
      int e = rn(0, 2), r = rn(0, CFG_NREGS - 1);
      if (r == CFG_FIFO) continue;
      uint32_t v = rnd();
      hl_write1(&C, (uint16_t)(PE_A_ENG(e) + r), v);
      shadow_cfg[e][r] = v & pe_cfg_mask[r];
    } else if (kind == 1) { /* pin config burst with auto-increment */
      int p0 = rn(0, PE_NUM_OUTPINS - 1), n = rn(1, PE_NUM_OUTPINS - p0);
      uint32_t w[15];
      for (int i = 0; i < n; i++) { w[i] = rnd(); shadow_pin[p0 + i] = w[i] & 0x1ff; }
      hl_write(&C, (uint16_t)(PE_A_PINCFG + p0), w, n);
    } else { /* absent engine 3, including a burst at its former FIFO port: must be ignored */
      uint32_t w[3] = {rnd(), rnd(), rnd()};
      if (rn(0, 1)) hl_write(&C, 0x0400 + CFG_FIFO, w, rn(1, 3));
      else hl_write1(&C, (uint16_t)(0x0400 + rn(0, CFG_NREGS - 1)), w[0]);
    }
  }
  for (int e = 0; e < PE_NUM_ENGINES; e++)
    for (int r = 0; r < CFG_NREGS; r++)
      if (r != CFG_FIFO && hl_read1(&C, (uint16_t)(PE_A_ENG(e) + r)) != shadow_cfg[e][r]) {
        ok = 0;
        printf("  hostlink seed %u: E%d reg %d\n", s, e, r);
      }
  uint32_t pins[15];
  hl_read(&C, PE_A_PINCFG, pins, PE_NUM_OUTPINS);
  ok &= !memcmp(pins, shadow_pin, sizeof pins);
  ok &= hl_read1(&C, 0x0400 + CFG_MATCH) == 0 && hl_read1(&C, PE_A_ID) == PE_ID_VALUE;
  if (!ok) printf("  hostlink seed %u failed\n", s);
  return ok;
}

int main(int argc, char **argv) {
  int n = argc > 1 ? atoi(argv[1]) : 12;
  unsigned first = argc > 2 ? (unsigned)atoi(argv[2]) : 1;
  struct { const char *name; int (*fn)(unsigned); } t[] = {
      {"uart (random engines, divisor, pin, loopback, data, host timing)", uart_scenario},
      {"spi controller (random engine, half period, pins, data, host timing)", spi_scenario},
      {"link chain E0->E1->E2 (random fractional tick rates, host timing)", link_scenario},
      {"host link (random register traffic over SPI vs shadow map)", hostlink_scenario},
  };
  for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) {
    int pass = 0;
    for (int i = 0; i < n; i++) pass += t[k].fn(first + (unsigned)i);
    CHECK(pass == n, "%s: %d/%d scenarios pass", t[k].name, pass, n);
    printf("random %-70s %d/%d\n", t[k].name, pass, n);
  }
  return tb_summary("random");
}
