/* test_i2c.c - I2C integration testbenches on an open-drain bus with pull-ups.
 *  A. HERMES I2C controller  <-> independent C EEPROM target model (with clock stretching)
 *  B. Independent C I2C controller model <-> HERMES I2C target
 *  C. HERMES controller (engine 0) <-> HERMES target (engine 1) on the same chip
 * An independent bus monitor decodes every transfer and flags protocol violations. */
#include "tb.h"

static pe_chip_t C;

/* Pin plan: E0 controller SDA=uio0 SCL=uio1; E1 target SDA=uio2 SCL=uio3. */
static int model_sda_low, model_scl_low; /* external device pulling a line low */
static int connect_target;               /* 1: uio2/3 are on the same bus as uio0/1 */
static int sda_line = 1, scl_line = 1;

static int drives_low(int bit) { return (C.uio_oe >> bit & 1) && !(C.uio_out >> bit & 1); }
static void resolve(void) {
  sda_line = !(drives_low(0) || (connect_target && drives_low(2)) || model_sda_low);
  scl_line = !(drives_low(1) || (connect_target && drives_low(3)) || model_scl_low);
}

/* ---------------- independent bus monitor ---------------- */
typedef struct {
  int psda, pscl, nbits, in_xfer;
  unsigned sh;
  char log[4096];
  int len, violations, bytes;
  long last_rise, min_period, max_period;
} mon_t;
static mon_t M;
static long now;
static void mon_reset(void) { memset(&M, 0, sizeof M); M.psda = M.pscl = 1; M.min_period = 1 << 30; M.last_rise = -1; }
static void mon_log(const char *s) { M.len += snprintf(M.log + M.len, sizeof M.log - (size_t)M.len, "%s", s); }
static void mon_clock(int sda, int scl) {
  if (M.pscl && scl && M.psda != sda) { /* SDA changed while SCL high */
    if (M.nbits > 1) M.violations++;     /* START/STOP inside a byte (the SCL rise that
                                            precedes a START/STOP is not a data bit) */
    if (!sda) { mon_log(M.in_xfer ? "Sr " : "S "); M.in_xfer = 1; }
    else { mon_log("P "); M.in_xfer = 0; }
    M.nbits = 0;
  }
  if (!M.pscl && scl) {
    if (M.last_rise >= 0 && M.nbits > 0) {
      long p = now - M.last_rise;
      if (p < M.min_period) M.min_period = p;
      if (p > M.max_period) M.max_period = p;
    }
    M.last_rise = now;
    M.sh = M.sh << 1 | (unsigned)sda;
    if (++M.nbits == 9) {
      char b[16];
      snprintf(b, sizeof b, "%02X%c ", (M.sh >> 1) & 0xff, (M.sh & 1) ? 'N' : 'A');
      mon_log(b);
      M.nbits = 0;
      M.bytes++;
    }
  }
  M.psda = sda;
  M.pscl = scl;
}

/* ---------------- independent EEPROM target model (24C02-like, address 0x50) ---------------- */
typedef struct {
  uint8_t mem[256];
  uint8_t ptr;
  int state; /* 0 idle, 1 addr, 2 ptr, 3 write data, 4 read data, 5 ignore */
  int bit, psda, pscl, ack_phase, rd_bit_phase, stretch, stretch_clocks;
  unsigned sh;
  uint8_t tx;
  int got_nack;
} eeprom_t;
static eeprom_t EE;

