/* fuzz.c - random-program differential test: model vs RTL in lockstep.
 *
 * Every seed builds a random chip setup (all 4 engines: random microcode, random config,
 * random pin crossbar and IRQ pin), starts a random set of engines and then runs random
 * pin stimulus mixed with random bus traffic (FIFO writes/reads, config and CTRL writes while
 * running, IRQ clears, microcode writes). ui_in[7:5] also carry random host-link SPI traffic,
 * so random frames hit the bus through the real host link too. The lockstep harness
 * (lockstep.cpp) compares pins and all architectural state after every clock and bus op.
 *
 * usage: fuzz [seeds] [clocks-per-seed] [first-seed]
 */
#include <stdio.h>
#include <stdlib.h>

#include "hermes_model.h"

static uint64_t rs;
static uint32_t rnd(void) { /* xorshift64* */
  rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
  return (uint32_t)((rs * 0x2545F4914F6CDD1Dull) >> 32);
}
static uint32_t rn(uint32_t n) { return rnd() % n; }

static pe_chip_t C;

/* A random but "lively" instruction: mostly sequential flow, frequent shifts, sane DLY. */
static uint32_t rand_ins(void) {
  uint32_t w = rnd();
  uint32_t flow;
  switch (rn(20)) {
  case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: flow = FL_NEXT; break;
  case 9: case 10: flow = FL_JMP; break;
  case 11: case 12: flow = FL_JC; break;
  case 13: case 14: flow = FL_JNC; break;
  case 15: flow = rn(2) ? FL_WAIT : FL_WAITN; break;
  case 16: case 17: flow = FL_CALL; break;
  default: flow = rn(2) ? FL_RSVD : FL_NEXT; break;
  }
  w = (w & 0x1fffffffu) | flow << 29;
  if (rn(3) == 0) w &= ~(0x1fu << 24); /* COND 0: plain jmp / call / wait(ONE) */
  if (rn(2)) w &= ~3u;                 /* DLY 0 half of the time */
  if (flow == FL_JMP || flow == FL_JC || flow == FL_JNC || flow == FL_CALL) /* keep targets near */
    w = (w & ~(0xffu << 16)) | (rn(24) << 16);
  return w;
}

static uint32_t rand_cfg(int r) {
  switch (r) {
  case CFG_DIV: { /* mostly fast: period 1..4 clocks, sometimes fractional */
    uint32_t i = rn(4), f = rn(3) == 0 ? rn(256) : 0;
    return (i << 8) | f;
  }
  case CFG_CODER: return rnd() & 0x7ff;
  case CFG_CRCCFG: return rnd() & 0x5f;
  case CFG_R0: case CFG_R1: return rn(40);
  case CFG_PCCFG: return (rnd() & 0x0f000000u) | rn(24) << 16 | rn(24) << 8 | rn(16);
  case CFG_FIFOCFG: return rn(4) == 0 ? 2 : 0;
  case CFG_VPSEL: return rnd();
  default: return rnd();
  }
}

static void bus_op(void) {
  int e = (int)rn(PE_NUM_ENGINES + 1); /* includes the absent engine 3 */
  switch (rn(12)) {
  case 0: case 1: case 2: pe_write(&C, (uint16_t)(PE_A_ENG(e) + CFG_FIFO), rnd()); break;
  case 3: case 4: (void)pe_read(&C, (uint16_t)(PE_A_ENG(e) + CFG_FIFO)); break;
  case 5: (void)pe_read(&C, (uint16_t)rn(0x20)); break;                      /* globals */
  case 6: { int r = (int)rn(CFG_NREGS); pe_write(&C, (uint16_t)(PE_A_ENG(e) + r), rand_cfg(r)); break; }
  case 7: (void)pe_read(&C, (uint16_t)(PE_A_ENG(e) + rn(64))); break;
  case 8: pe_write(&C, PE_A_IRQCLR, rnd()); break;
  case 9: pe_write(&C, PE_A_CTRL, rnd() & 0xff); break;
  case 10: pe_write(&C, (uint16_t)(PE_A_UC(e) + rn(24)), rand_ins()); break;
  default: pe_write(&C, (uint16_t)(PE_A_PINCFG + rn(16)), rnd()); break;
  }
}

int main(int argc, char **argv) {
  int seeds = argc > 1 ? atoi(argv[1]) : 100;
  int clocks = argc > 2 ? atoi(argv[2]) : 3000;
  int first = argc > 3 ? atoi(argv[3]) : 1;
  unsigned long long total_ticks = 0, total_stalls = 0, total_replays = 0;
  for (int sd = first; sd < first + seeds; sd++) {
    rs = 0x9E3779B97F4A7C15ull * (uint64_t)sd + 1;
    pe_reset(&C);
    for (int e = 0; e <= PE_NUM_ENGINES; e++) { /* one past the last engine: writes there must be ignored */
      for (int r = 0; r < CFG_NREGS; r++) pe_write(&C, (uint16_t)(PE_A_ENG(e) + r), rand_cfg(r));
      int n = 24 + (int)rn(8);
      for (int a = 0; a < n; a++) pe_write(&C, (uint16_t)(PE_A_UC(e) + a), rand_ins());
      for (int k = 0; k < (int)rn(5); k++) pe_write(&C, (uint16_t)(PE_A_ENG(e) + CFG_FIFO), rnd());
    }
    for (int p = 0; p < 15; p++) pe_write(&C, (uint16_t)(PE_A_PINCFG + p), rnd());
    pe_write(&C, PE_A_IRQPIN, rnd());
    pe_write(&C, PE_A_CTRL, 0x0f | (rnd() & 0xf0));
    uint8_t ui = (uint8_t)rnd(), ext = (uint8_t)rnd();
    int host_activity = rn(2); /* half of the seeds keep CSn high (host link idle) */
    for (int t = 0; t < clocks; t++) {
      if (rn(4) == 0) ui ^= (uint8_t)(1u << rn(8));
      if (rn(4) == 0) ext ^= (uint8_t)(1u << rn(8));
      if (!host_activity) ui |= 0x40;
      if (rn(6) == 0) bus_op();
      pe_clock(&C, ui, ext);
    }
    for (int e = 0; e < PE_NUM_ENGINES; e++) {
      total_ticks += C.e[e].ticks;
      total_stalls += C.e[e].stalls;
      total_replays += C.e[e].replays;
    }
  }
  printf("fuzz: %d seeds x %d clocks: %llu engine ticks (%llu stalls, %llu replays), model == RTL\n", seeds,
         clocks, total_ticks, total_stalls, total_replays);
  return 0;
}
