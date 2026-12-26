/* hermes_isa.h - VLIW protocol engine ISA definitions (spec: docs/hermes_isa.md) */
#ifndef HERMES_ISA_H
#define HERMES_ISA_H

#include <stdint.h>

#define PE_NUM_ENGINES 3
#define PE_ENG_MASK ((1u << PE_NUM_ENGINES) - 1) /* CTRL/STATUS bits that exist */
#define PE_UC_WORDS 256
#define PE_FIFO_DEPTH 4
#define PE_NUM_OUTPINS 15 /* uo_out[0..6], uio[0..7] */

/* Instruction fields */
#define PE_F_FLOW(i) (((i) >> 29) & 0x7)
#define PE_F_COND(i) (((i) >> 24) & 0x1f)
#define PE_F_IMM(i) (((i) >> 16) & 0xff)
#define PE_F_PIN(i) (((i) >> 11) & 0x1f)
#define PE_F_SHIFT(i) (((i) >> 8) & 0x7)
#define PE_F_CTR(i) (((i) >> 5) & 0x7)
#define PE_F_AUX(i) (((i) >> 2) & 0x7)
#define PE_F_DLY(i) ((i) & 0x3)

/* v0.2: JMP with COND!=0 is a 4-way dispatch; CALL with COND!=0 is RET; WAITN = wait for !cond. */
enum pe_flow { FL_NEXT, FL_JMP, FL_JC, FL_JNC, FL_WAIT, FL_WAITN, FL_CALL, FL_RSVD };
enum pe_shift { SH_NONE, SH_OUT, SH_IN, SH_XFER, SH_PULL, SH_PUSH, SH_LDI, SH_CRCL };
enum pe_ctr { CT_NONE, CT_DEC0, CT_DEC1, CT_DEC01, CT_RLD0, CT_RLD1, CT_LDC0, CT_LDC1 };
enum pe_aux { AX_NONE, AX_CRCINIT, AX_CRCOFF, AX_CSYNC, AX_FSET, AX_FCLR, AX_IRQ, AX_MOVM };

enum pe_cond {
  CD_ONE = 0, CD_LUT0, CD_LUT1, CD_C0Z, CD_C1Z, CD_MATCH, CD_TXE, CD_RXF,
  CD_CRCOK, CD_CERR, CD_FLAG, CD_FPREV, CD_FNEXT, CD_GO, CD_SRMSB, CD_SRLSB,
  CD_P0 = 16, /* .. 23 */
  CD_E0 = 24  /* .. 31 */
};

/* Engine config register offsets */
enum pe_cfg {
  CFG_DIV = 0x00, CFG_SHIFT, CFG_CODER, CFG_CRCPOLY, CFG_CRCINIT, CFG_CRCXOR,
  CFG_CRCRES, CFG_CRCCFG, CFG_MATCH, CFG_MMASK, CFG_R0, CFG_R1, CFG_LUT0,
  CFG_LUT1, CFG_LUTX, CFG_PCCFG, CFG_FIFOCFG, CFG_VPSEL,
  CFG_NREGS,
  CFG_FIFO = 0x3f
};

/* Global address map */
#define PE_A_ID 0x0000
#define PE_A_CTRL 0x0001
#define PE_A_STATUS 0x0002
#define PE_A_IRQCLR 0x0003
#define PE_A_IRQPIN 0x0004
#define PE_A_PINCFG 0x0010 /* .. 0x001e */
#define PE_A_ENG(e) (0x0100u * ((e) + 1))
#define PE_A_UC(e) (0x1000u + 0x100u * (e))
#define PE_ID_VALUE 0x48524D05u /* "HRM" v5 */
/* Minimum tick period in 1/256 clocks (v0.5: 2 clocks; the RTL latches each
 * instruction from the SRAM one clock before it executes). */
#define PE_MIN_PERIOD 512u

#endif