static void ee_clock(int sda, int scl) {
  eeprom_t *e = &EE;
  if (e->stretch > 0) { if (--e->stretch == 0) model_scl_low = 0; }
  if (e->pscl && scl && e->psda != sda) { /* START / STOP */
    if (!sda) { e->state = 1; e->bit = 0; e->sh = 0; }
    else e->state = 0;
    e->ack_phase = 0;
    model_sda_low = 0;
  } else if (!e->pscl && scl) { /* rising: sample */
    if (e->ack_phase == 2) { e->got_nack = sda; } /* controller's ACK after our byte */
    else if (e->state >= 1 && e->state <= 3 && !e->ack_phase) { e->sh = e->sh << 1 | (unsigned)sda; e->bit++; }
  } else if (e->pscl && !scl) { /* falling: drive */
    if (e->ack_phase == 1) { /* end of our ACK bit */
      e->ack_phase = 0;
      model_sda_low = 0;
      if (e->stretch_clocks) { model_scl_low = 1; e->stretch = e->stretch_clocks; }
      if (e->state == 4) { e->tx = e->mem[e->ptr]; e->bit = 0; model_sda_low = !(e->tx >> 7 & 1); }
    } else if (e->ack_phase == 2) { /* end of controller ACK slot */
      e->ack_phase = 0;
      if (e->got_nack) { e->state = 5; model_sda_low = 0; }
      else { e->ptr++; e->tx = e->mem[e->ptr]; e->bit = 0; model_sda_low = !(e->tx >> 7 & 1); }
    } else if (e->state == 4) {
      if (++e->bit == 8) { model_sda_low = 0; e->ack_phase = 2; }
      else model_sda_low = !(e->tx >> (7 - e->bit) & 1);
    } else if (e->bit == 8 && e->state >= 1 && e->state <= 3) {
      uint8_t b = (uint8_t)e->sh;
      int ack = 1;
      if (e->state == 1) {
        if ((b >> 1) != 0x50) { ack = 0; e->state = 5; }
        else if (b & 1) e->state = 4;
        else e->state = 2;
      } else if (e->state == 2) { e->ptr = b; e->state = 3; }
      else { e->mem[e->ptr++] = b; }
      e->bit = 0; e->sh = 0;
      if (ack) { model_sda_low = 1; e->ack_phase = 1; }
    }
  }
  e->psda = sda;
  e->pscl = scl;
}

static void step(int n, int with_ee) {
  for (int i = 0; i < n; i++) {
    resolve();
    if (with_ee) { ee_clock(sda_line, scl_line); resolve(); }
    mon_clock(sda_line, scl_line);
    uint8_t ext = (uint8_t)(sda_line | scl_line << 1 | sda_line << 2 | scl_line << 3 | 0xf0);
    if (!connect_target) ext = (uint8_t)((ext & 0xf3) | 0x0c);
    pe_clock(&C, 0, ext);
    now++;
  }
}

static void setup_controller(void) {
  CHECK(pe_load_image(&C, 0, "build/i2c_ctrl.img") == 0, "load i2c_ctrl");
  tb_cfg(&C, 0, CFG_VPSEL, 8u | 9u << 4); /* VP0 = uio0 (SDA), VP1 = uio1 (SCL) */
  pe_write(&C, PE_A_PINCFG + 7 + 0, pincfg(0, 0, 0, 1, 1, 1)); /* SDA: DOUT & S1, open drain */
  pe_write(&C, PE_A_PINCFG + 7 + 1, pincfg(0, 1, 0, 0, 1, 1)); /* SCL: S0, open drain */
}
static void setup_target(void) {
  CHECK(pe_load_image(&C, 1, "build/i2c_target.img") == 0, "load i2c_target");
  tb_cfg(&C, 1, CFG_VPSEL, 10u | 11u << 4); /* VP0 = uio2, VP1 = uio3 */
  pe_write(&C, PE_A_PINCFG + 7 + 2, pincfg(1, 0, 0, 0, 1, 1)); /* SDA: DOUT open drain */
  pe_write(&C, PE_A_PINCFG + 7 + 3, pincfg(1, 1, 0, 0, 1, 1)); /* SCL: S0 open drain */
}

/* Run the controller through a list of command words, collecting RX words. */
static int ctrl_run(const uint32_t *cmd, int n, uint32_t *rx, int with_ee, long limit) {
  int sent = 0, got = 0;
  for (long t = 0; t < limit && got < n; t++) {
    if (sent < n && !tb_txf_full(&C, 0)) pe_write(&C, PE_A_ENG(0) + CFG_FIFO, cmd[sent++]);
    while (tb_rxf_avail(&C, 0) && got < n) rx[got++] = pe_read(&C, PE_A_ENG(0) + CFG_FIFO) & 0x1ff;
    step(1, with_ee);
  }
  step(2000, with_ee); /* let a trailing STOP finish */
  return got;
}
#define WR(b, s, p) ((uint32_t)(s) << 10 | (uint32_t)(p) << 9 | (uint32_t)(b) << 1 | 1u)
#define RD(nack, p) ((uint32_t)(p) << 9 | 0xFFu << 1 | (uint32_t)(nack))

