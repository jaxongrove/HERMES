// hermes_defs.vh - ISA constants (docs/hermes_isa.md v0.4). Keep in sync with model/hermes_isa.h.
/* verilator lint_off UNUSEDPARAM */
localparam FL_NEXT = 3'd0, FL_JMP = 3'd1, FL_JC = 3'd2, FL_JNC = 3'd3,
           FL_WAIT = 3'd4, FL_WAITN = 3'd5, FL_CALL = 3'd6, FL_RSVD = 3'd7;
localparam SH_NONE = 3'd0, SH_OUT = 3'd1, SH_IN = 3'd2, SH_XFER = 3'd3,
           SH_PULL = 3'd4, SH_PUSH = 3'd5, SH_LDI = 3'd6, SH_CRCL = 3'd7;
localparam CT_NONE = 3'd0, CT_DEC0 = 3'd1, CT_DEC1 = 3'd2, CT_DEC01 = 3'd3,
           CT_RLD0 = 3'd4, CT_RLD1 = 3'd5, CT_LDC0 = 3'd6, CT_LDC1 = 3'd7;
localparam AX_NONE = 3'd0, AX_CRCINIT = 3'd1, AX_CRCOFF = 3'd2, AX_CSYNC = 3'd3,
           AX_FSET = 3'd4, AX_FCLR = 3'd5, AX_IRQ = 3'd6, AX_MOVM = 3'd7;
localparam CFG_DIV = 5'h00, CFG_SHIFT = 5'h01, CFG_CODER = 5'h02, CFG_CRCPOLY = 5'h03,
           CFG_CRCINIT = 5'h04, CFG_CRCXOR = 5'h05, CFG_CRCRES = 5'h06, CFG_CRCCFG = 5'h07,
           CFG_MATCH = 5'h08, CFG_MMASK = 5'h09, CFG_R0 = 5'h0A, CFG_R1 = 5'h0B,
           CFG_LUT0 = 5'h0C, CFG_LUT1 = 5'h0D, CFG_LUTX = 5'h0E, CFG_PCCFG = 5'h0F,
           CFG_FIFOCFG = 5'h10, CFG_VPSEL = 5'h11;
localparam [31:0] HERMES_ID = 32'h48524D05;
/* verilator lint_on UNUSEDPARAM */
