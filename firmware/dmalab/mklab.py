"""WSL: add the DMA lab (fw/dlab.inc + the DLAB request) to TREE, a copy of the DMA-stream variant's sources.
python3 mklab.py TREE"""
import sys
tree = sys.argv[1]
import os
H = os.path.join(os.environ['AA_DMARADIO'], 'fw') + '/'   # (the DMA radio lab directory, as mklab.sh)

def rep(s, a, b, n=1):
    assert s.count(a) == n, (a[:80], s.count(a))
    return s.replace(a, b)

p = tree + '/src/rf_device.c'; s = open(p).read()
s = s.rstrip('\n') + '\n' + open(H + 'dlab.inc').read().replace('\r', '')
for extra in sorted(__import__('glob').glob(H + 'x_*.inc')):
    s += '\n' + open(extra).read().replace('\r', '')
open(p, 'w').write(s)

import subprocess; subprocess.check_call(['python3', H + '../wsl/xstamp.py', tree] + __import__('os').environ.get('XS_ARGS', '').split())
p = tree + '/src/main.c'; s = open(p).read()
s = rep(s, '\t/* AscentAnalog PEEK (0x0c5a0040): u32 address, u32 count -> count raw 32-bit MMIO/memory words. */\n',
'''	/* AscentAnalog DLAB (0x0c5a004c; DMA lab image only): rf_device.c ar_aa_dlab. */
	if (frame->reqid == UINT32_C(0x0c5a004c) && !frame->status && (frame->length >= 68 || frame->length == 20) && frame->length <= 4 * (17 + 5 * 64) && !(frame->length & 3)) {
		extern int ar_aa_dlab(const uint32_t *w, unsigned nw, uint32_t out[16]);
		static uint32_t dw[17 + 5 * 64]; uint32_t o[16];
		const uint8_t *p = frame->payload; const unsigned nw = frame->length / 4;
		for (unsigned k = 0; k < nw; k++) { dw[k] = p[4*k] | (uint32_t)p[4*k+1] << 8 | (uint32_t)p[4*k+2] << 16 | (uint32_t)p[4*k+3] << 24; }
		extern int ar_aa_clkl(const uint32_t *w, unsigned nw, uint32_t out[16]);
		int status = aa_stream_on >= 29 ? -16 : dw[0] == UINT32_C(0x4c4b4c43) ? ar_aa_clkl(dw, nw, o) : ar_aa_dlab(dw, nw, o);
		for (unsigned i = 0; i < 16; i++) {
			for (unsigned byte = 0; byte < 4; byte++) { transformed[4 * i + byte] = o[i] >> (8 * byte); }
		}
		struct ar_frame response = {.reqid = frame->reqid, .msgid = frame->msgid, .status = status,
			.payload = transformed, .length = status ? 0 : 64};
		size_t size = ar_encode(reply, sizeof reply, &response);
		(void)bus->send(reply, size); return;
	}
	/* AscentAnalog PEEK (0x0c5a0040): u32 address, u32 count -> count raw 32-bit MMIO/memory words. */
''')
open(p, 'w').write(s)
print('ok')
