/* hermes_model.c - cycle-accurate golden model of the protocol emulator chip.
 * Implements docs/hermes_isa.md. Any divergence between this file and the spec is a bug. */
#include "hermes_model.h"

#include <stdio.h>
#include <string.h>

static uint32_t read_internal(pe_chip_t *c, uint16_t addr, int pop);
static int is_fifo_port(uint16_t addr);
static void hostlink_pre(pe_chip_t *c);
static void hostlink_post(pe_chip_t *c);

/* Implemented bits of each engine config register (unimplemented bits read as 0). */
const uint32_t pe_cfg_mask[CFG_NREGS] = {
    0x00ffffff, /* DIV */     0x00007fff, /* SHIFT */   0x000007ff, /* CODER */
    0xffffffff, /* CRCPOLY */ 0xffffffff, /* CRCINIT */ 0xffffffff, /* CRCXOR */
    0xffffffff, /* CRCRES */  0x0000005f, /* CRCCFG */  0xffffffff, /* MATCH */
    0xffffffff, /* MMASK */   0x0000ffff, /* R0 */      0x0000ffff, /* R1 */
    0x7fffffff, /* LUT0 */    0x7fffffff, /* LUT1 */    0x000003ff, /* LUTX */
    0x0fffffff, /* PCCFG */   0x00000002, /* FIFOCFG */ 0xffffffff, /* VPSEL */
};

/* ---------------- FIFO ---------------- */
static int fifo_full(const pe_fifo_t *f) { return f->n == PE_FIFO_DEPTH; }
static int fifo_empty(const pe_fifo_t *f) { return f->n == 0; }
static void fifo_push(pe_fifo_t *f, uint32_t v) {
  if (fifo_full(f)) return;
  f->d[(f->rd + f->n) % PE_FIFO_DEPTH] = v;
  f->n++;
}
static uint32_t fifo_pop(pe_fifo_t *f) {
  if (fifo_empty(f)) return 0;
  uint32_t v = f->d[f->rd];
  f->rd = (f->rd + 1) % PE_FIFO_DEPTH;
  f->n--;
  return v;
}

/* ---------------- config field helpers ---------------- */
#define CFGF(E, r, lo, w) (((E)->cfg[r] >> (lo)) & ((1u << (w)) - 1))
static int sh_dir(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 0, 1); } /* 1 = LSB-first */
static int sh_w(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 1, 5) + 1; }
static int sh_fill(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 6, 1); }
static int sh_plen(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 7, 2); }
static int sh_pval(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 9, 3); }
static int sh_apull(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 12, 1); }
static int sh_apush(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 13, 1); }
static int sh_split(const pe_engine_t *E) { return CFGF(E, CFG_SHIFT, 14, 1); }

static int cd_mode(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 0, 2); }
static int cd_nrzit(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 2, 1); }
static int cd_idle(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 3, 1); }
static int cd_stuff(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 4, 2); }
static int cd_n(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 6, 4); }
static int cd_inv(const pe_engine_t *E) { return CFGF(E, CFG_CODER, 10, 1); }
static int crc_w(const pe_engine_t *E) { return CFGF(E, CFG_CRCCFG, 0, 5) + 1; }
static int crc_refl(const pe_engine_t *E) { return CFGF(E, CFG_CRCCFG, 6, 1); }
static uint32_t wmask(int w) { return w >= 32 ? 0xffffffffu : ((1u << w) - 1); }

/* Place d (width w) into SR in send order, with prefix (plen, pval) and fill. */
static uint32_t justify(const pe_engine_t *E, uint32_t d, int w, int plen, int pval) {
  uint64_t sr = sh_fill(E) ? 0xffffffffull : 0;
  d &= wmask(w);
  if (sh_dir(E)) { /* LSB-first: prefix at bottom, then data */
    uint64_t m = (((uint64_t)1 << (plen + w)) - 1);
    sr = (sr & ~m) | (uint64_t)(pval & ((1 << plen) - 1)) | ((uint64_t)d << plen);
  } else { /* MSB-first: prefix bit0 at SR[31], then data MSB at SR[31-plen] */
    for (int i = 0; i < plen; i++) {
      int bitpos = 31 - i;
      sr = (sr & ~((uint64_t)1 << bitpos)) | ((uint64_t)((pval >> i) & 1) << bitpos);
    }
    int lo = 32 - plen - w;
    if (lo >= 0) {
      uint64_t m = (uint64_t)wmask(w) << lo;
      sr = (sr & ~m) | ((uint64_t)d << lo);
    }
  }
  return (uint32_t)sr;
}

