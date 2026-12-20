/* test_uart_spi.c - golden-model tests for the first example programs.
 *  1. UART: engine0 (uart_tx) -> uo_out[0] -> looped to ui_in[0] -> engine1 (uart_rx).
 *     An independent reference decoder checks exact bit timing on the pin.
 *  2. SPI mode 0: engine2 (spi_ctrl_mode0) against a C SPI target model.
 * Build: see Makefile. Run from the asic/ directory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hermes_model.h"

static int failures;
#define CHECK(cond, ...)                                  \
  do {                                                    \
    if (!(cond)) {                                        \
      failures++;                                         \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);         \
      printf(__VA_ARGS__);                                \
      printf("\n");                                       \
    }                                                     \
  } while (0)

/* pin config word */
static uint32_t pincfg(int eng, int role, int inv, int gate, int od, int idle) {
  return (uint32_t)eng | (uint32_t)role << 2 | (uint32_t)inv << 4 | (uint32_t)gate << 5 |
         (uint32_t)od << 6 | (uint32_t)idle << 7 | 1u << 8;
}

static int host_txf_full(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (12 + e)) & 1; }
static int host_rxf_avail(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (8 + e)) & 1; }

/* ---------------- UART reference decoder (pin-level, independent of the model) ------------- */
typedef struct {
  int bitclk, state, cnt, bit, prev;
  uint8_t sh;
  uint8_t out[256];
  int n, framing_err;
} uart_ref_t;

static void uart_ref_clock(uart_ref_t *u, int line) {
  if (u->state == 0) {
    if (u->prev == 1 && line == 0) { u->state = 1; u->cnt = 0; }
  } else {
    u->cnt++;
    /* sample at centre of bit k: start edge + bitclk/2 + k*bitclk */
    if (u->cnt == u->bitclk / 2 + u->bit * u->bitclk) {
      if (u->bit == 0) {
        if (line != 0) u->state = 0; /* glitch */
      } else if (u->bit <= 8) {
        u->sh = (uint8_t)((u->sh >> 1) | (line << 7));
      } else {
        if (line != 1) u->framing_err++;
        u->out[u->n++ & 255] = u->sh;
        u->state = 0;
        u->bit = -1;
      }
      u->bit++;
    }
  }
  if (u->state == 0) u->bit = 0;
  u->prev = line;
}

static void test_uart(void) {
  pe_chip_t c;
  pe_reset(&c);
  CHECK(pe_read(&c, PE_A_ID) == PE_ID_VALUE, "ID");
  CHECK(pe_load_image(&c, 0, "programs/uart_tx.img") == 0, "load uart_tx.img");
  CHECK(pe_load_image(&c, 1, "programs/uart_rx.img") == 0, "load uart_rx.img");
  /* engine1 VP0 = ui_in[0] (vpsel nibble 0 = 0, the default) */
  pe_write(&c, PE_A_PINCFG + 0, pincfg(0, 0, 0, 0, 0, 1)); /* uo_out[0] = E0 DOUT, idle 1 */
  pe_write(&c, PE_A_CTRL, 0x3);

  enum { NB = 64 };
  uint8_t msg[NB];
  srand(1);
  for (int i = 0; i < NB; i++) msg[i] = (uint8_t)(i < 4 ? (uint8_t[]){0x55, 0x00, 0xff, 0xa3}[i] : rand());
  uint8_t got[NB];
  int sent = 0, rcvd = 0;
  uart_ref_t ref = {.bitclk = 16, .prev = 1};
  int last_edge = -1, min_run = 1 << 30, prevline = 1;

  for (long cyc = 0; cyc < 200000 && rcvd < NB; cyc++) {
    while (sent < NB && !host_txf_full(&c, 0)) pe_write(&c, PE_A_ENG(0) + CFG_FIFO, msg[sent++]);
    while (rcvd < NB && host_rxf_avail(&c, 1)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(1) + CFG_FIFO);
    int line = c.uo_out & 1;
    pe_clock(&c, (uint8_t)line, 0); /* loopback uo_out[0] -> ui_in[0] */
    int nl = c.uo_out & 1;
    uart_ref_clock(&ref, nl);
    if (nl != prevline) {
      if (last_edge >= 0 && (int)cyc - last_edge < min_run) min_run = (int)cyc - last_edge;
      CHECK(last_edge < 0 || ((int)cyc - last_edge) % 16 == 0, "UART edge not on 16-clock bit grid (cycle %ld)", cyc);
      last_edge = (int)cyc;
      prevline = nl;
    }
  }
  CHECK(rcvd == NB, "UART RX received %d of %d bytes", rcvd, NB);
  CHECK(ref.n == NB, "reference decoder saw %d of %d bytes", ref.n, NB);
  CHECK(ref.framing_err == 0, "reference decoder framing errors: %d", ref.framing_err);
  CHECK(min_run == 16, "shortest pulse %d clocks, expected one bit = 16", min_run);
  for (int i = 0; i < NB && i < rcvd; i++) CHECK(got[i] == msg[i], "UART byte %d: got %02x want %02x", i, got[i], msg[i]);
  for (int i = 0; i < NB && i < ref.n; i++) CHECK(ref.out[i] == msg[i], "ref byte %d: got %02x want %02x", i, ref.out[i], msg[i]);
  CHECK(c.e[1].irq == 0, "unexpected UART RX framing IRQ");
  printf("uart: %d bytes, %llu cycles, E0 ticks=%llu stalls=%llu\n", rcvd, (unsigned long long)c.cycle,
         (unsigned long long)c.e[0].ticks, (unsigned long long)c.e[0].stalls);
}

