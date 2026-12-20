/* test_system.c - system-level testbenches: whole-chip scenarios.
 *  1. SPI target program vs an independent C SPI controller (multi-byte frames, abort, empty TX)
 *  2. Host-link-only boot: everything loaded and driven through the bit-level SPI host link
 *  3. Protocol bridge: UART RX engine -> link FIFO -> SPI controller engine, no host in the path
 *  4. All four engines running three protocols in both roles at the same time */
#include "tb.h"

static pe_chip_t C;

/* ---------------- device models ---------------- */
typedef struct { /* UART transmitter: 8N1, BIT clocks per bit */
  uint8_t q[256]; int n, idx, bit, t, line, active, bitclk;
} uart_tx_t;
static void uart_tx_clock(uart_tx_t *u) {
  if (!u->active) {
    u->line = 1;
    if (u->idx < u->n) { u->active = 1; u->bit = 0; u->t = 0; }
    else return;
  }
  int b = u->bit == 0 ? 0 : u->bit <= 8 ? (u->q[u->idx] >> (u->bit - 1) & 1) : 1;
  u->line = b;
  if (++u->t == u->bitclk) { u->t = 0; if (++u->bit == 10) { u->active = 0; u->idx++; } }
}

typedef struct { /* UART receiver reference (samples mid-bit) */
  int bitclk, st, cnt, bit, prev; uint8_t sh; uint8_t out[256]; int n;
} uart_rx_t;
static void uart_rx_clock(uart_rx_t *u, int line) {
  if (!u->st) { if (u->prev && !line) { u->st = 1; u->cnt = 0; u->bit = 0; } }
  else if (++u->cnt == u->bitclk / 2 + u->bit * u->bitclk) {
    if (u->bit >= 1 && u->bit <= 8) u->sh = (uint8_t)(u->sh >> 1 | line << 7);
    if (u->bit == 9) { u->out[u->n++] = u->sh; u->st = 0; }
    u->bit++;
  }
  u->prev = line;
}

typedef struct { /* SPI mode-0 target: replies with ~(previous byte) */
  int psck, pcs, bit; uint8_t rx, tx, miso, reply; uint8_t got[256]; int n;
} spi_tgt_t;
static void spi_tgt_clock(spi_tgt_t *t, int cs, int sck, int mosi) {
  if (t->pcs && !cs) { t->bit = 0; t->tx = t->reply; t->miso = t->tx >> 7; }
  if (!cs) {
    if (!t->psck && sck) { t->rx = (uint8_t)(t->rx << 1 | mosi); if (++t->bit == 8) { t->got[t->n++] = t->rx; t->reply = (uint8_t)~t->rx; t->bit = 0; } }
    if (t->psck && !sck) { t->tx = (uint8_t)(t->tx << 1); if (t->bit == 0) t->tx = t->reply; t->miso = t->tx >> 7; }
  }
  t->psck = sck; t->pcs = cs;
}

typedef struct { /* SPI mode-0 controller: frames of bytes, H clocks per half period */
  uint8_t tx[64]; int frame_len[8]; int nframes, frame, idx, inframe, bit, phase, t, H, abort_bits;
  int cs, sck, mosi; uint8_t rxcur, rx[64]; int nrx, done;
} spi_ctl_t;
static void spi_ctl_clock(spi_ctl_t *m, int miso) {
  if (m->done) return;
  m->t++;
  switch (m->phase) {
  case 0: if (m->t >= 4 * m->H) { m->cs = 0; m->phase = 1; m->t = 0; m->inframe = 0; } break;
  case 1: if (m->t >= 2 * m->H) { m->bit = 0; m->mosi = m->tx[m->idx] >> 7 & 1; m->phase = 2; m->t = 0; } break;
  case 2: if (m->t >= m->H) { m->sck = 1; m->rxcur = (uint8_t)(m->rxcur << 1 | miso); m->phase = 3; m->t = 0; } break;
  case 3:
    if (m->t >= m->H) {
      m->sck = 0; m->t = 0; m->bit++;
      int last_frame = m->frame == m->nframes - 1;
      if (last_frame && m->abort_bits && m->bit == m->abort_bits) { m->phase = 4; break; }
      if (m->bit == 8) {
        m->rx[m->nrx++] = m->rxcur; m->idx++; m->inframe++;
        if (m->inframe == m->frame_len[m->frame]) m->phase = 4;
        else m->phase = 1;
      } else { m->mosi = m->tx[m->idx] >> (7 - m->bit) & 1; m->phase = 2; }
    }
    break;
  case 4: if (m->t >= m->H) { m->cs = 1; m->t = 0; if (++m->frame == m->nframes) m->done = 1; else m->phase = 0; } break;
  }
}

