/* tb.h - shared helpers for HERMES golden-model testbenches */
#ifndef TB_H
#define TB_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hermes_model.h"

#define TB_UNUSED __attribute__((unused))

static int tb_failures, tb_checks;
#define CHECK(cond, ...)                                          \
  do {                                                            \
    tb_checks++;                                                  \
    if (!(cond)) {                                                \
      tb_failures++;                                              \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);                 \
      printf(__VA_ARGS__);                                        \
      printf("\n");                                               \
    }                                                             \
  } while (0)

TB_UNUSED static int tb_summary(const char *name) {
  printf("%s: %d checks, %d failures -> %s\n", name, tb_checks, tb_failures, tb_failures ? "FAIL" : "ALL PASS");
  return tb_failures ? 1 : 0;
}

/* ---- instruction encoder (mirrors tools/asm/hasm.py) ---- */
#define ENC(flow, cond, imm, pin, sh, ct, ax, dly)                                          \
  ((uint32_t)(flow) << 29 | (uint32_t)(cond) << 24 | (uint32_t)(imm) << 16 |                \
   (uint32_t)(pin) << 11 | (uint32_t)(sh) << 8 | (uint32_t)(ct) << 5 | (uint32_t)(ax) << 2 | \
   (uint32_t)(dly))
#define PIN_SIDE(s1, s0) (0x10 | (s1) << 3 | (s0) << 2)
#define PIN_DRIVE 1
#define PIN_RELEASE 2
#define I_NOP ENC(0, 0, 0, 0, 0, 0, 0, 0)
#define I_JMP(t) ENC(FL_JMP, 0, t, 0, 0, 0, 0, 0)

/* shift-config word */
TB_UNUSED static uint32_t shcfg(int lsb, int w, int fill, int plen, int pval, int apull, int apush, int split) {
  return (uint32_t)lsb | (uint32_t)(w - 1) << 1 | (uint32_t)fill << 6 | (uint32_t)plen << 7 |
         (uint32_t)pval << 9 | (uint32_t)apull << 12 | (uint32_t)apush << 13 | (uint32_t)split << 14;
}
TB_UNUSED static uint32_t codercfg(int mode, int nrzi_t, int idle, int stuff, int n, int inv) {
  return (uint32_t)mode | (uint32_t)nrzi_t << 2 | (uint32_t)idle << 3 | (uint32_t)stuff << 4 |
         (uint32_t)n << 6 | (uint32_t)inv << 10;
}
TB_UNUSED static uint32_t pincfg(int eng, int role, int inv, int gate, int od, int idle) {
  return (uint32_t)eng | (uint32_t)role << 2 | (uint32_t)inv << 4 | (uint32_t)gate << 5 |
         (uint32_t)od << 6 | (uint32_t)idle << 7 | 1u << 8;
}

TB_UNUSED static void tb_cfg(pe_chip_t *c, int e, int reg, uint32_t v) { pe_write(c, (uint16_t)(PE_A_ENG(e) + reg), v); }
TB_UNUSED static void tb_prog(pe_chip_t *c, int e, const uint32_t *w, int n) {
  for (int i = 0; i < n; i++) pe_write(c, (uint16_t)(PE_A_UC(e) + i), w[i]);
}
/* Optional per-clock hook: external device models edit the input bits they own. */
TB_UNUSED static void (*tb_hook)(pe_chip_t *c, uint8_t *ui, uint8_t *uio_ext);
TB_UNUSED static void tb_run(pe_chip_t *c, int n, uint8_t ui, uint8_t uio_ext) {
  for (int i = 0; i < n; i++) {
    uint8_t u = ui, x = uio_ext;
    if (tb_hook) tb_hook(c, &u, &x);
    pe_clock(c, u, x);
  }
}
/* Run until engine e has ticked n more times (n clocks of the v0.3/v0.4 one-tick-per-clock
 * default; v0.5 ticks are at least 2 clocks apart). A stopped engine just runs n clocks. */