static uint32_t extract(const pe_engine_t *E) {
  int w = sh_w(E);
  if (sh_dir(E)) return w == 32 ? E->sr : (E->sr >> (32 - w));
  return E->sr & wmask(w);
}

/* Bit that the next shift-out would produce */
static int sr_outbit(const pe_engine_t *E) { return sh_dir(E) ? (E->sr & 1) : (E->sr >> 31); }
static void sr_shift(pe_engine_t *E, int inbit) {
  if (sh_dir(E)) E->sr = (E->sr >> 1) | ((uint32_t)inbit << 31);
  else E->sr = (E->sr << 1) | (uint32_t)inbit;
}

/* ---------------- CRC ---------------- */
static void crc_bit(pe_engine_t *E, int b) {
  if (!E->crc_en) return;
  int w = crc_w(E);
  uint32_t m = wmask(w), poly = E->cfg[CFG_CRCPOLY] & m;
  if (crc_refl(E)) {
    int fb = b ^ (E->crc & 1);
    E->crc = (E->crc >> 1) & m;
    if (fb) E->crc ^= poly;
  } else {
    int fb = b ^ ((E->crc >> (w - 1)) & 1);
    E->crc = (E->crc << 1) & m;
    if (fb) E->crc ^= poly;
  }
}

/* ---------------- line coder ---------------- */
static void coder_sync(pe_engine_t *E) {
  E->nrzi_level = cd_idle(E);
  E->run = 0;
  E->last = cd_idle(E);
  E->half = 1;
  E->cerr = 0;
}

static void coder_emit(pe_engine_t *E, int x) {
  int inv = cd_inv(E);
  switch (cd_mode(E)) {
  case 1: /* NRZI */
    if (x == cd_nrzit(E)) E->nrzi_level ^= 1;
    E->dout = E->nrzi_level ^ inv;
    break;
  case 2: /* Manchester: first half */
    E->dout = x ^ inv;
    E->half = 0;
    break;
  default:
    E->dout = x ^ inv;
  }
}

/* Returns 1 if a stuff bit was emitted instead of b (instruction must replay). */
static int coder_tx(pe_engine_t *E, int b) {
  int n = cd_n(E);
  switch (cd_stuff(E)) {
  case 1:
    if (n && E->run == n) { coder_emit(E, 0); E->run = 0; return 1; }
    coder_emit(E, b);
    E->run = b ? E->run + 1 : 0;
    return 0;
  case 2:
    if (n && E->run == n) {
      E->last ^= 1; coder_emit(E, E->last); E->run = 1; return 1;
    }
    coder_emit(E, b);
    if (b == E->last) E->run++; else { E->last = b; E->run = 1; }
    return 0;
  default:
    coder_emit(E, b);
    return 0;
  }
}

static int coder_decode(pe_engine_t *E, int s) {
  s ^= cd_inv(E);
  if (cd_mode(E) == 1) {
    int t = cd_nrzit(E);
    int b = (s != E->nrzi_level) ? t : !t;
    E->nrzi_level = s;
    return b;
  }
  return s;
}

/* Returns 1 if the decoded bit is a stuff bit to drop (instruction must replay). */
static int coder_destuff(pe_engine_t *E, int b) {
  int n = cd_n(E);
  switch (cd_stuff(E)) {
  case 1:
    if (n && E->run == n) { if (b != 0) E->cerr = 1; E->run = 0; return 1; }
    E->run = b ? E->run + 1 : 0;
    return 0;
  case 2:
    if (n && E->run == n) {
      if (b == E->last) E->cerr = 1;
      E->last = b; E->run = 1; return 1;
    }
    if (b == E->last) E->run++; else { E->last = b; E->run = 1; }
    return 0;
  default:
    return 0;
  }
}