/* ======================= 1. SPI target ======================= */
static spi_ctl_t SC;
static void hook_spi_target(pe_chip_t *c, uint8_t *ui, uint8_t *x) {
  (void)x;
  spi_ctl_clock(&SC, c->uo_out >> 4 & 1);
  *ui = (uint8_t)((*ui & ~0x1c) | SC.mosi << 2 | SC.sck << 3 | SC.cs << 4);
}
static void setup_spi_target(int e) {
  CHECK(pe_load_image(&C, e, "build/spi_target_mode0.img") == 0, "load spi target");
  tb_cfg(&C, e, CFG_VPSEL, 2u | 3u << 4 | 4u << 8); /* MOSI ui2, SCK ui3, CS ui4 */
  pe_write(&C, PE_A_PINCFG + 4, pincfg(e, 0, 0, 0, 0, 1)); /* MISO uo4 */
}
static void test_spi_target(void) {
  pe_reset(&C);
  memset(&SC, 0, sizeof SC);
  SC.cs = 1; SC.H = 10;
  const uint8_t tx[] = {0x9F, 0x00, 0x00, 0x13, 0x37, 0xAA, 0xC4};
  memcpy(SC.tx, tx, sizeof tx);
  SC.nframes = 3; SC.frame_len[0] = 3; SC.frame_len[1] = 2; SC.frame_len[2] = 2; SC.abort_bits = 4; /* 3rd frame aborted */
  setup_spi_target(3);
  tb_hook = hook_spi_target;
  tb_run(&C, 5, 0x10, 0);
  tb_start(&C, 8, 0);
  pe_write(&C, PE_A_ENG(3) + CFG_FIFO, 0xEF);
  pe_write(&C, PE_A_ENG(3) + CFG_FIFO, 0x15); /* 3rd byte: TX empty -> 0xFF */
  uint32_t got[16];
  int n = 0;
  for (int i = 0; i < 4000 && !SC.done; i++) {
    tb_run(&C, 1, 0x10, 0);
    while (tb_rxf_avail(&C, 3) && n < 16) got[n++] = pe_read(&C, PE_A_ENG(3) + CFG_FIFO);
    if (SC.frame == 1 && SC.phase == 0 && C.e[3].txf.n == 0 && n >= 3) pe_write(&C, PE_A_ENG(3) + CFG_FIFO, 0x42);
  }
  tb_run(&C, 50, 0x10, 0);
  while (tb_rxf_avail(&C, 3) && n < 16) got[n++] = pe_read(&C, PE_A_ENG(3) + CFG_FIFO);
  tb_hook = NULL;
  CHECK(n == 5, "SPI target pushed %d bytes, want 5 (aborted byte dropped)", n);
  int ok = 1;
  for (int i = 0; i < 5 && i < n; i++) ok &= got[i] == tx[i];
  CHECK(ok, "SPI target received MOSI bytes in order");
  CHECK(SC.nrx >= 5 && SC.rx[0] == 0xEF && SC.rx[1] == 0x15 && SC.rx[2] == 0xFF && SC.rx[3] == 0x42,
        "SPI target MISO: %02x %02x %02x %02x", SC.rx[0], SC.rx[1], SC.rx[2], SC.rx[3]);
  CHECK(C.e[3].doe == 0, "MISO released after CS");
}

