# HERMES golden model: build and run every testbench.  `make test` from the repo root.
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Imodel -Itest/model
BUILD ?= build
SRCS  := $(wildcard programs/*.hasm)
IMGS  := $(patsubst programs/%.hasm,$(BUILD)/%.img,$(SRCS))
TESTS := $(patsubst test/model/%.c,$(BUILD)/%,$(wildcard test/model/test_*.c))
MODEL := model/hermes_model.c model/hermes_model.h model/hermes_isa.h

all: test

$(BUILD)/%.img: programs/%.hasm tools/asm/hasm.py | $(BUILD)
	python3 tools/asm/hasm.py $< -o $@

$(BUILD)/test_%: test/model/test_%.c test/model/tb.h $(MODEL) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $< model/hermes_model.c

$(BUILD):
	mkdir -p $(BUILD)

test: $(IMGS) $(TESTS)
	@fail=0; for t in $(TESTS); do echo "== $$t"; ./$$t || fail=1; done; \
	python3 tools/asm/test_hasm.py || fail=1; \
	if [ $$fail = 0 ]; then echo "*** ALL TESTBENCHES PASS ***"; else echo "*** FAILURES ***"; exit 1; fi

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