/* ---------------- conditions ---------------- */
static uint8_t engine_vp(const pe_chip_t *c, const pe_engine_t *E) {
  uint8_t vp = 0;
  for (int k = 0; k < 8; k++) {
    int sel = (E->cfg[CFG_VPSEL] >> (4 * k)) & 0xf;
    vp |= ((c->sync2 >> sel) & 1) << k;
  }
  return vp;
}

static int lut_eval(const pe_engine_t *E, int which, uint32_t base) {
  uint32_t r = E->cfg[which ? CFG_LUT1 : CFG_LUT0];
  int sel[4] = {(r >> 16) & 31, (r >> 21) & 31, (r >> 26) & 31,
                (E->cfg[CFG_LUTX] >> (which ? 5 : 0)) & 31};
  int idx = 0;
  for (int k = 0; k < 4; k++) idx |= ((base >> sel[k]) & 1) << k;
  return (r >> idx) & 1;
}

static uint32_t conditions(const pe_chip_t *c, int idx, uint8_t vp) {
  const pe_engine_t *E = &c->e[idx];
  int nidx = (idx + 1) % PE_NUM_ENGINES, pidx = (idx + PE_NUM_ENGINES - 1) % PE_NUM_ENGINES;
  int dst_link = E->cfg[CFG_FIFOCFG] & 2;
  int rx_full = dst_link ? c->snap_txf_n[nidx] == PE_FIFO_DEPTH : fifo_full(&E->rxf);
  uint32_t m = wmask(crc_w(E));
  uint32_t v = 0;
  v |= 1u << CD_ONE;
  v |= (uint32_t)(E->c0 == 0) << CD_C0Z;
  v |= (uint32_t)(E->c1 == 0) << CD_C1Z;
  v |= (uint32_t)(((E->sr ^ E->cfg[CFG_MATCH]) & E->cfg[CFG_MMASK]) == 0) << CD_MATCH;
  v |= (uint32_t)(c->snap_txf_n[idx] == 0) << CD_TXE;
  v |= (uint32_t)rx_full << CD_RXF;
  v |= (uint32_t)((E->crc & m) == (E->cfg[CFG_CRCRES] & m)) << CD_CRCOK;
  v |= (uint32_t)E->cerr << CD_CERR;
  v |= (uint32_t)E->flag << CD_FLAG;
  v |= (uint32_t)c->snap_flag[pidx] << CD_FPREV;
  v |= (uint32_t)c->snap_flag[nidx] << CD_FNEXT;
  v |= (uint32_t)((c->go >> idx) & 1) << CD_GO;
  v |= (uint32_t)(E->sr >> 31) << CD_SRMSB;
  v |= (uint32_t)(E->sr & 1) << CD_SRLSB;
  v |= (uint32_t)vp << CD_P0;
  v |= (uint32_t)(vp ^ E->vpprev) << CD_E0;
  uint32_t l0 = lut_eval(E, 0, v), l1 = lut_eval(E, 1, v);
  v |= (l0 << CD_LUT0) | (l1 << CD_LUT1);
  return v;
}

/* ---------------- engine step (one tick) ---------------- */
/* PCCFG[25] S0, [26] S1, [27] DOUT: pin state before the first instruction (applied when
   PCCFG is written while stopped and at RUN), so enabling a pin never glitches the bus. */
static void engine_init_pins(pe_engine_t *E) {
  uint32_t p = E->cfg[CFG_PCCFG];
  E->s0 = (p >> 25) & 1;
  E->s1 = (p >> 26) & 1;
  E->dout = (p >> 27) & 1;
}

