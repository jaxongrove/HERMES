#!/usr/bin/env python3
"""RTL mutation testing: inject known bugs into the Verilog and check that the RTL verification
(lockstep model-vs-RTL testbenches, random fuzzing, pin-level Icarus test) catches each one.
Usage: python3 tools/rtl_mutation_test.py [mutant names...]   (needs `make test-rtl` built once)."""
import os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
B = 'build/rtlmut'
RTL = ['hermes_core.v', 'hermes_hostlink.v', 'hermes_engine.v', 'hermes_fifo.v', 'hermes_sram.v']
muts = {  # name: (file, original, mutated)
 'fifo_order':   ('hermes_fifo.v', "wire [1:0] wr = rd + n[1:0];", "wire [1:0] wr = rd + n[1:0] + 2'd1;"),
 # (Dropping the FIFO's own full check is an equivalent mutant: every writer already checks the
 #  level first, host via STATUS logic, engines via the stall / OVF rules.)
 'fifo_wr_full': ('hermes_fifo.v', "always @(posedge clk) if (n != 3'd4) mem[wr] <= din;", "always @(posedge clk) mem[wr] <= din;"),
 'fifo_empty':   ('hermes_fifo.v', "assign head  = (n == 3'd0) ? 32'd0 : mem[rd];", "assign head  = mem[rd];"),
 'justify_pre':  ('hermes_engine.v', "pre     = {29'd0, pval & ~(3'b111 << plen)};", "pre     = {29'd0, pval};"),
 'justify_msb':  ('hermes_engine.v', "if (len <= 6'd32) begin", "if (len < 6'd32) begin"),
 'crc_refl':     ('hermes_engine.v', "if (crc_refl) begin fb = bit_in ^ crc_n[0];", "if (crc_refl) begin fb = crc_n[0];"),
 'nrzi':         ('hermes_engine.v', "2'd1: begin if (x == cd_t) nrzi_n = ~nrzi_n;", "2'd1: begin if (x != cd_t) nrzi_n = ~nrzi_n;"),
 'stuff_can':    ('hermes_engine.v', "begin last_n = ~last_n; coder_emit(last_n); run_cnt_n = 8'd1; stf = 1'b1; end", "begin coder_emit(last_n); run_cnt_n = 8'd1; stf = 1'b1; end"),
 'man_half':     ('hermes_engine.v', "if (cd_mode == 2'd2 && !emitted && !half_n) begin dout_n = ~dout_n; half_n = 1'b1; end", "if (cd_mode == 2'd2 && !emitted && !half_n) begin half_n = 1'b1; end"),
 'lut_sel3':     ('hermes_engine.v', "li1 = {cv_base[c_lutx[9:5]]", "li1 = {cv_base[c_lutx[4:0]]"),
 'edge':         ('hermes_engine.v', "cv_base = {vp ^ vpprev, vp,", "cv_base = {vp, vp,"),
 'waitn':        ('hermes_engine.v', "if (f_flow == FL_WAITN) cbit = ~cbit;", ""),
 'replay_dly':   ('hermes_engine.v', "dly_n = f_dly;   // issue", "if (!replay) dly_n = f_dly;   // issue"),
 'apush_ovf':    ('hermes_engine.v', "if (rx_full) ovf_n = 1'b1;", "if (rx_full) ovf_n = 1'b0;"),
 'split':        ('hermes_engine.v', "if (sh_lsb) sr_n[31] = rb; else sr_n[0] = rb;", "if (sh_lsb) sr_n[31] = rb; else sr_n = {sr_n[30:0], rb};"),
 'pd_split':     ('hermes_engine.v', "if (sh_lsb) pd_src[31] = pd_rb; else pd_src[0] = pd_rb;", "pd_src = shifted(sr, pd_rb);"),
 'pd_nrzi':      ('hermes_engine.v', "(f_shift == SH_XFER && cd_mode == 2'd1 && pd_b == cd_t) ? ~nrzi_level : nrzi_level;", "nrzi_level;"),
 'pd_apull':     ('hermes_engine.v', "wire [31:0] pd_sra   = pd_apull ? ja_out : sr;", "wire [31:0] pd_sra   = sr;"),
 'apull_orem':   ('hermes_engine.v', "if (is_tx && orem_n != 6'd0) orem_n = orem_n - 6'd1;", "if (is_tx && orem_n > 6'd1) orem_n = orem_n - 6'd1;"),
 'call_ring':    ('hermes_engine.v', "if (sp) stk1_n = seq; else stk0_n = seq;", "stk0_n = seq;"),
 'div_frac':     ('hermes_engine.v', "wire [24:0] acc_inc = acc + 25'd256;", "wire [24:0] acc_inc = acc + 25'd257;"),
 'init_pins':    ('hermes_engine.v', "s0 <= pccfg_new[0];", "s0 <= 1'b0;"),
 'match':        ('hermes_engine.v', "((sr ^ c_match) & c_mmask) == 32'd0", "(sr ^ c_match) == 32'd0"),
 'movm':         ('hermes_engine.v', "AX_MOVM:    match_n = sr_n;", "AX_MOVM:    match_n = sr;"),
 'wrap':         ('hermes_engine.v', "seq = (c_pccfg[24] && pc == c_pccfg[23:16])", "seq = (c_pccfg[24] && pc == c_pccfg[15:8])"),
 'od':           ('hermes_core.v', "if (c[6]) begin o = released ? 1'b0 : ~v; v = 1'b0; end", "if (c[6]) begin o = ~v; v = 1'b0; end"),
 'gate':         ('hermes_core.v', "if (c[5]) v = v & x_s1[ei];", "if (c[5]) v = v & x_s0[ei];"),
 'hl_fifo_range': ('hermes_hostlink.v', "(addr[11:8] <= 4'h3)", "(addr[11:8] <= 4'h4)"),
 'eng3_pin':     ('hermes_core.v', "if (c[8] && c[1:0] < NENG) begin", "if (c[8]) begin"),
 'irqpin':       ('hermes_core.v', "oe[irq_uio]  = 1'b1;", ""),
 'link_block':   ('hermes_core.v', ".txf_hpush(bus_we && a_fifo && sel && !e_rxlink[PREV] && e_txf_n[g] != 3'd4)", ".txf_hpush(bus_we && a_fifo && sel && e_txf_n[g] != 3'd4)"),
 'flag_nbr':     ('hermes_core.v', ".fprev(e_flag[PREV]), .fnext(e_flag[NEXT]),", ".fprev(e_flag[NEXT]), .fnext(e_flag[PREV]),"),
 'status':       ('hermes_core.v', "assign status[12 + g] = e_txf_n[g] == 3'd4;", "assign status[12 + g] = e_txf_n[g] == 3'd3;"),
 'sync_latency': ('hermes_core.v', "      sync2 <= sync1;\n", "      sync2 <= {uio_in, ui_in};\n"),
 'hl_autoinc':   ('hermes_hostlink.v', "wire       addr_inc = rise && !is_fifo && (wr_word || rd_last);", "wire       addr_inc = rise && (wr_word ? !is_fifo : rd_last);"),
 'hl_pop':       ('hermes_hostlink.v', "assign bus_pop   = en && rd_first && is_fifo;", "assign bus_pop   = en && rd_last && is_fifo;"),
 'fetch_hold':   ('hermes_engine.v', "wire        tick = run & en & ~fhold & (acc_inc >= period);", "wire        tick = run & en & (acc_inc >= period);"),
 'min_period':   ('hermes_engine.v', "(period_raw < 25'd512) ? 25'd512 : period_raw;", "(period_raw < 25'd256) ? 25'd256 : period_raw;"),
 'rsel_stale':   ('hermes_core.v', "cfg_ra_q <= cfg_hit(hl_addr_n) ? hl_addr_n[4:0] : 5'd31;", "cfg_ra_q <= cfg_hit(hl_addr) ? hl_addr[4:0] : 5'd31;"),
 'rsel_eng':     ('hermes_core.v', "for (r = 0; r < NENG; r = r + 1) if (cfg_rs[r]) rd = e_cfg_rdata[r];", "for (r = 0; r < NENG; r = r + 1) if (cfg_rs[r]) rd = e_cfg_rdata[0];"),
 'hl_wrap':      ('hermes_hostlink.v', "wire [6:0] n       = (n_inc == 7'd96) ? 7'd64 : n_inc;", "wire [6:0] n       = (n_inc == 7'd96) ? 7'd32 : n_inc;"),
}
VROOT = subprocess.run(['verilator', '--getenv', 'VERILATOR_ROOT'], capture_output=True, text=True).stdout.strip() + '/include'
RENAME = ('-Dpe_reset=model_pe_reset -Dpe_write=model_pe_write -Dpe_read=model_pe_read -Dpe_clock=model_pe_clock '
          '-Dpe_load_image=model_pe_load_image -Dpe_uio_pad=model_pe_uio_pad').split()
