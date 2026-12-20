#!/usr/bin/env python3
"""Make an Icarus-friendly copy of the IHP stdcell models: Icarus does not drive the
delayed_* nets of $setuphold/$recrem, so tie each delayed_X to X (zero-delay functional sim)."""
import re, sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
def fix(m):
    names = [n.strip() for n in m.group(1).split(',')]
    return 'wire ' + ', '.join(f'{n} = {n[len("delayed_"):]}' for n in names) + ';'
s, n = re.subn(r'wire\s+(delayed_[A-Za-z_0-9]+(?:\s*,\s*delayed_[A-Za-z_0-9]+)*)\s*;', fix, s)
open(dst, 'w').write(s)
print(f'{dst}: tied {n} delayed-net declarations')