static void engine_init_run(pe_engine_t *E) {
  E->pc = E->cfg[CFG_PCCFG] & 0xff;
  engine_init_pins(E);
  E->dly = 0;
  E->sp = 0;
  E->orem = 0; /* SR starts empty: the first out with autopull loads a word */
  E->isc = 0;
  coder_sync(E);
  uint32_t period = ((E->cfg[CFG_DIV] >> 8) & 0xffff) * 256 + (E->cfg[CFG_DIV] & 0xff);
  if (period < PE_MIN_PERIOD) period = PE_MIN_PERIOD;
  E->acc = period - PE_MIN_PERIOD; /* second clock after RUN is the first tick (instruction fetch) */
  E->fhold = 1;
}

static uint8_t seq_pc(const pe_engine_t *E) {
  uint32_t pcc = E->cfg[CFG_PCCFG];
  if ((pcc >> 24) & 1 && E->pc == ((pcc >> 16) & 0xff)) return (pcc >> 8) & 0xff;
  return (uint8_t)(E->pc + 1);
}

/* Autopush: after an input bit, push a full word without stalling; overflow is sticky. */
static void in_done(pe_engine_t *E, pe_fifo_t *rxdst, int rx_full) {
  E->isc++;
  if (sh_apush(E) && E->isc >= sh_w(E)) {
    if (rx_full) E->ovf = 1;
    else fifo_push(rxdst, extract(E));
    E->isc = 0;
  }
}