/* ======================= 2. host-link-only boot ======================= */
static uart_rx_t URX;
static void hook_loop_uart(pe_chip_t *c, uint8_t *ui, uint8_t *x) {
  (void)x;
  int line = c->uo_out & 1;
  uart_rx_clock(&URX, line);
  *ui = (uint8_t)((*ui & ~1) | line); /* uo_out[0] -> ui_in[0] */
}
static void test_host_boot(void) {
  pe_reset(&C);
  memset(&URX, 0, sizeof URX);
  URX.bitclk = 16; URX.prev = 0; /* wait for idle-high before decoding */
  hl_ui_base = 0;
  tb_hook = hook_loop_uart;
  CHECK(hl_read1(&C, PE_A_ID) == PE_ID_VALUE, "boot: ID");
  CHECK(hl_load_image(&C, 0, "build/uart_tx.img") == 0, "boot: load TX over SPI");
  CHECK(hl_load_image(&C, 1, "build/uart_rx.img") == 0, "boot: load RX over SPI");
  hl_write1(&C, PE_A_PINCFG + 0, pincfg(0, 0, 0, 0, 0, 1));
  hl_write1(&C, PE_A_CTRL, 0x3);
  const char *msg = "HERMES boots over SPI!";
  int len = (int)strlen(msg), sent = 0, rcvd = 0;
  char got[64] = {0};
  for (int iter = 0; iter < 200 && rcvd < len; iter++) {
    uint32_t st = hl_read1(&C, PE_A_STATUS);
    if (sent < len && !(st >> 12 & 1)) { hl_write1(&C, PE_A_ENG(0) + CFG_FIFO, (uint8_t)msg[sent]); sent++; }
    if (st >> 9 & 1) got[rcvd++] = (char)hl_read1(&C, PE_A_ENG(1) + CFG_FIFO);
  }
  tb_hook = NULL;
  CHECK(rcvd == len && !strcmp(got, msg), "boot: UART loopback via host link: '%s'", got);
  CHECK(URX.n == len && !memcmp(URX.out, msg, (size_t)len), "boot: reference decoder saw %d bytes", URX.n);
}

/* ======================= 3. UART -> SPI bridge ======================= */
static uart_tx_t UTX;
static spi_tgt_t ST;
static void hook_bridge(pe_chip_t *c, uint8_t *ui, uint8_t *x) {
  (void)x;
  uart_tx_clock(&UTX);
  spi_tgt_clock(&ST, c->uo_out >> 2 & 1, c->uo_out >> 1 & 1, c->uo_out >> 3 & 1);
  *ui = (uint8_t)((*ui & ~3) | UTX.line | ST.miso << 1);
}
static void test_bridge(void) {
  pe_reset(&C);
  memset(&UTX, 0, sizeof UTX); UTX.bitclk = 16; UTX.line = 1;
  memset(&ST, 0, sizeof ST); ST.pcs = 1; ST.reply = 0x5A;
  const char *msg = "bridge";
  int len = (int)strlen(msg);
  memcpy(UTX.q, msg, (size_t)len); /* UTX.n set once the engines run */
  CHECK(pe_load_image(&C, 0, "build/uart_rx.img") == 0, "bridge: uart_rx");
  CHECK(pe_load_image(&C, 1, "build/spi_ctrl_mode0.img") == 0, "bridge: spi_ctrl");
  tb_cfg(&C, 0, CFG_FIFOCFG, 2);             /* E0 pushes into E1's TX FIFO */
  tb_cfg(&C, 1, CFG_VPSEL, 1);               /* MISO = ui1 */
  pe_write(&C, PE_A_PINCFG + 1, pincfg(1, 1, 0, 0, 0, 0));
  pe_write(&C, PE_A_PINCFG + 2, pincfg(1, 2, 0, 0, 0, 1));
  pe_write(&C, PE_A_PINCFG + 3, pincfg(1, 0, 0, 0, 0, 0));
  tb_hook = hook_bridge;
  tb_run(&C, 20, 1, 0);
  tb_start(&C, 3, 0);
  tb_run(&C, 20, 1, 0);
  UTX.n = len;
  int replies = 0, rep_ok = 1;
  for (int i = 0; i < 16 * 10 * len + 2000; i++) { /* host only drains the SPI replies */
    if (tb_rxf_avail(&C, 1)) {
      uint32_t v = pe_read(&C, PE_A_ENG(1) + CFG_FIFO);
      rep_ok &= v == (replies == 0 ? 0x5Au : (uint8_t)~msg[replies - 1]);
      replies++;
    }
    tb_run(&C, 1, 1, 0);
  }
  tb_hook = NULL;
  CHECK(ST.n == len && !memcmp(ST.got, msg, (size_t)len), "bridge: SPI target got %d bytes '%.*s'", ST.n, ST.n, (char *)ST.got);
  CHECK(replies == len && rep_ok, "bridge: %d SPI replies to the host, ok=%d", replies, rep_ok);
}

