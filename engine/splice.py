# SPDX-License-Identifier: GPL-3.0-or-later
"""Put frame_v3.inc into ardsp.c (between the 'stage 1, stream v3' and 'stage 2' markers). Edit frame_v3.inc, then run this.
usage: python -I splice.py   (from anywhere)"""
import os
d = os.path.dirname(os.path.abspath(__file__))
c = open(d + '/ardsp.c', newline='').read(); f = open(d + '/frame_v3.inc', newline='').read()
m = "// ---------------------------------------------------------------- stage 1, stream v3"
a = c.index(m)
b = c.index("// ---------------------------------------------------------------- stage 2")
f = f[f.index(m):]                 # (the .inc file's own licence header stays out of ardsp.c: it was added again on every run)
if c[a:b] == f: print('already in sync')
else:
    open(d + '/ardsp.c', 'w', newline='').write(c[:a] + f + c[b:]); print('spliced (%d bytes)' % len(f))