static void engine_tick(pe_chip_t *c, int idx) {
  pe_engine_t *E = &c->e[idx];
  pe_engine_t *N = &c->e[(idx + 1) % PE_NUM_ENGINES];
  uint8_t vp = engine_vp(c, E);
  int emitted = 0;
  E->ticks++;

  if (E->dly) { E->dly--; goto end; }

  uint32_t ins = E->uc[E->pc];
  int flow = PE_F_FLOW(ins), cond = PE_F_COND(ins), imm = PE_F_IMM(ins);
  int pin = PE_F_PIN(ins), sh = PE_F_SHIFT(ins), ct = PE_F_CTR(ins), ax = PE_F_AUX(ins);

  /* 2. PIN field (every issue, incl. stalls) */
  if (pin & 0x10) { E->s1 = (pin >> 3) & 1; E->s0 = (pin >> 2) & 1; }
  if ((pin & 3) == 1) E->doe = 1;
  else if ((pin & 3) == 2) E->doe = 0;

  /* 3. condition (on start-of-tick state) */
  uint32_t cv = conditions(c, idx, vp);
  int cbit = (cv >> cond) & 1;
  if (flow == FL_WAITN) cbit = !cbit;

  /* 4. stalls */
  int link = (E->cfg[CFG_FIFOCFG] & 2) != 0;
  pe_fifo_t *rxdst = link ? &N->txf : &E->rxf;
  int rx_full = link ? c->snap_txf_n[(idx + 1) % PE_NUM_ENGINES] == PE_FIFO_DEPTH : fifo_full(rxdst);
  int need_apull = sh_apull(E) && (sh == SH_OUT || sh == SH_XFER) && E->orem == 0;
  if (((flow == FL_WAIT || flow == FL_WAITN) && !cbit) || (sh == SH_PULL && c->snap_txf_n[idx] == 0) ||
      (sh == SH_PUSH && rx_full) || (need_apull && c->snap_txf_n[idx] == 0)) {
    E->stalls++;
    goto end;
  }

  /* 5/6. SHIFT (may replay). Autopull refills SR before an out/xfer once a full word has gone. */
  if (need_apull) {
    E->sr = justify(E, fifo_pop(&E->txf), sh_w(E), sh_plen(E), sh_pval(E));
    E->orem = (uint8_t)(sh_w(E) + sh_plen(E));
  }
  switch (sh) {
  case SH_OUT: {
    int b = sr_outbit(E);
    emitted = 1;
    if (coder_tx(E, b)) { E->replays++; E->dly = PE_F_DLY(ins); goto end; } /* replay keeps 1+DLY ticks */
    sr_shift(E, sh_fill(E));
    if (E->orem) E->orem--;
    crc_bit(E, b);
    break;
  }
  case SH_IN: {
    int b = coder_decode(E, vp & 1);
    if (coder_destuff(E, b)) { E->replays++; E->dly = PE_F_DLY(ins); goto end; } /* replay keeps 1+DLY ticks */
    if (sh_split(E)) { /* split duplex: fill the slot vacated by the last out, no shift */
      if (sh_dir(E)) E->sr = (E->sr & 0x7fffffffu) | ((uint32_t)b << 31);
      else E->sr = (E->sr & ~1u) | (uint32_t)b;
    } else {
      sr_shift(E, b);
    }
    crc_bit(E, b);
    in_done(E, rxdst, rx_full);
    break;
  }
  case SH_XFER: {
    int b = sr_outbit(E);
    emitted = 1;
    int stuffed = coder_tx(E, b);
    int rb = coder_decode(E, vp & 1); /* readback; no destuff on xfer */
    if (stuffed) { E->replays++; E->dly = PE_F_DLY(ins); goto end; } /* replay keeps 1+DLY ticks */
    sr_shift(E, rb);
    if (E->orem) E->orem--;
    crc_bit(E, b);
    in_done(E, rxdst, rx_full);
    break;
  }
  case SH_PULL: E->sr = justify(E, fifo_pop(&E->txf), sh_w(E), sh_plen(E), sh_pval(E)); E->orem = (uint8_t)(sh_w(E) + sh_plen(E)); break;
  case SH_PUSH: fifo_push(rxdst, extract(E)); E->isc = 0; break;
  case SH_LDI: E->sr = justify(E, (uint32_t)imm, 8, 0, 0); E->orem = 8; break;
  case SH_CRCL: {
    int w = crc_w(E);
    E->sr = justify(E, (E->crc ^ E->cfg[CFG_CRCXOR]) & wmask(w), w, 0, 0);
    E->orem = (uint8_t)w;
    break;
  }
  default: break;
  }

  /* CTR */
  switch (ct) {
  case CT_DEC0: E->c0--; break;
  case CT_DEC1: E->c1--; break;
  case CT_DEC01: E->c0--; E->c1--; break;
  case CT_RLD0: E->c0 = (uint16_t)E->cfg[CFG_R0]; break;
  case CT_RLD1: E->c1 = (uint16_t)E->cfg[CFG_R1]; break;
  case CT_LDC0: E->c0 = (uint16_t)imm; break;
  case CT_LDC1: E->c1 = (uint16_t)imm; break;
  default: break;
  }

  /* AUX */
  switch (ax) {
  case AX_CRCINIT: E->crc = E->cfg[CFG_CRCINIT] & wmask(crc_w(E)); E->crc_en = 1; break;
  case AX_CRCOFF: E->crc_en = 0; break;
  case AX_CSYNC: coder_sync(E); E->isc = 0; break;
  case AX_FSET: E->flag = 1; break;
  case AX_FCLR: E->flag = 0; break;
  case AX_IRQ: E->irq = 1; break;
  case AX_MOVM: E->cfg[CFG_MATCH] = E->sr; break;
  default: break;
  }

  /* FLOW */
  {
    uint8_t seq = seq_pc(E);
    switch (flow) {
    case FL_JMP:
      if (cond == 0) E->pc = (uint8_t)imm;
      else E->pc = (uint8_t)(imm | (((cv >> CD_LUT1) & 1) << 1) | ((cv >> CD_LUT0) & 1)); /* disp */
      break;
    case FL_JC: E->pc = cbit ? (uint8_t)imm : seq; break;
    case FL_JNC: E->pc = !cbit ? (uint8_t)imm : seq; break;
    case FL_CALL:
      if (cond == 0) { E->stk[E->sp & 1] = seq; E->sp++; E->pc = (uint8_t)imm; }
      else { E->sp--; E->pc = E->stk[E->sp & 1]; } /* ret */
      break;
    default: E->pc = seq; break; /* NEXT, WAIT (satisfied) */
    }
  }
  E->dly = PE_F_DLY(ins);

end:
  if (cd_mode(E) == 2 && !emitted && E->half == 0) { E->dout ^= 1; E->half = 1; }
  E->vpprev = vp;
}

