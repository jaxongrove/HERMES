#!/usr/bin/env python3
"""Mutation testing: inject known bugs into the golden model and check that the testbenches
catch each one.  Usage: python3 tools/mutation_test.py [mutant names...]  (run from anywhere)."""
import subprocess, os, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
src=open('model/hermes_model.c').read()
muts={
 'fifo_order':("f->d[(f->rd + f->n) % PE_FIFO_DEPTH] = v;","f->d[(f->rd + f->n + 1) % PE_FIFO_DEPTH] = v;"),
 'justify_prefix':("sr = (sr & ~m) | (uint64_t)(pval & ((1 << plen) - 1)) | ((uint64_t)d << plen);","sr = (sr & ~m) | ((uint64_t)d << plen);"),
 'crc_refl':("    if (fb) E->crc ^= poly;\n  } else {","  } else {"),
 'nrzi':("    if (x == cd_nrzit(E)) E->nrzi_level ^= 1;","    if (x != cd_nrzit(E)) E->nrzi_level ^= 1;"),
 'stuff_can':("      E->last ^= 1; coder_emit(E, E->last); E->run = 1; return 1;","      coder_emit(E, E->last); E->run = 1; return 1;"),
 'man_half':("  if (cd_mode(E) == 2 && !emitted && E->half == 0) { E->dout ^= 1; E->half = 1; }","  if (cd_mode(E) == 2 && !emitted && E->half == 0) { E->half = 1; }"),
 'lut_sel3':("(E->cfg[CFG_LUTX] >> (which ? 5 : 0)) & 31};","(E->cfg[CFG_LUTX] >> 0) & 31};"),
 'edge':("v |= (uint32_t)(vp ^ E->vpprev) << CD_E0;","v |= (uint32_t)(vp) << CD_E0;"),
 'waitn':("  if (flow == FL_WAITN) cbit = !cbit;\n",""),
 'replay_dly':("{ E->replays++; E->dly = PE_F_DLY(ins); goto end; }","{ E->replays++; goto end; }"),
 'apush_ovf':("    if (fifo_full(rxdst)) E->ovf = 1;","    if (fifo_full(rxdst)) E->ovf = 0;"),
 'split':("      else E->sr = (E->sr & ~1u) | (uint32_t)b;","      else E->sr = (E->sr << 1) | (uint32_t)b;"),
 'od':("      if ((cfg >> 6) & 1) { o = released ? 0 : !v; v = 0; } /* open drain */","      if ((cfg >> 6) & 1) { o = !v; v = 0; } /* open drain */"),
 'gate':("      if ((cfg >> 5) & 1) v &= E->s1;","      if ((cfg >> 5) & 1) v &= E->s0;"),
 'hl_pop_commit':("      if (wb == 0 && is_fifo_port(h->addr)) (void)read_internal(c, h->addr, 1); /* commit pop */",""),
 'hl_autoinc':("      if (!is_fifo_port(h->addr)) h->addr++;\n    } else if","      h->addr++;\n    } else if"),
 'link_snapshot':("    c->snap_flag[i] = c->e[i].flag;","    c->snap_flag[i] = 0;"),
 'call_ring':("E->stk[E->sp & 1] = seq; E->sp++;","E->stk[0] = seq; E->sp++;"),
 'div_frac':("    E->acc += 256;","    E->acc += 257;"),
 'init_pins':("  E->s0 = (p >> 25) & 1;","  E->s0 = 0;"),
 'sync_latency':("  c->sync2 = c->sync1;\n  c->sync1 = pads;","  c->sync1 = pads;\n  c->sync2 = c->sync1;"),
 'match':("v |= (uint32_t)(((E->sr ^ E->cfg[CFG_MATCH]) & E->cfg[CFG_MMASK]) == 0) << CD_MATCH;","v |= (uint32_t)(((E->sr ^ E->cfg[CFG_MATCH])) == 0) << CD_MATCH;"),
}
os.makedirs('build/mutants', exist_ok=True)
tests=sorted(t[:-2] for t in os.listdir('test/model') if t.startswith('test_') and t.endswith('.c'))
caught=0
for k,(a,b) in [(k,v) for k,v in muts.items() if k in sys.argv[1:] or len(sys.argv)==1]:
    assert src.count(a)>=1,k
    open('build/mutants/hermes_model.c','w').write(src.replace(a,b))
    hit=[]
    for t in tests:
        exe=f'build/mutants/{t}'
        r=subprocess.run(['gcc','-std=c99','-O1','-w','-Imodel','-Itest/model','-o',exe,f'test/model/{t}.c','build/mutants/hermes_model.c'])
        if r.returncode: hit.append(t+'(build)'); continue
        try:
            r=subprocess.run([exe],capture_output=True,timeout=60)
            if r.returncode: hit.append(t.replace('test_',''))
        except subprocess.TimeoutExpired: hit.append(t.replace('test_','')+'(hang)')
    caught+=bool(hit)
    print(f"{k:16s} {'CAUGHT by '+', '.join(hit) if hit else 'SURVIVED'}")
print(f"{caught}/{len(muts)} mutants caught")
