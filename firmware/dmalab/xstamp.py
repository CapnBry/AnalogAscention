"""WSL: lab image only: the DMA stream with a hardware stamp per 1024-item block (an LLI reading the BB's 100 MHz frame
timer BB+0xe90 after each tap block), AAD1 header level 2 (54 bytes: + u32 stamp item index at 46, u32 e90 at 50).
python3 xstamp.py TREE [dblk=N] [bufw=N] [nostamp]
dblk: items per tap block (default 1024; 4094 = the longest even block the DMA takes, 12-bit BLOCK_TS);
bufw: aa_buf words (default 16384; 24576 makes room for four 4094-item blocks: image RAM end 0x2abee0 < 0x2b0000);
nostamp: only the block / buffer sizes, header level 1."""
import sys
tree = sys.argv[1]
opt = dict(a.split('=') if '=' in a else (a, '1') for a in sys.argv[2:])
def rep(s, a, b, n=1):
    assert s.count(a) == n, (a[:90], s.count(a))
    return s.replace(a, b)
p = tree + '/src/rf_device.c'; s = open(p).read()
if 'dblk' in opt:
    s = rep(s, '#define AA_DBLK 1024u ', '#define AA_DBLK %du ' % int(opt['dblk']))
if 'bufw' in opt:
    s = rep(s, '#define AA_BUF_WORDS 16384u', '#define AA_BUF_WORDS %du' % int(opt['bufw']))
if 'nostamp' in opt:
    open(p, 'w').write(s); print('xstamp: sizes only', opt); sys.exit(0)
s = rep(s, '#define AA_DHDR 46u ', '#define AA_CNT UINT32_C(0x0a110e90)\n#define AA_DHDR 54u ')
# ok: LLI pairs, stamps after them
s = rep(s, '''	const uint32_t lo = (uint32_t)(uintptr_t)L, hi = lo + 32u * s->nblk, bl = (uint32_t)(uintptr_t)AA_NRA(aa_buf);
	const uint32_t r = s->ring, re = r + 4u * AA_DBLK * s->nblk;
	if (lo < AA_RAMLO || hi > AA_RAMHI || s->nblk < 4u || s->nblk > 16u || r < bl + AA_DSLOTS * s->ssize ||
	    re > bl + 4u * AA_BUF_WORDS || r < AA_RAMLO || re > AA_RAMHI) { return 0; }
	aa_dc(L, 32u * s->nblk, 0);
	for (uint32_t b = 0; b < s->nblk; b++) {
		const struct aa_lli *const l = &L[b];
		if ((l->sar != AA_TAPA && l->sar != AA_TAPB) || l->dar != r + 4u * AA_DBLK * b || (l->cth & 0xfffu) != AA_DBLK ||
		    l->ctl != AA_DCTL || l->llp < lo || l->llp >= hi || ((l->llp - lo) & 31u)) { return 0; }   /* (cth: the DMA writes CTL hi back, DONE = bit 12) */
	}
	return 1;''', '''	const uint32_t lo = (uint32_t)(uintptr_t)L, hi = lo + 64u * s->nblk, bl = (uint32_t)(uintptr_t)AA_NRA(aa_buf);
	const uint32_t r = s->ring, re = r + 4u * AA_DBLK * s->nblk, cm = (uint32_t)(uintptr_t)AA_NRA(aa_cmd);
	if (lo < AA_RAMLO || hi + 4u * s->nblk > cm + 4u * (AA_BUF_WORDS / 64u) || s->nblk < 4u || s->nblk > 12u || r < bl + AA_DSLOTS * s->ssize ||
	    re > bl + 4u * AA_BUF_WORDS || r < AA_RAMLO || re > AA_RAMHI) { return 0; }
	aa_dc(L, 64u * s->nblk, 0);
	for (uint32_t b = 0; b < s->nblk; b++) {
		const struct aa_lli *const l = &L[2u * b], *const m = &L[2u * b + 1u];
		if ((l->sar != AA_TAPA && l->sar != AA_TAPB) || l->dar != r + 4u * AA_DBLK * b || (l->cth & 0xfffu) != AA_DBLK ||
		    l->ctl != AA_DCTL || l->llp != (uint32_t)(uintptr_t)m) { return 0; }
		if (m->sar != AA_CNT || m->dar != hi + 4u * b || (m->cth & 0xfffu) != 1u || m->ctl != AA_DCTL ||
		    m->llp != (uint32_t)(uintptr_t)&L[2u * b + 2u < 2u * s->nblk ? 2u * b + 2u : 0u]) { return 0; }
	}
	return 1;''')