/* ---------------- SPI mode-0 target model ---------------- */
typedef struct {
  int prev_sck, prev_cs, bit;
  uint8_t rx, tx, miso;
  uint8_t got[256];
  int n;
  uint8_t next_reply;
} spi_tgt_t;

static void spi_tgt_eval(spi_tgt_t *t, int cs, int sck, int mosi) {
  if (t->prev_cs && !cs) { /* select: present MSB of reply */
    t->bit = 0; t->rx = 0; t->tx = t->next_reply; t->miso = t->tx >> 7;
  }
  if (!cs) {
    if (!t->prev_sck && sck) { /* rising: sample */
      t->rx = (uint8_t)(t->rx << 1 | mosi);
      if (++t->bit == 8) { t->got[t->n++ & 255] = t->rx; t->next_reply = (uint8_t)~t->rx; }
    }
    if (t->prev_sck && !sck) { t->tx <<= 1; t->miso = t->tx >> 7; } /* falling: next bit */
  }
  t->prev_sck = sck;
  t->prev_cs = cs;
}

static void test_spi(void) {
  pe_chip_t c;
  pe_reset(&c);
  const int E = 2;
  CHECK(pe_load_image(&c, E, "programs/spi_ctrl_mode0.img") == 0, "load spi image");
  pe_write(&c, PE_A_ENG(E) + CFG_VPSEL, 1); /* VP0 = ui_in[1] = MISO */
  pe_write(&c, PE_A_PINCFG + 1, pincfg(E, 1, 0, 0, 0, 0)); /* uo_out[1] = SCK (S0) */
  pe_write(&c, PE_A_PINCFG + 2, pincfg(E, 2, 0, 0, 0, 1)); /* uo_out[2] = CSn (S1) */
  pe_write(&c, PE_A_PINCFG + 3, pincfg(E, 0, 0, 0, 0, 0)); /* uo_out[3] = MOSI */
  /* S1 resets to 0 -> CS low before program starts; set S1 via program's first issue. */
  pe_write(&c, PE_A_CTRL, 1u << E);

  enum { NB = 32 };
  uint8_t msg[NB], got[NB];
  for (int i = 0; i < NB; i++) msg[i] = (uint8_t)(i * 37 + 5);
  spi_tgt_t t = {.prev_cs = 1, .next_reply = 0x5a};
  int sent = 0, rcvd = 0, sck_rises = 0, prev_sck = 0;
  long last_rise = -1;
  int period_ok = 1;
  for (long cyc = 0; cyc < 100000 && rcvd < NB; cyc++) {
    while (sent < NB && !host_txf_full(&c, E)) pe_write(&c, PE_A_ENG(E) + CFG_FIFO, msg[sent++]);
    while (rcvd < NB && host_rxf_avail(&c, E)) got[rcvd++] = (uint8_t)pe_read(&c, PE_A_ENG(E) + CFG_FIFO);
    pe_clock(&c, (uint8_t)(t.miso << 1), 0);
    int sck = (c.uo_out >> 1) & 1, cs = (c.uo_out >> 2) & 1, mosi = (c.uo_out >> 3) & 1;
    if (sck && !prev_sck) {
      sck_rises++;
      if (last_rise >= 0 && cs == 0 && cyc - last_rise < 8 && cyc - last_rise != 8) period_ok = 0;
      last_rise = cyc;
    }
    prev_sck = sck;
    spi_tgt_eval(&t, cs, sck, mosi);
  }
  CHECK(rcvd == NB, "SPI host received %d of %d", rcvd, NB);
  CHECK(t.n == NB, "SPI target received %d of %d", t.n, NB);
  CHECK(sck_rises == 8 * NB, "SCK rising edges %d, want %d", sck_rises, 8 * NB);
  CHECK(period_ok, "SCK period within a byte is not 8 clocks");
  for (int i = 0; i < NB && i < t.n; i++) CHECK(t.got[i] == msg[i], "target byte %d: %02x want %02x", i, t.got[i], msg[i]);
  for (int i = 0; i < NB && i < rcvd; i++) {
    uint8_t want = i == 0 ? 0x5a : (uint8_t)~msg[i - 1];
    CHECK(got[i] == want, "MISO byte %d: %02x want %02x", i, got[i], want);
  }
  printf("spi: %d bytes, %llu cycles\n", rcvd, (unsigned long long)c.cycle);
}

int main(void) {
  test_uart();
  test_spi();
  if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
  printf("ALL PASS\n");
  return 0;
}