tests = sorted(t[5:-2] for t in os.listdir('test/model') if t.startswith('test_') and t.endswith('.c'))

def sh(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)

def build(rtl_dir):
    v = sh(['verilator', '--cc', '--build', '-O1', '-j', '4', '--public-flat-rw', '-Wno-fatal', '-Wno-lint',
            '-Wno-style', f'-I{rtl_dir}', '--top-module', 'hermes_core', '-Mdir', f'{B}/vcore'] +
           [f'{rtl_dir}/{f}' for f in RTL])
    if v.returncode: return False
    libs = [f'{B}/vcore/libVhermes_core.a', f'{B}/vcore/libverilated.a']
    if sh(['g++', '-std=c++17', '-O1', '-Imodel', f'-I{B}/vcore', f'-I{VROOT}', f'-I{VROOT}/vltstd'] + RENAME +
          ['-c', 'test/rtl/lockstep.cpp', '-o', f'{B}/lockstep.o']).returncode: return False
    objs = ['build/rtl/model.o', f'{B}/lockstep.o'] + libs
    for t, src in [('fuzz', 'test/rtl/fuzz.c')] + [('ls_' + t, f'test/model/test_{t}.c') for t in tests]:
        if sh(['gcc', '-std=c99', '-O1', '-w', '-Imodel', '-Itest/model', '-c', src, '-o', f'{B}/{t}.o']).returncode: return False
        if sh(['g++', '-o', f'{B}/{t}', f'{B}/{t}.o'] + objs + ['-pthread']).returncode: return False
    return True

