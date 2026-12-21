# HERMES: golden model, RTL and their testbenches.  `make test` from the repo root.
#   make test-model   C golden model testbenches + assembler tests
#   make formal       k-induction proofs of the FIFO and host-link properties (Yosys SAT)
#   make test-rtl     RTL lint, every model testbench re-run in lockstep (model vs Verilated RTL),
#                     random-program fuzzing, and the pin-level Tiny Tapeout test (Icarus)
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Imodel -Itest/model
BUILD ?= build
SRCS  := $(wildcard programs/*.hasm)
IMGS  := $(patsubst programs/%.hasm,$(BUILD)/%.img,$(SRCS))
TESTS := $(patsubst test/model/%.c,$(BUILD)/%,$(wildcard test/model/test_*.c))
MODEL := model/hermes_model.c model/hermes_model.h model/hermes_isa.h

all: test

test: test-model test-rtl formal
	@echo "*** ALL TESTBENCHES PASS (model + RTL) ***"

$(BUILD)/%.img: programs/%.hasm tools/asm/hasm.py | $(BUILD)
	python3 tools/asm/hasm.py $< -o $@

$(BUILD)/test_%: test/model/test_%.c test/model/tb.h $(MODEL) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $< model/hermes_model.c

$(BUILD):
	mkdir -p $(BUILD)

test-model: $(IMGS) $(TESTS)
	@fail=0; for t in $(TESTS); do echo "== $$t"; ./$$t || fail=1; done; \
	python3 tools/asm/test_hasm.py || fail=1; \
	if [ $$fail = 0 ]; then echo "*** MODEL TESTBENCHES PASS ***"; else echo "*** FAILURES ***"; exit 1; fi

# ---------------------------------------------------------------- RTL
VERILATOR ?= verilator
IVERILOG  ?= iverilog
CXX       ?= g++
RTL_SRC   := src/hermes_core.v src/hermes_hostlink.v src/hermes_engine.v src/hermes_fifo.v src/hermes_sram.v
RTL_ALL   := src/tt_um_hermes.v $(RTL_SRC) src/hermes_defs.vh
RB        := $(BUILD)/rtl
VROOT      = $(shell $(VERILATOR) --getenv VERILATOR_ROOT)/include
RENAME    := -Dpe_reset=model_pe_reset -Dpe_write=model_pe_write -Dpe_read=model_pe_read \
             -Dpe_clock=model_pe_clock -Dpe_load_image=model_pe_load_image -Dpe_uio_pad=model_pe_uio_pad
LS_TESTS  := $(patsubst test/model/test_%.c,$(RB)/ls_%,$(wildcard test/model/test_*.c))
VLIB      := $(RB)/vcore/libVhermes_core.a
LS_OBJS   := $(RB)/model.o $(RB)/lockstep.o $(VLIB) $(RB)/vcore/libverilated.a
FUZZ_SEEDS ?= 400
FUZZ_CLOCKS ?= 5000

rtl-lint:
	$(VERILATOR) --lint-only -Wall -Wno-DECLFILENAME -Wno-UNUSEDPARAM -Isrc --top-module tt_um_hermes $(filter %.v,$(RTL_ALL))

$(VLIB): $(RTL_ALL) | $(BUILD)
	$(VERILATOR) --cc --build -O2 -j 4 --public-flat-rw -Wno-fatal -Wno-lint -Wno-style -Isrc \
	  --top-module hermes_core -Mdir $(RB)/vcore $(RTL_SRC) >/dev/null

# Verilator builds libverilated.a together with the model library
$(RB)/vcore/libverilated.a: $(VLIB)
	@:

$(RB)/model.o: $(MODEL) | $(BUILD)
	@mkdir -p $(RB)
	$(CC) -std=c99 -O2 -Imodel $(RENAME) -c model/hermes_model.c -o $@

$(RB)/lockstep.o: test/rtl/lockstep.cpp $(VLIB) model/hermes_model.h model/hermes_isa.h
	$(CXX) -std=c++17 -O2 -Imodel -I$(RB)/vcore -I$(VROOT) -I$(VROOT)/vltstd $(RENAME) -c $< -o $@

$(RB)/ls_%: test/model/test_%.c test/model/tb.h $(LS_OBJS)
	$(CC) $(CFLAGS) -c $< -o $@.o
	$(CXX) -o $@ $@.o $(LS_OBJS) -pthread

$(RB)/fuzz: test/rtl/fuzz.c $(LS_OBJS)
	$(CC) $(CFLAGS) -c $< -o $@.o
	$(CXX) -o $@ $@.o $(LS_OBJS) -pthread

$(RB)/tb_tt: test/rtl/tb_tt.v $(RTL_ALL)
	@mkdir -p $(RB)
	$(IVERILOG) -g2005 -Wall -Isrc -o $@ test/rtl/tb_tt.v $(filter %.v,$(RTL_ALL))

test-rtl: rtl-lint $(IMGS) $(LS_TESTS) $(RB)/fuzz $(RB)/tb_tt
	@fail=0; for t in $(LS_TESTS); do echo "== lockstep $$t"; ./$$t || fail=1; done; \
	echo "== fuzz"; ./$(RB)/fuzz $(FUZZ_SEEDS) $(FUZZ_CLOCKS) || fail=1; \
	echo "== tiny tapeout top, pin level (icarus)"; vvp -n $(RB)/tb_tt | tee $(RB)/tb_tt.log; \
	grep -q "TB_TT PASS" $(RB)/tb_tt.log || fail=1; \
	if [ $$fail = 0 ]; then echo "*** RTL TESTBENCHES PASS ***"; else echo "*** RTL FAILURES ***"; exit 1; fi

clean:
	rm -rf $(BUILD)

# ---------------------------------------------------------------- synthesis / gate level
# make synth: Yosys to IHP SG13G2 cells (fetches the needed PDK views), area report in build/synth/stat.txt
# make gl-test: the pin-level testbench on the synthesised netlist with IHP cell + SRAM models
SB  := $(BUILD)/synth
PDK := $(BUILD)/pdk

$(PDK)/.fetched: synth/fetch_ihp.sh
	sh synth/fetch_ihp.sh $(PDK) && touch $@

$(SB)/tt_um_hermes_gl.v: synth/synth.ys $(RTL_ALL) $(PDK)/.fetched
	@mkdir -p $(SB)
	yosys -q -l $(SB)/yosys.log synth/synth.ys
	@grep -E "Number of cells|dfrbpq|Chip area" $(SB)/stat.txt

synth: $(SB)/tt_um_hermes_gl.v

$(SB)/tb_gl: test/rtl/tb_tt.v $(SB)/tt_um_hermes_gl.v synth/gl_cells.py
	python3 synth/gl_cells.py $(PDK)/sg13cmos5l_stdcell.v $(SB)/sg13cmos5l_stdcell_sim.v
	$(IVERILOG) -g2005 -DGL -DFUNCTIONAL -o $@ test/rtl/tb_tt.v $(SB)/tt_um_hermes_gl.v $(PDK)/sg13cmos5l_udp.v \
	  $(SB)/sg13cmos5l_stdcell_sim.v $(PDK)/RM_IHPSG13_1P_256x32_c2_bm_bist.v $(PDK)/RM_IHPSG13_1P_core_behavioral_bm_bist.v 2>/dev/null

# make sta: timing-driven synthesis (slow lib, 60 MHz target) + OpenSTA in 3 corners and 3 wire-load
# assumptions; summary in build/synth/sta_summary.txt. Needs OpenSTA: STA=path, or synth/build_opensta.sh.
STA ?= $(firstword $(wildcard build/tools/OpenSTA/build/sta) $(shell which sta 2>/dev/null) sta)
$(SB)/tt_um_hermes_t.v: synth/synth_timing.ys synth/abc_timing.script $(RTL_ALL) $(PDK)/.fetched
	@mkdir -p $(SB)
	yosys -q -l $(SB)/yosys_t.log synth/synth_timing.ys

sta: $(SB)/tt_um_hermes_t.v synth/sta.tcl synth/sta_report.tcl synth/sta_buffer.tcl
	@echo "source synth/sta.tcl; source synth/sta_report.tcl" > $(SB)/sta_run.tcl
	@: > $(SB)/sta_summary.txt
	@for c in slow typ fast; do for wl in none 10k 30k; do \
	  if [ $$wl = none ]; then W=; else W="WIRELOAD=$$wl"; fi; \
	  env QUIET=1 CORNER=$$c $$W $(STA) -no_init -exit $(SB)/sta_run.tcl 2>&1 | grep RESULT | \
	    sed "s/^RESULT/$$c wireload=$$wl/" >> $(SB)/sta_summary.txt; done; done
	@cat $(SB)/sta_summary.txt
	@! grep -E "setup_reg2reg +-|setup_to_sram +-" $(SB)/sta_summary.txt | grep -q "wireload=none"

gl-test: $(IMGS) $(SB)/tb_gl
	vvp -n $(SB)/tb_gl | tee $(SB)/tb_gl.log; grep -q "TB_TT PASS" $(SB)/tb_gl.log

formal: src/hermes_fifo.v src/hermes_hostlink.v formal/run.sh
	sh formal/run.sh

.PHONY: formal all test test-model test-rtl rtl-lint synth gl-test sta clean
