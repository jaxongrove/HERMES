# Golden-model build and tests. Run `make test` from this directory.
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Imodel
BUILD ?= build
PROGS := $(patsubst %.hasm,%.img,$(wildcard programs/*.hasm))

all: test

programs/%.img: programs/%.hasm tools/asm/hasm.py
	python3 tools/asm/hasm.py $< -o $@

$(BUILD)/test_uart_spi: test/model/test_uart_spi.c model/hermes_model.c model/hermes_model.h model/hermes_isa.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ test/model/test_uart_spi.c model/hermes_model.c

$(BUILD)/test_v02: test/model/test_v02.c model/hermes_model.c model/hermes_model.h model/hermes_isa.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ test/model/test_v02.c model/hermes_model.c

test: $(PROGS) $(BUILD)/test_uart_spi $(BUILD)/test_v02
	$(BUILD)/test_uart_spi
	$(BUILD)/test_v02

clean:
	rm -rf $(BUILD) programs/*.img

.PHONY: all test clean
