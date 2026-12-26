/* hermes_model.h - cycle-accurate golden model of the protocol emulator chip */
#ifndef HERMES_MODEL_H
#define HERMES_MODEL_H

#include <stdint.h>
#include "hermes_isa.h"

typedef struct {
  uint32_t d[PE_FIFO_DEPTH];
  int rd, n;
} pe_fifo_t;

typedef struct {
  /* config */
  uint32_t cfg[CFG_NREGS];
  uint32_t uc[PE_UC_WORDS];
  /* architectural state */
  uint8_t pc, stk[2], sp;
  uint32_t sr;
  uint16_t c0, c1;
  uint8_t dout, doe, s0, s1, flag;
  uint32_t crc;
  uint8_t crc_en;
  uint8_t nrzi_level, run, last, half, cerr;
  uint8_t dly;
  uint8_t orem, isc; /* bits left to shift out of SR (autopull) / bits in since last push (autopush) */
  uint8_t ovf;      /* sticky: autopush dropped data (RX FIFO full) */
  uint8_t vpprev;
  uint8_t irq;
  pe_fifo_t txf, rxf;
  /* divider */
  uint32_t acc;
  uint8_t fhold; /* 1 on the clock after a tick or RUN (instruction fetch): no tick then */
  /* stats / debug */
  uint64_t ticks, stalls, replays;
} pe_engine_t;

/* Host link: SPI target (mode 0) on ui_in[7]=SCK, ui_in[6]=CSn, ui_in[5]=MOSI, uo_out[7]=MISO */
typedef struct {
  uint8_t prev_sck, prev_cs;
  uint32_t nbits;  /* rising edges since CSn fell, kept in [0,95] (wraps 96 -> 64) */
  uint32_t shin;   /* MOSI shift register */
  uint8_t cmd;
  uint16_t addr;
  uint32_t shout;  /* MISO word being sent */
  uint8_t miso;
  int pend;           /* bus op decided this clock: 1 write, 2 FIFO pop */
  uint16_t pend_addr;
  uint32_t pend_data;
} pe_hostlink_t;

typedef struct {
  pe_engine_t e[PE_NUM_ENGINES];
  pe_hostlink_t hl;
  uint32_t pincfg[PE_NUM_OUTPINS];
  uint32_t irqpin;
  uint8_t run, go;
  /* input synchronisers: [15:8] uio pads, [7:0] ui_in */
  uint16_t sync1, sync2;
  /* outputs (combinational from state) */
  uint8_t uo_out, uio_out, uio_oe;
  /* start-of-clock snapshot of cross-engine state (so engine order doesn't matter) */
  uint8_t snap_flag[PE_NUM_ENGINES];
  int snap_txf_n[PE_NUM_ENGINES];
  int snap_rxf_n[PE_NUM_ENGINES];
  uint32_t snap_rxf_head[PE_NUM_ENGINES];
  int in_clock;
  uint64_t cycle;
} pe_chip_t;

extern const uint32_t pe_cfg_mask[CFG_NREGS];
void pe_reset(pe_chip_t *c);
void pe_write(pe_chip_t *c, uint16_t addr, uint32_t data);
uint32_t pe_read(pe_chip_t *c, uint16_t addr);
/* Advance one clock. ui_in: input pins. uio_ext: values driven externally onto uio
   pads where the chip is not driving (testbench resolves pull-ups / wired-AND).
   After the call, c->uo_out / uio_out / uio_oe hold the new outputs. */
void pe_clock(pe_chip_t *c, uint8_t ui_in, uint8_t uio_ext);
/* Pad value of uio given external drive (chip drive wins where oe=1). */
uint8_t pe_uio_pad(const pe_chip_t *c, uint8_t uio_ext);
/* Load an assembler image (hasm .img text) into engine e. Returns 0 on success. */
int pe_load_image(pe_chip_t *c, int e, const char *path);

#endif