/* ---------------- outputs ---------------- */
static void compute_outputs(pe_chip_t *c) {
  uint8_t uo = 0, uio = 0, oe = 0;
  for (int p = 0; p < PE_NUM_OUTPINS; p++) {
    uint32_t cfg = c->pincfg[p];
    if (!((cfg >> 8) & 1) || (cfg & 3) >= PE_NUM_ENGINES) continue; /* ENG 3: no engine, pin unused */
    const pe_engine_t *E = &c->e[cfg & 3];
    int role = (cfg >> 2) & 3;
    int released = (role == 0 && !E->doe);
    int v;
    if (released) {
      v = (cfg >> 7) & 1; /* IDLE */
    } else {
      v = role == 0 ? E->dout : role == 1 ? E->s0 : role == 2 ? E->s1 : E->flag;
      if ((cfg >> 4) & 1) v ^= 1;
      if ((cfg >> 5) & 1) v &= E->s1;
    }
    if (p < 7) {
      uo |= (uint8_t)(v << p);
    } else {
      int b = p - 7, o;
      if ((cfg >> 6) & 1) { o = released ? 0 : !v; v = 0; } /* open drain */
      else o = !released;
      uio |= (uint8_t)(v << b);
      oe |= (uint8_t)(o << b);
    }
  }
  if (c->irqpin & 1) {
    int p = (c->irqpin >> 1) & 0xf, any = 0;
    for (int i = 0; i < PE_NUM_ENGINES; i++) any |= c->e[i].irq;
    if (p < 7) uo = (uint8_t)((uo & ~(1 << p)) | (any << p));
    else if (p < 15) {
      uio = (uint8_t)((uio & ~(1 << (p - 7))) | (any << (p - 7)));
      oe |= (uint8_t)(1 << (p - 7));
    }
  }
  c->uo_out = (uint8_t)((uo & 0x7f) | (c->hl.miso << 7));
  c->uio_out = uio;
  c->uio_oe = oe;
}

/* ---------------- public API ---------------- */
void pe_reset(pe_chip_t *c) {
  memset(c, 0, sizeof(*c));
  c->hl.prev_cs = 1;
  for (int i = 0; i < PE_NUM_ENGINES; i++) coder_sync(&c->e[i]);
  compute_outputs(c);
}

uint8_t pe_uio_pad(const pe_chip_t *c, uint8_t uio_ext) {
  return (uint8_t)((c->uio_out & c->uio_oe) | (uio_ext & ~c->uio_oe));
}

void pe_clock(pe_chip_t *c, uint8_t ui_in, uint8_t uio_ext) {
  /* All logic this clock sees sync2 as it was before the edge, exactly like RTL with a
     2-FF synchroniser: a pad value sampled at edge k first affects state at edge k+2. */
  uint16_t pads = (uint16_t)(ui_in | (pe_uio_pad(c, uio_ext) << 8));
  hostlink_pre(c);
  for (int i = 0; i < PE_NUM_ENGINES; i++) {
    c->snap_flag[i] = c->e[i].flag;
    c->snap_txf_n[i] = c->e[i].txf.n;
    c->snap_rxf_n[i] = c->e[i].rxf.n;
    c->snap_rxf_head[i] = c->e[i].rxf.n ? c->e[i].rxf.d[c->e[i].rxf.rd] : 0;
  }
  for (int i = 0; i < PE_NUM_ENGINES; i++) {
    pe_engine_t *E = &c->e[i];
    if (!((c->run >> i) & 1)) continue;
    uint32_t period = ((E->cfg[CFG_DIV] >> 8) & 0xffff) * 256 + (E->cfg[CFG_DIV] & 0xff);
    if (period < PE_MIN_PERIOD) period = PE_MIN_PERIOD;
    E->acc += 256;
    /* The clock after a tick fetches the next instruction, so a tick that falls due then
       (only possible after a DIV write while running) waits one clock. */
    int tick = E->acc >= period && !E->fhold;
    E->fhold = (uint8_t)tick;
    if (tick) { E->acc -= period; engine_tick(c, i); }
  }
  /* The host link acts on the same clock edge as the engines, so it sees start-of-clock
     state (snapshots) exactly like the RTL's single-edge register updates. */
  hostlink_post(c);
  c->sync2 = c->sync1;
  c->sync1 = pads;
  compute_outputs(c);
  c->cycle++;
}