/* ======================= 4. four engines concurrently ======================= */
static spi_ctl_t SC2;
static void hook_all(pe_chip_t *c, uint8_t *ui, uint8_t *x) {
  (void)x;
  int uline = c->uo_out & 1;
  uart_rx_clock(&URX, uline);
  spi_tgt_clock(&ST, c->uo_out >> 2 & 1, c->uo_out >> 1 & 1, c->uo_out >> 3 & 1);
  spi_ctl_clock(&SC2, c->uo_out >> 4 & 1);
  *ui = (uint8_t)(uline | ST.miso << 1 | SC2.mosi << 2 | SC2.sck << 3 | SC2.cs << 4);
}
static void test_concurrent(void) {
  pe_reset(&C);
  memset(&URX, 0, sizeof URX); URX.bitclk = 16; URX.prev = 0; /* wait for idle-high before decoding */
  memset(&ST, 0, sizeof ST); ST.pcs = 1; ST.reply = 0x33;
  memset(&SC2, 0, sizeof SC2); SC2.cs = 1; SC2.H = 10; SC2.nframes = 1; SC2.frame_len[0] = 8;
  for (int i = 0; i < 8; i++) SC2.tx[i] = (uint8_t)(0x80 | i);
  CHECK(pe_load_image(&C, 0, "build/uart_tx.img") == 0 && pe_load_image(&C, 1, "build/uart_rx.img") == 0 &&
        pe_load_image(&C, 2, "build/spi_ctrl_mode0.img") == 0, "concurrent: images");
  setup_spi_target(3);
  pe_write(&C, PE_A_PINCFG + 0, pincfg(0, 0, 0, 0, 0, 1));
  tb_cfg(&C, 2, CFG_VPSEL, 1);
  pe_write(&C, PE_A_PINCFG + 1, pincfg(2, 1, 0, 0, 0, 0));
  pe_write(&C, PE_A_PINCFG + 2, pincfg(2, 2, 0, 0, 0, 1));
  pe_write(&C, PE_A_PINCFG + 3, pincfg(2, 0, 0, 0, 0, 0));
  tb_hook = hook_all;
  tb_run(&C, 10, 0x10, 0);
  tb_start(&C, 0xF, 0);
  int u_sent = 0, u_got = 0, s_sent = 0, t_sent = 0, t_got = 0;
  uint8_t ugot[32], tgot[32];
  for (int i = 0; i < 12000; i++) {
    if (u_sent < 24 && !tb_txf_full(&C, 0)) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, (uint32_t)(u_sent++ * 9 + 1) & 0xff);
    if (s_sent < 24 && !tb_txf_full(&C, 2)) pe_write(&C, PE_A_ENG(2) + CFG_FIFO, (uint32_t)(0x40 + s_sent++));
    if (t_sent < 8 && !tb_txf_full(&C, 3)) pe_write(&C, PE_A_ENG(3) + CFG_FIFO, (uint32_t)(0xD0 + t_sent++));
    if (tb_rxf_avail(&C, 1) && u_got < 32) ugot[u_got++] = (uint8_t)pe_read(&C, PE_A_ENG(1) + CFG_FIFO);
    if (tb_rxf_avail(&C, 2)) (void)pe_read(&C, PE_A_ENG(2) + CFG_FIFO);
    if (tb_rxf_avail(&C, 3) && t_got < 32) tgot[t_got++] = (uint8_t)pe_read(&C, PE_A_ENG(3) + CFG_FIFO);
    tb_run(&C, 1, 0x10, 0);
  }
  tb_hook = NULL;
  int ok = u_got == 24;
  for (int i = 0; ok && i < 24; i++) ok = ugot[i] == (uint8_t)(i * 9 + 1);
  CHECK(ok, "concurrent: UART %d/24 bytes correct", u_got);
  ok = ST.n == 24;
  for (int i = 0; ok && i < 24; i++) ok = ST.got[i] == 0x40 + i;
  CHECK(ok, "concurrent: SPI controller -> target %d/24 bytes", ST.n);
  ok = t_got == 8 && SC2.nrx == 8;
  for (int i = 0; ok && i < 8; i++) ok = tgot[i] == (0x80 | i) && SC2.rx[i] == 0xD0 + i;
  CHECK(ok, "concurrent: SPI target %d/8 rx, controller saw %d replies", t_got, SC2.nrx);
  CHECK(URX.n == 24, "concurrent: UART pin reference decoder saw %d bytes", URX.n);
}

int main(void) {
  test_spi_target();
  test_host_boot();
  test_bridge();
  test_concurrent();
  return tb_summary("system");
}
