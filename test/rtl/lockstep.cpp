// lockstep.cpp - runs the C golden model and the Verilated RTL (hermes_core) side by side.
//
// It provides the model's public API (pe_reset/pe_write/pe_read/pe_clock/pe_load_image/
// pe_uio_pad). The model itself is compiled with its API renamed to model_pe_* so every
// existing testbench links against this file unchanged. Each call is applied to both, then
// the pins and all architectural state (engines, FIFOs, config, host link, globals) are
// compared. Any difference aborts with a report.
//
// Testbenches sometimes poke model state directly (e.g. C.e[0].flag = 1) to set up a unit
// test. Such pokes are detected by diffing the model against a shadow copy taken after the
// previous call and are copied into the RTL registers before the next call; a poke of a field
// this file cannot mirror aborts the run instead of being silently ignored.
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <map>
#include <unistd.h>

#include "Vhermes_core.h"
#include "Vhermes_core___024root.h"
#include "Vhermes_core_hermes_engine.h"
#include "verilated.h"

extern "C" {
#include "hermes_model.h" /* declares model_pe_* (API renamed with -D on the command line) */
}

#undef pe_reset
#undef pe_write
#undef pe_read
#undef pe_clock
#undef pe_load_image
#undef pe_uio_pad

extern "C" {
void pe_reset(pe_chip_t *c);
void pe_write(pe_chip_t *c, uint16_t addr, uint32_t data);
uint32_t pe_read(pe_chip_t *c, uint16_t addr);
void pe_clock(pe_chip_t *c, uint8_t ui_in, uint8_t uio_ext);
uint8_t pe_uio_pad(const pe_chip_t *c, uint8_t uio_ext);
int pe_load_image(pe_chip_t *c, int e, const char *path);
}

typedef Vhermes_core_hermes_engine Eng;

struct LS {
  VerilatedContext *ctx;
  Vhermes_core *top;
  pe_chip_t shadow;
};

static std::map<const pe_chip_t *, LS *> g_ls;
static int g_fail;
static unsigned long long g_clocks, g_busops, g_pokes, g_checks;
static int g_report_registered;

static void report(void) {
  if (g_fail) return;
  fprintf(stderr, "lockstep: %llu clocks, %llu bus ops, %llu pokes mirrored, %llu state comparisons, 0 mismatches\n",
          g_clocks, g_busops, g_pokes, g_checks);
}

static Eng *eng(LS *l, int i) {
  auto *r = l->top->rootp;
  switch (i) {
  case 0: return r->__PVT__hermes_core__DOT__eng__BRA__0__KET____DOT__u_e;
  case 1: return r->__PVT__hermes_core__DOT__eng__BRA__1__KET____DOT__u_e;
  default: return r->__PVT__hermes_core__DOT__eng__BRA__2__KET____DOT__u_e;
  }
}

static LS *get(const pe_chip_t *c) {
  auto it = g_ls.find(c);
  if (it == g_ls.end()) {
    fprintf(stderr, "lockstep: chip used before pe_reset\n");
    exit(3);
  }
  return it->second;
}

/* ---------------- RTL config registers <-> model cfg[] ---------------- */
static uint32_t rtl_cfg(Eng *e, int r) {
  switch (r) {
  case CFG_DIV: return e->c_div;
  case CFG_SHIFT: return e->c_shift;
  case CFG_CODER: return e->c_coder;
  case CFG_CRCPOLY: return e->c_crcpoly;
  case CFG_CRCINIT: return e->c_crcinit;
  case CFG_CRCXOR: return e->c_crcxor;
  case CFG_CRCRES: return e->c_crcres;
  case CFG_CRCCFG: return (e->c_crccfg & 0x1f) | ((e->c_crccfg >> 5) & 1) << 6;
  case CFG_MATCH: return e->c_match;
  case CFG_MMASK: return e->c_mmask;
  case CFG_R0: return e->c_r0;
  case CFG_R1: return e->c_r1;
  case CFG_LUT0: return e->c_lut0;
  case CFG_LUT1: return e->c_lut1;
  case CFG_LUTX: return e->c_lutx;
  case CFG_PCCFG: return e->c_pccfg;
  case CFG_FIFOCFG: return (uint32_t)e->c_rxlink << 1;
  default: return e->c_vpsel;
  }
}