TB_UNUSED static void tb_ticks(pe_chip_t *c, int e, int n, uint8_t ui, uint8_t uio_ext) {
  if (!((c->run >> e) & 1)) { tb_run(c, n, ui, uio_ext); return; }
  uint32_t t0 = c->e[e].ticks;
  for (int guard = 4 * n + 8; (int)(c->e[e].ticks - t0) < n && guard > 0; guard--) tb_run(c, 1, ui, uio_ext);
}
TB_UNUSED static void tb_start(pe_chip_t *c, uint8_t run_mask, uint8_t go_mask) {
  pe_write(c, PE_A_CTRL, (uint32_t)(run_mask | go_mask << 4));
}
TB_UNUSED static int tb_txf_full(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (12 + e)) & 1; }
TB_UNUSED static int tb_rxf_avail(pe_chip_t *c, int e) { return (pe_read(c, PE_A_STATUS) >> (8 + e)) & 1; }

/* ---- host-link driver: bit-bangs SPI mode 0 on ui_in[7:5] like the RP2350 would ---- */
#define HL_HALF 4 /* clocks per SCK half period: SCK = clk/8 */
TB_UNUSED static uint8_t hl_ui_base; /* other ui_in bits held while the host link runs */
TB_UNUSED static uint8_t hl_uio_ext = 0xff;
TB_UNUSED static int hl_bit(pe_chip_t *c, int mosi) {
  uint8_t lo = (uint8_t)((hl_ui_base & 0x1f) | (mosi << 5)); /* CSn=0, SCK=0 */
  tb_run(c, HL_HALF, lo, hl_uio_ext);
  int miso = (c->uo_out >> 7) & 1; /* sample just before the rising edge (mode 0) */
  tb_run(c, HL_HALF, (uint8_t)(lo | 0x80), hl_uio_ext);
  return miso;
}
TB_UNUSED static void hl_cs(pe_chip_t *c, int high) {
  tb_run(c, HL_HALF * 2, (uint8_t)((hl_ui_base & 0x1f) | (high ? 0x40 : 0)), hl_uio_ext);
}
TB_UNUSED static uint32_t hl_word(pe_chip_t *c, uint32_t out, int bits) {
  uint32_t in = 0;
  for (int i = bits - 1; i >= 0; i--) in = (in << 1) | (uint32_t)hl_bit(c, (out >> i) & 1);
  return in;
}
TB_UNUSED static void hl_write(pe_chip_t *c, uint16_t addr, const uint32_t *w, int n) {
  hl_cs(c, 1);
  hl_cs(c, 0);
  hl_word(c, 0x02, 8);
  hl_word(c, addr, 16);
  for (int i = 0; i < n; i++) hl_word(c, w[i], 32);
  hl_cs(c, 1);
}
TB_UNUSED static void hl_write1(pe_chip_t *c, uint16_t addr, uint32_t v) { hl_write(c, addr, &v, 1); }
TB_UNUSED static void hl_read(pe_chip_t *c, uint16_t addr, uint32_t *w, int n) {
  hl_cs(c, 1);
  hl_cs(c, 0);
  hl_word(c, 0x03, 8);
  hl_word(c, addr, 16);
  hl_word(c, 0, 8); /* dummy */
  for (int i = 0; i < n; i++) w[i] = hl_word(c, 0, 32);
  hl_cs(c, 1);
}
TB_UNUSED static uint32_t hl_read1(pe_chip_t *c, uint16_t addr) { uint32_t v; hl_read(c, addr, &v, 1); return v; }

/* Load an assembler image through the host link only (no direct model calls). */
TB_UNUSED static int hl_load_image(pe_chip_t *c, int e, const char *path) {
  FILE *f = fopen(path, "r");
  if (!f) return -1;
  char line[256], kind[16];
  unsigned a, v;
  while (fgets(line, sizeof line, f)) {
    if (line[0] == '#' || sscanf(line, "%15s %x %x", kind, &a, &v) != 3) continue;
    if (!strcmp(kind, "cfg")) hl_write1(c, (uint16_t)(PE_A_ENG(e) + a), v);
    else if (!strcmp(kind, "uc")) hl_write1(c, (uint16_t)(PE_A_UC(e) + a), v);
  }
  fclose(f);
  return 0;
}

#endif
