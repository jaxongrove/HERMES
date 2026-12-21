#!/bin/sh
# Formal checks with Yosys' built-in SAT solver (no external tools): k-induction proofs of the
# `ifdef FORMAL properties in src/hermes_fifo.v and src/hermes_hostlink.v.
#   sh formal/run.sh       (from the repo root; also `make formal`)
set -e
mkdir -p build
prove() { # top, log, sources...
  top=$1; log=$2; shift 2
  yosys -q -l "$log" -p "
    read_verilog -formal $*
    prep -top $top
    async2sync
    flatten
    memory_map
    opt_clean
    sat -tempinduct -prove-asserts -set-init-zero -seq 1 -maxsteps 20 -verify
  " >/dev/null
  echo "FORMAL $top: PROVED ($(grep -c 'Base case for induction length' "$log") induction steps)"
}
prove fifo_formal build/formal_fifo.log src/hermes_fifo.v formal/fifo_formal.v
prove hostlink_formal build/formal_hostlink.log src/hermes_hostlink.v formal/hostlink_formal.v