void pe_write(pe_chip_t *c, uint16_t addr, uint32_t data) {
  if (addr == PE_A_CTRL) {
    uint8_t newrun = data & PE_ENG_MASK;
    for (int i = 0; i < PE_NUM_ENGINES; i++)
      if (((newrun >> i) & 1) && !((c->run >> i) & 1)) engine_init_run(&c->e[i]);
    c->run = newrun;
    c->go = (data >> 4) & PE_ENG_MASK;
  } else if (addr == PE_A_IRQCLR) {
    for (int i = 0; i < PE_NUM_ENGINES; i++) { if ((data >> i) & 1) c->e[i].irq = 0; if ((data >> (16 + i)) & 1) c->e[i].ovf = 0; }
  } else if (addr == PE_A_IRQPIN) {
    c->irqpin = data & 0x1f;
  } else if (addr >= PE_A_PINCFG && addr < PE_A_PINCFG + PE_NUM_OUTPINS) {
    c->pincfg[addr - PE_A_PINCFG] = data & 0x1ff;
  } else if (addr >= PE_A_ENG(0) && addr < PE_A_ENG(PE_NUM_ENGINES)) {
    int e = (addr >> 8) - 1, r = addr & 0xff;
    if (r == CFG_FIFO) {
      int prev = (e + PE_NUM_ENGINES - 1) % PE_NUM_ENGINES;
      int full = c->in_clock ? c->snap_txf_n[e] == PE_FIFO_DEPTH : fifo_full(&c->e[e].txf);
      if (!(c->e[prev].cfg[CFG_FIFOCFG] & 2) && !full) fifo_push(&c->e[e].txf, data);
    }
    else if (r < CFG_NREGS) {
      c->e[e].cfg[r] = data & pe_cfg_mask[r];
      if (r == CFG_PCCFG && !((c->run >> e) & 1)) engine_init_pins(&c->e[e]);
    }
  } else if (addr >= PE_A_UC(0) && addr < PE_A_UC(PE_NUM_ENGINES)) {
    int e = (addr - PE_A_UC(0)) >> 8;
    if (!((c->run >> e) & 1)) c->e[e].uc[addr & 0xff] = data;
  }
  compute_outputs(c);
}

static uint32_t read_internal(pe_chip_t *c, uint16_t addr, int pop) {
  if (addr == PE_A_ID) return PE_ID_VALUE;
  if (addr == PE_A_CTRL) return c->run | (uint32_t)c->go << 4;
  if (addr == PE_A_IRQPIN) return c->irqpin;
  if (addr == PE_A_STATUS) {
    uint32_t s = 0;
    for (int i = 0; i < PE_NUM_ENGINES; i++) {
      s |= (uint32_t)c->e[i].irq << i;
      s |= (uint32_t)fifo_empty(&c->e[i].txf) << (4 + i);
      s |= (uint32_t)!fifo_empty(&c->e[i].rxf) << (8 + i);
      s |= (uint32_t)fifo_full(&c->e[i].txf) << (12 + i);
      s |= (uint32_t)c->e[i].ovf << (16 + i);
    }
    return s;
  }
  if (addr >= PE_A_PINCFG && addr < PE_A_PINCFG + PE_NUM_OUTPINS) return c->pincfg[addr - PE_A_PINCFG];
  if (addr >= PE_A_ENG(0) && addr < PE_A_ENG(PE_NUM_ENGINES)) {
    int e = (addr >> 8) - 1, r = addr & 0xff;
    if (r == CFG_FIFO) {
      pe_fifo_t *f = &c->e[e].rxf;
      if (c->in_clock) { /* host link: decide on start-of-clock state */
        if (!pop) return c->snap_rxf_head[e];
        if (c->snap_rxf_n[e]) (void)fifo_pop(f);
        return 0;
      }
      if (!pop) return fifo_empty(f) ? 0 : f->d[f->rd];
      return fifo_pop(f);
    }
    if (r < CFG_NREGS) return c->e[e].cfg[r];
  }
  /* microcode is write-only from the host (single-port SRAM is busy fetching) */
  return 0;
}