/* ---------------- comparison ---------------- */
static const char *g_where;
static unsigned long long g_where_n;

#define CMPF(mv, rv, ...)                                                                         \
  do {                                                                                            \
    unsigned long long _m = (unsigned long long)(mv), _r = (unsigned long long)(rv);              \
    if (_m != _r) {                                                                               \
      char _nm[96];                                                                               \
      snprintf(_nm, sizeof _nm, __VA_ARGS__);                                                     \
      fprintf(stderr, "LOCKSTEP MISMATCH after %s #%llu (model cycle %llu): %s model=0x%llx rtl=0x%llx\n", \
              g_where, g_where_n, (unsigned long long)c->cycle, _nm, _m, _r);                     \
      g_fail = 1;                                                                                 \
      _exit(2);                                                                                   \
    }                                                                                             \
  } while (0)
#define CMP(name, mv, rv) CMPF(mv, rv, "%s", name)

/* Independent C copy of rdec() in src/hermes_core.v: bit b of the one-hot read select for
   address a. Layout: 0 ID, 1 CTRL, 2 STATUS, 3 IRQPIN, 4..18 PINCFG, then one FIFO bit per
   engine, then 18 cfg bits per engine. */
enum { RS_PIN = 4, RS_FIFO = 19, RS_CFG = 19 + PE_NUM_ENGINES, RS_W = 19 + 19 * PE_NUM_ENGINES };
static int rs_bit(uint16_t a, int b) {
  if (b == 0) return a == PE_A_ID;
  if (b == 1) return a == PE_A_CTRL;
  if (b == 2) return a == PE_A_STATUS;
  if (b == 3) return a == PE_A_IRQPIN;
  if (b < RS_FIFO) return a == PE_A_PINCFG + (b - RS_PIN);
  if (b < RS_CFG) return a == PE_A_ENG(b - RS_FIFO) + CFG_FIFO;
  int e = (b - RS_CFG) / 18, k = (b - RS_CFG) % 18;
  return a == PE_A_ENG(e) + k;
}