static void test_ctrl_vs_eeprom(int div, int stretch, const char *name) {
  pe_reset(&C);
  memset(&EE, 0, sizeof EE);
  EE.psda = EE.pscl = 1;
  EE.stretch_clocks = stretch;
  for (int i = 0; i < 256; i++) EE.mem[i] = (uint8_t)(i * 7 + 3);
  model_sda_low = model_scl_low = 0;
  connect_target = 0;
  mon_reset();
  setup_controller();
  tb_cfg(&C, 0, CFG_DIV, (uint32_t)div << 8);
  step(10, 1);
  tb_start(&C, 1, 0);
  /* write 4 bytes at 0x10, then random-read 4 bytes from 0x10 (repeated START) */
  const uint32_t cmd[] = {WR(0xA0, 1, 0), WR(0x10, 0, 0), WR(0xDE, 0, 0), WR(0xAD, 0, 0), WR(0xBE, 0, 0), WR(0xEF, 0, 1),
                          WR(0xA0, 1, 0), WR(0x10, 0, 0), WR(0xA1, 1, 0), RD(0, 0), RD(0, 0), RD(0, 0), RD(1, 1)};
  uint32_t rx[16];
  int n = (int)(sizeof cmd / sizeof cmd[0]);
  int got = ctrl_run(cmd, n, rx, 1, 400000);
  CHECK(got == n, "%s: %d of %d byte results", name, got, n);
  CHECK(EE.mem[0x10] == 0xDE && EE.mem[0x11] == 0xAD && EE.mem[0x12] == 0xBE && EE.mem[0x13] == 0xEF, "%s: EEPROM contents", name);
  for (int i = 0; i < 9; i++) CHECK((rx[i] & 1) == 0, "%s: byte %d ACKed (rx=%03x)", name, i, rx[i]);
  CHECK((rx[9] >> 1) == 0xDE && (rx[10] >> 1) == 0xAD && (rx[11] >> 1) == 0xBE && (rx[12] >> 1) == 0xEF,
        "%s: read data %02x %02x %02x %02x", name, rx[9] >> 1, rx[10] >> 1, rx[11] >> 1, rx[12] >> 1);
  CHECK((rx[12] & 1) == 1, "%s: last read NACKed", name);
  const char *want = "S A0A 10A DEA ADA BEA EFA P S A0A 10A Sr A1A DEA ADA BEA EFN P ";
  CHECK(!strcmp(M.log, want), "%s: bus log\n  got  %s\n  want %s", name, M.log, want);
  CHECK(M.violations == 0, "%s: %d START/STOP inside a byte", name, M.violations);
  printf("i2c ctrl vs EEPROM %-22s SCL period %ld..%ld clk (%.0f kHz)\n", name, M.min_period, M.max_period, 60000.0 / (double)M.min_period);
}

/* ---------------- independent bit-banged controller model ---------------- */
#define Q 150 /* quarter period: 100 kHz at 60 MHz */
static void mc_scl(int high) {
  model_scl_low = !high;
  step(1, 0);
  if (high) { long t = 0; while (!scl_line && t++ < 100000) step(1, 0); } /* clock stretching */
}
static void mc_start(void) { model_sda_low = 0; mc_scl(1); step(Q, 0); model_sda_low = 1; step(Q, 0); model_scl_low = 1; step(Q, 0); }
static void mc_stop(void) { model_sda_low = 1; step(Q, 0); mc_scl(1); step(Q, 0); model_sda_low = 0; step(2 * Q, 0); }
static int mc_bit(int b) {
  model_sda_low = !b; step(Q, 0);
  mc_scl(1); step(Q, 0);
  int s = sda_line; step(Q, 0);
  model_scl_low = 1; step(Q, 0);
  return s;
}
static int mc_write(uint8_t v) { for (int i = 7; i >= 0; i--) mc_bit(v >> i & 1); return !mc_bit(1); /* 1 = ACK */ }
static uint8_t mc_read(int ack) { uint8_t v = 0; for (int i = 0; i < 8; i++) v = (uint8_t)(v << 1 | mc_bit(1)); mc_bit(!ack); return v; }