# pos: the DMA on a stamp LLI: no progress, no stall
s = rep(s, '''	if (dar < s->ring || dar > s->rend || (dar & 3u)) { return -1; }
	uint32_t off = (dar - s->ring) >> 2;''', '''	const uint32_t stb = (uint32_t)(uintptr_t)AA_DLLI(s) + 64u * s->nblk;
	if (dar >= stb && dar <= stb + 4u * s->nblk) { *t_out = t; return 0; }
	if (dar < s->ring || dar > s->rend || (dar & 3u)) { return -1; }
	uint32_t off = (dar - s->ring) >> 2;''')
# start: chain switch on the tap LLIs only; the LLI pairs
s = rep(s, '''		aa_dc(L, 32u * s->nblk, 0);
		for (uint32_t k = 0; k < s->nblk; k++) { L[k].sar = tap; }
		aa_dc(L, 32u * s->nblk, 1);''', '''		aa_dc(L, 64u * s->nblk, 0);
		for (uint32_t k = 0; k < s->nblk; k++) { L[2u * k].sar = tap; }
		aa_dc(L, 64u * s->nblk, 1);''')
s = rep(s, '	if (s->nblk > 16u) { s->nblk = 16u; }', '	if (s->nblk > 12u) { s->nblk = 12u; }')
s = rep(s, '''		for (uint32_t k = 0; k < s->nblk; k++) {
			L[k].sar = tap; L[k].dar = s->ring + 4u * AA_DBLK * k; L[k].llp = (uint32_t)(uintptr_t)&L[k + 1 < s->nblk ? k + 1 : 0];
			L[k].ctl = AA_DCTL; L[k].cth = AA_DBLK;
		}
		aa_dc(L, 32u * s->nblk, 2);''', '''		uint32_t *const stp = (uint32_t *)(void *)&L[2u * s->nblk];
		for (uint32_t k = 0; k < s->nblk; k++) {
			L[2u * k].sar = tap; L[2u * k].dar = s->ring + 4u * AA_DBLK * k; L[2u * k].llp = (uint32_t)(uintptr_t)&L[2u * k + 1u];
			L[2u * k].ctl = AA_DCTL; L[2u * k].cth = AA_DBLK;
			L[2u * k + 1u].sar = AA_CNT; L[2u * k + 1u].dar = (uint32_t)(uintptr_t)&stp[k];
			L[2u * k + 1u].llp = (uint32_t)(uintptr_t)&L[2u * k + 2u < 2u * s->nblk ? 2u * k + 2u : 0u];
			L[2u * k + 1u].ctl = AA_DCTL; L[2u * k + 1u].cth = 1u; stp[k] = 0;
		}
		aa_dc(L, 64u * s->nblk + 64u, 2);''')
# service: LLP inside the pair table; header level 2 with the stamp of the last block read
s = rep(s, 'llp < lo || llp >= lo + 32u * s->nblk', 'llp < lo || llp >= lo + 64u * s->nblk')
s = rep(s, '(sar != AA_TAPA && sar != AA_TAPB)', '(sar != AA_TAPA && sar != AA_TAPB && sar != AA_CNT)')
s = rep(s, '		uint32_t hw[12];  ', '		uint32_t hw[14];  ')
s = rep(s, 'hw[6] = s->mode | ch << 8 | (flags | (s->err ? 4u : 0u)) << 16 | UINT32_C(1) << 24;',
        'hw[6] = s->mode | ch << 8 | (flags | (s->err ? 4u : 0u)) << 16 | UINT32_C(2) << 24;')
s = rep(s, '''		hw[11] = s->bad > 0xffffu ? 0xffffu : s->bad;''', '''		uint32_t sit = 0, sv = 0;
		if (s->mode != 35u && s->prod >= AA_DBLK + 16u) {          /* the stamp read after the last block read in full */
			const uint32_t kb = (s->prod - 16u) / AA_DBLK - 1u;
			const uint32_t *const sp = (const uint32_t *)(const void *)&AA_DLLI(s)[2u * s->nblk] + kb % s->nblk;
			aa_dc(sp, 4u, 0);
			sv = *(volatile const uint32_t *)sp; sit = (kb + 1u) * AA_DBLK;
		}
		hw[11] = (s->bad > 0xffffu ? 0xffffu : s->bad) | sit << 16; hw[12] = sit >> 16 | sv << 16; hw[13] = sv >> 16;''')
open(p, 'w').write(s)
print('xstamp ok', opt)