static void compare(LS *l, const pe_chip_t *c) {
  auto *t = l->top;
  auto *r = t->rootp;
  g_checks++;
  CMP("uo_out", c->uo_out, t->uo_out);
  CMP("uio_out", c->uio_out, t->uio_out);
  CMP("uio_oe", c->uio_oe, t->uio_oe);
  CMP("run", c->run, r->hermes_core__DOT__run);
  CMP("go", c->go, r->hermes_core__DOT__go);
  CMP("irqpin", c->irqpin, r->hermes_core__DOT__irqpin);
  CMP("sync1", c->sync1, r->hermes_core__DOT__sync1);
  CMP("sync2", c->sync2, r->hermes_core__DOT__sync2);
  for (int p = 0; p < PE_NUM_OUTPINS; p++) {
    CMPF(c->pincfg[p], r->hermes_core__DOT__pincfg[p], "pincfg[%d]", p);
  }
  CMP("hl.prev_sck", c->hl.prev_sck, r->hermes_core__DOT__u_hl__DOT__prev_sck);
  CMP("hl.prev_cs", c->hl.prev_cs, r->hermes_core__DOT__u_hl__DOT__prev_cs);
  CMP("hl.nbits", c->hl.nbits, r->hermes_core__DOT__u_hl__DOT__nbits);
  CMP("hl.shin", c->hl.shin, r->hermes_core__DOT__u_hl__DOT__shin);
  CMP("hl.cmd", c->hl.cmd, r->hermes_core__DOT__u_hl__DOT__cmd);
  CMP("hl.addr", c->hl.addr, r->hermes_core__DOT__u_hl__DOT__addr);
  CMP("hl.shout", c->hl.shout, r->hermes_core__DOT__u_hl__DOT__shout);
  CMP("hl.miso", c->hl.miso, r->hermes_core__DOT__u_hl__DOT__miso);
  /* Registered one-hot read decode (rs_q): must equal the decode of the host-link address. */
  {
    uint32_t want[3] = {0, 0, 0};
    for (int b = 0; b < RS_W; b++)
      if (rs_bit(c->hl.addr, b)) want[b / 32] |= 1u << (b % 32);
    for (int w = 0; w < 3; w++)
      CMPF(want[w], (uint32_t)r->hermes_core__DOT__rs_q[w], "rs_q[%d]", w);
  }
  for (int i = 0; i < PE_NUM_ENGINES; i++) {
    const pe_engine_t *E = &c->e[i];
    Eng *e = eng(l, i);
#define ECMP(f, mv, rv) CMPF(mv, rv, "e%d.%s", i, f)
    for (int k = 0; k < CFG_NREGS; k++) {
      CMPF(E->cfg[k], rtl_cfg(e, k), "e%d.cfg[%d]", i, k);
    }
    ECMP("pc", E->pc, e->pc);
    ECMP("stk0", E->stk[0], e->stk0);
    ECMP("stk1", E->stk[1], e->stk1);
    ECMP("sp", E->sp & 1, e->sp);
    ECMP("sr", E->sr, e->sr);
    ECMP("c0", E->c0, e->c0);
    ECMP("c1", E->c1, e->c1);
    ECMP("dout", E->dout, e->dout);
    ECMP("doe", E->doe, e->doe);
    ECMP("s0", E->s0, e->s0);
    ECMP("s1", E->s1, e->s1);
    ECMP("flag", E->flag, e->flag);
    ECMP("crc", E->crc, e->crc);
    ECMP("crc_en", E->crc_en, e->crc_en);
    ECMP("nrzi_level", E->nrzi_level, e->nrzi_level);
    ECMP("stuff_run", E->run, e->run_cnt);
    ECMP("last", E->last, e->last);
    ECMP("half", E->half, e->half);
    ECMP("cerr", E->cerr, e->cerr);
    ECMP("dly", E->dly, e->dly);
    ECMP("orem", E->orem, e->orem);
    ECMP("isc", E->isc, e->isc);
    ECMP("ovf", E->ovf, e->ovf);
    ECMP("vpprev", E->vpprev, e->vpprev);
    ECMP("irq", E->irq, e->irq);
    ECMP("acc", E->acc, e->acc);
    ECMP("fhold", E->fhold, e->fhold);
    ECMP("txf.n", E->txf.n, e->u_txf__DOT__n);
    ECMP("rxf.n", E->rxf.n, e->u_rxf__DOT__n);
    for (int k = 0; k < E->txf.n; k++) {
      ECMP("txf.data", E->txf.d[(E->txf.rd + k) % 4], e->u_txf__DOT__mem[(e->u_txf__DOT__rd + k) % 4]);
    }
    for (int k = 0; k < E->rxf.n; k++) {
      ECMP("rxf.data", E->rxf.d[(E->rxf.rd + k) % 4], e->u_rxf__DOT__mem[(e->u_rxf__DOT__rd + k) % 4]);
    }
    /* the instruction register always holds uc[pc] while running */
    if ((c->run >> i) & 1) ECMP("ins(uc[pc])", E->uc[E->pc], e->u_uc__DOT__q);
#undef ECMP
  }
}

/* ---------------- poke mirroring ---------------- */
static void strip_stats(pe_chip_t *x) {
  for (int i = 0; i < PE_NUM_ENGINES; i++) x->e[i].ticks = x->e[i].stalls = x->e[i].replays = 0;
  x->cycle = 0;
}