uint32_t pe_read(pe_chip_t *c, uint16_t addr) { return read_internal(c, addr, 1); }

static int is_fifo_port(uint16_t addr) {
  return addr >= PE_A_ENG(0) && addr < PE_A_ENG(PE_NUM_ENGINES) && (addr & 0xff) == CFG_FIFO;
}

/* Host link SPI target, clocked from the synchronised pins (sync2). Mode 0, MSB first.
   Frame: cmd(8) addr(16) then 32-bit words (write) or 8 dummy bits + 32-bit words (read).
   Reads peek a word when its first bit is put on MISO and only commit a FIFO pop when the
   host samples that first bit, so ending a read early never loses FIFO data.
   Like the RTL, everything is decided on start-of-clock state: hostlink_pre() runs before
   the engines tick (edge detection, MISO, peeks) and hostlink_post() applies the bus
   write / pop afterwards with start-of-clock FIFO snapshots. */
static void hostlink_pre(pe_chip_t *c) {
  pe_hostlink_t *h = &c->hl;
  int sck = (c->sync2 >> 7) & 1, cs = (c->sync2 >> 6) & 1, mosi = (c->sync2 >> 5) & 1;
  h->pend = 0;
  if (cs) {
    h->nbits = 0;
    h->miso = 0;
  } else if (h->prev_cs) {
    h->nbits = 0; /* CSn fell: new frame */
    h->miso = 0;
  } else if (!h->prev_sck && sck) { /* rising edge: sample */
    h->shin = (h->shin << 1) | (uint32_t)mosi;
    h->nbits++;
    if (h->nbits >= 96) h->nbits -= 32; /* bounded: only n mod 32 and n < 8/24/32/64 matter */
    uint32_t n = h->nbits;
    if (n == 8) h->cmd = (uint8_t)h->shin;
    else if (n == 24) h->addr = (uint16_t)h->shin;
    else if (n > 24 && h->cmd == 0x02 && (n - 24) % 32 == 0) {
      h->pend = 1; h->pend_addr = h->addr; h->pend_data = h->shin;
      if (!is_fifo_port(h->addr)) h->addr++;
    } else if (n > 32 && h->cmd == 0x03) {
      uint32_t wb = (n - 33) % 32; /* bit index within word that host just sampled */
      if (wb == 0 && is_fifo_port(h->addr)) { h->pend = 2; h->pend_addr = h->addr; } /* commit pop */
      if (wb == 31 && !is_fifo_port(h->addr)) h->addr++;
    }
  } else if (h->prev_sck && !sck && h->cmd == 0x03 && h->nbits >= 32) { /* falling: drive next bit */
    uint32_t wb = (h->nbits - 32) % 32;
    if (wb == 0) h->shout = read_internal(c, h->addr, 0);
    h->miso = (uint8_t)((h->shout >> (31 - wb)) & 1);
  }
  h->prev_sck = (uint8_t)sck;
  h->prev_cs = (uint8_t)cs;
}

static void hostlink_post(pe_chip_t *c) {
  pe_hostlink_t *h = &c->hl;
  if (!h->pend) return;
  c->in_clock = 1;
  if (h->pend == 1) pe_write(c, h->pend_addr, h->pend_data);
  else (void)read_internal(c, h->pend_addr, 1);
  c->in_clock = 0;
  h->pend = 0;
}

int pe_load_image(pe_chip_t *c, int e, const char *path) {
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