static void test_model_ctrl_vs_target(void) {
  pe_reset(&C);
  model_sda_low = model_scl_low = 0;
  connect_target = 1;
  mon_reset();
  setup_target();
  step(10, 0);
  tb_start(&C, 2, 0);
  step(50, 0);
  /* wrong address: NACK and ignored */
  mc_start();
  CHECK(mc_write(0x90) == 0, "target ignores address 0x48");
  mc_stop();
  /* write 3 bytes */
  mc_start();
  int a0 = mc_write(0x84), a1 = mc_write(0x11), a2 = mc_write(0x22), a3 = mc_write(0x33);
  mc_stop();
  CHECK(a0 && a1 && a2 && a3, "target ACKs address + 3 data bytes (%d%d%d%d)", a0, a1, a2, a3);
  uint32_t r[3] = {0};
  int n = 0;
  while (tb_rxf_avail(&C, 1) && n < 3) r[n++] = pe_read(&C, PE_A_ENG(1) + CFG_FIFO);
  CHECK(n == 3 && r[0] == 0x11 && r[1] == 0x22 && r[2] == 0x33, "target pushed %d bytes %02x %02x %02x", n, r[0], r[1], r[2]);
  /* read 3 bytes: host preloads TX */
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0xC0);
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0xFF);
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0x01);
  mc_start();
  int ar = mc_write(0x85);
  uint8_t d0 = mc_read(1), d1 = mc_read(1), d2 = mc_read(0);
  mc_stop();
  CHECK(ar && d0 == 0xC0 && d1 == 0xFF && d2 == 0x01, "target read: ack=%d %02x %02x %02x", ar, d0, d1, d2);
  /* read with an empty TX FIFO: target stretches SCL until the host supplies data */
  mc_start();
  mc_write(0x85);
  long t0 = now;
  model_sda_low = 0; step(Q, 0);
  model_scl_low = 0;
  step(3000, 0);
  CHECK(!scl_line, "target stretches SCL while TX is empty");
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0x5A);
  step(200, 0);
  CHECK(scl_line, "SCL released once data arrives");
  /* SCL is high now: this is bit 7's clock */
  uint8_t v = (uint8_t)sda_line;
  step(Q, 0);
  model_scl_low = 1; step(Q, 0);
  for (int i = 1; i < 8; i++) v = (uint8_t)(v << 1 | mc_bit(1));
  mc_bit(1); /* NACK */
  mc_stop();
  CHECK(v == 0x5A, "byte after stretch %02x", v);
  (void)t0;
  CHECK(M.violations == 0, "bus monitor violations: %d", M.violations);
}

static void test_onchip_ctrl_target(void) {
  pe_reset(&C);
  model_sda_low = model_scl_low = 0;
  connect_target = 1;
  mon_reset();
  setup_controller();
  setup_target();
  step(10, 0);
  tb_start(&C, 3, 0);
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0x99);
  pe_write(&C, PE_A_ENG(1) + CFG_FIFO, 0x66);
  const uint32_t cmd[] = {WR(0x84, 1, 0), WR(0x5A, 0, 0), WR(0xA5, 0, 1), WR(0x85, 1, 0), RD(0, 0), RD(1, 1)};
  uint32_t rx[8];
  int got = ctrl_run(cmd, 6, rx, 0, 400000);
  CHECK(got == 6, "on-chip: %d results", got);
  CHECK((rx[0] & 1) == 0 && (rx[1] & 1) == 0 && (rx[2] & 1) == 0 && (rx[3] & 1) == 0, "on-chip: all write bytes ACKed");
  CHECK((rx[4] >> 1) == 0x99 && (rx[5] >> 1) == 0x66, "on-chip read %02x %02x", rx[4] >> 1, rx[5] >> 1);
  uint32_t a = pe_read(&C, PE_A_ENG(1) + CFG_FIFO), b = pe_read(&C, PE_A_ENG(1) + CFG_FIFO);
  CHECK(a == 0x5A && b == 0xA5, "on-chip target received %02x %02x", a, b);
  CHECK(!strcmp(M.log, "S 84A 5AA A5A P S 85A 99A 66N P "), "on-chip bus log: %s", M.log);
  CHECK(M.violations == 0, "on-chip violations");
}

int main(void) {
  test_ctrl_vs_eeprom(86, 0, "100 kHz");
  test_ctrl_vs_eeprom(21, 0, "400 kHz");
  test_ctrl_vs_eeprom(86, 900, "100 kHz + stretching");
  test_model_ctrl_vs_target();
  test_onchip_ctrl_target();
  return tb_summary("i2c");
}