static void sync_pokes(LS *l, pe_chip_t *c) {
  pe_chip_t *s = &l->shadow;
  auto *r = l->top->rootp;
  int any = 0;
#define POKE(field, rtl)          \
  if (c->field != s->field) {     \
    if (getenv("LS_DEBUG")) fprintf(stderr, "poke %s\n", #field); \
    rtl = c->field;               \
    s->field = c->field;          \
    any = 1;                      \
  }
  POKE(run, r->hermes_core__DOT__run);
  POKE(go, r->hermes_core__DOT__go);
  POKE(irqpin, r->hermes_core__DOT__irqpin);
  for (int i = 0; i < PE_NUM_ENGINES; i++) {
    Eng *e = eng(l, i);
    int fix_q = 0;
    POKE(e[i].sr, e->sr);
    POKE(e[i].c0, e->c0);
    POKE(e[i].c1, e->c1);
    POKE(e[i].flag, e->flag);
    POKE(e[i].irq, e->irq);
    POKE(e[i].ovf, e->ovf);
    POKE(e[i].crc, e->crc);
    POKE(e[i].crc_en, e->crc_en);
    POKE(e[i].dly, e->dly);
    POKE(e[i].cerr, e->cerr);
    POKE(e[i].s0, e->s0);
    POKE(e[i].s1, e->s1);
    POKE(e[i].dout, e->dout);
    POKE(e[i].doe, e->doe);
    POKE(e[i].vpprev, e->vpprev);
    if (c->e[i].pc != s->e[i].pc) { e->pc = c->e[i].pc; s->e[i].pc = c->e[i].pc; any = fix_q = 1; }
    for (int k = 0; k < PE_UC_WORDS; k++)
      if (c->e[i].uc[k] != s->e[i].uc[k]) {
        e->u_uc__DOT__mem[k] = c->e[i].uc[k];
        s->e[i].uc[k] = c->e[i].uc[k];
        any = fix_q = 1;
      }
    POKE(e[i].acc, e->acc);
    POKE(e[i].fhold, e->fhold);
    if (memcmp(&c->e[i].txf, &s->e[i].txf, sizeof(pe_fifo_t))) {
      e->u_txf__DOT__rd = (uint8_t)c->e[i].txf.rd; e->u_txf__DOT__n = (uint8_t)c->e[i].txf.n;
      for (int k = 0; k < PE_FIFO_DEPTH; k++) e->u_txf__DOT__mem[k] = c->e[i].txf.d[k];
      s->e[i].txf = c->e[i].txf; any = 1;
    }
    if (memcmp(&c->e[i].rxf, &s->e[i].rxf, sizeof(pe_fifo_t))) {
      e->u_rxf__DOT__rd = (uint8_t)c->e[i].rxf.rd; e->u_rxf__DOT__n = (uint8_t)c->e[i].rxf.n;
      for (int k = 0; k < PE_FIFO_DEPTH; k++) e->u_rxf__DOT__mem[k] = c->e[i].rxf.d[k];
      s->e[i].rxf = c->e[i].rxf; any = 1;
    }
    if (fix_q) e->u_uc__DOT__q = e->ins = e->u_uc__DOT__mem[e->pc];
  }
#undef POKE
  pe_chip_t a = *c, b = *s;
  strip_stats(&a);
  strip_stats(&b);
  if (memcmp(&a, &b, sizeof a) != 0) {
    size_t off = 0;
    while (((unsigned char *)&a)[off] == ((unsigned char *)&b)[off]) off++;
    size_t eo = offsetof(pe_chip_t, e), es = sizeof(pe_engine_t);
    if (off >= eo && off < eo + PE_NUM_ENGINES * es)
      fprintf(stderr, "lockstep: testbench poked unmirrorable model state: engine %zu, pe_engine_t offset %zu\n",
              (off - eo) / es, (off - eo) % es);
    else
      fprintf(stderr, "lockstep: testbench poked unmirrorable model state: pe_chip_t offset %zu\n", off);
    g_fail = 1;
    exit(3);
  }
  if (any) {
    g_pokes++;
    l->top->eval();
  }
}

static void after(LS *l, pe_chip_t *c, const char *where) {
  g_where = where;
  g_where_n = g_clocks + g_busops;
  compare(l, c);
  l->shadow = *c;
}

static void edge(LS *l) {
  l->top->clk = 1;
  l->top->eval();
  l->top->clk = 0;
  l->top->eval();
}

/* ---------------- public API ---------------- */
extern "C" void pe_reset(pe_chip_t *c) {
  if (!g_report_registered) {
    atexit(report);
    g_report_registered = 1;
  }
  auto it = g_ls.find(c);
  if (it != g_ls.end()) {
    it->second->top->final();
    delete it->second->top;
    delete it->second->ctx;
    delete it->second;
  }
  LS *l = new LS;
  l->ctx = new VerilatedContext;
  l->top = new Vhermes_core{l->ctx};
  g_ls[c] = l;
  auto *t = l->top;
  t->clk = 0; t->rst_n = 1; t->ui_in = 0; t->uio_in = 0;
  t->tb_frz = 0; t->tb_we = 0; t->tb_re = 0; t->tb_addr = 0; t->tb_wdata = 0;
  t->eval();
  t->rst_n = 0; /* async reset needs a falling edge */
  t->eval();
  t->rst_n = 1;
  t->eval();
  model_pe_reset(c);
  after(l, c, "pe_reset");
}

extern "C" void pe_write(pe_chip_t *c, uint16_t addr, uint32_t data) {
  LS *l = get(c);
  sync_pokes(l, c);
  model_pe_write(c, addr, data);
  auto *t = l->top;
  t->tb_frz = 1; t->tb_we = 1; t->tb_addr = addr; t->tb_wdata = data;
  t->eval();
  edge(l);
  t->tb_we = 0; t->tb_frz = 0;
  t->eval();
  g_busops++;
  after(l, c, "pe_write");
  if (addr >= PE_A_UC(0) && addr < PE_A_UC(PE_NUM_ENGINES)) {
    int e = (addr - PE_A_UC(0)) >> 8;
    if (c->e[e].uc[addr & 0xff] != eng(l, e)->u_uc__DOT__mem[addr & 0xff]) {
      fprintf(stderr, "LOCKSTEP MISMATCH: microcode word %d.%d model=%08x rtl=%08x\n", e, addr & 0xff,
              c->e[e].uc[addr & 0xff], eng(l, e)->u_uc__DOT__mem[addr & 0xff]);
      _exit(2);
    }
  }
}

extern "C" uint32_t pe_read(pe_chip_t *c, uint16_t addr) {
  LS *l = get(c);
  sync_pokes(l, c);
  uint32_t mv = model_pe_read(c, addr);
  auto *t = l->top;
  t->tb_frz = 1; t->tb_re = 1; t->tb_addr = addr;
  t->eval();
  uint32_t rv = t->tb_rdata;
  edge(l);
  t->tb_re = 0; t->tb_frz = 0;
  t->eval();
  g_busops++;
  if (mv != rv) {
    fprintf(stderr, "LOCKSTEP MISMATCH: pe_read(0x%04x) model=0x%08x rtl=0x%08x\n", addr, mv, rv);
    g_fail = 1;
    _exit(2);
  }
  after(l, c, "pe_read");
  return mv;
}

extern "C" void pe_clock(pe_chip_t *c, uint8_t ui_in, uint8_t uio_ext) {
  LS *l = get(c);
  sync_pokes(l, c);
  auto *t = l->top;
  t->ui_in = ui_in;
  t->uio_in = (uint8_t)((t->uio_out & t->uio_oe) | (uio_ext & ~t->uio_oe));
  t->eval();
  edge(l);
  model_pe_clock(c, ui_in, uio_ext);
  g_clocks++;
  after(l, c, "pe_clock");
}

extern "C" uint8_t pe_uio_pad(const pe_chip_t *c, uint8_t uio_ext) { return model_pe_uio_pad(c, uio_ext); }

extern "C" int pe_load_image(pe_chip_t *c, int e, const char *path) {
  FILE *f = fopen(path, "r");
  if (!f) return -1;
  char line[256], kind[16];
  unsigned a, v;
  while (fgets(line, sizeof line, f)) {
    if (line[0] == '#' || line[0] == '\n') continue;
    if (sscanf(line, "%15s %x %x", kind, &a, &v) != 3) continue;
    if (!strcmp(kind, "cfg")) pe_write(c, (uint16_t)(PE_A_ENG(e) + a), v);
    else if (!strcmp(kind, "uc")) pe_write(c, (uint16_t)(PE_A_UC(e) + a), v);
  }
  fclose(f);
  return 0;
}