def run(exe, args=()):
    try:
        return sh([exe, *args], timeout=300).returncode == 0
    except subprocess.TimeoutExpired:
        return False

assert os.path.exists('build/rtl/model.o'), 'run `make test-rtl` first'
os.makedirs(B, exist_ok=True)
sel = [k for k in muts if k in sys.argv[1:] or len(sys.argv) == 1]
caught = 0
for k in sel:
    f, a, b = muts[k]
    src = open(f'src/{f}').read()
    assert src.count(a) == 1, f'{k}: pattern not found exactly once'
    d = f'{B}/rtl'
    shutil.rmtree(d, ignore_errors=True)
    shutil.copytree('src', d)
    open(f'{d}/{f}', 'w').write(src.replace(a, b))
    hit = []
    if not build(d):
        hit.append('build')
    else:
        if not run(f'{B}/fuzz', ['150', '3000']): hit.append('fuzz')
        for t in tests:
            if not run(f'{B}/ls_{t}'): hit.append(t)
        iv = sh(['iverilog', '-g2005', f'-I{d}', '-o', f'{B}/tb_tt', 'test/rtl/tb_tt.v', f'{d}/tt_um_hermes.v'] +
                [f'{d}/{x}' for x in RTL])
        if iv.returncode or 'TB_TT PASS' not in sh(['vvp', '-n', f'{B}/tb_tt'], timeout=300).stdout:
            hit.append('tb_tt')
    caught += bool(hit)
    print(f"{k:14s} {'CAUGHT by ' + ', '.join(hit) if hit else 'SURVIVED'}", flush=True)
print(f'{caught}/{len(sel)} RTL mutants caught')
sys.exit(0 if caught == len(sel) else 1)
