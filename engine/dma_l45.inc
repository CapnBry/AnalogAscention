// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// (included by frame_dma.inc) Format levels 4 and 5 of the AAD1 header, STREAM mode 53 (two units a frame, the radio
// picks each unit's chain; sessions/2026-12-04/dualdma NOTES 6 and 9): the unit stamps and the read count.

// level 5 (image dd3): R at 12 is the read index of the frame's first read; r0 (u16 at 44) / t0 (u32 at 46) and r1 (54)
// / t1 (50): unit u's stamped read (index in the unit, 0xffff none) and its mcycle. Called by ardsp_dma_parse once the
// units are known (nu, u0n).
static void dma_parse_l5(const uint8_t *p, int len, ardsp_dmahdr_t *h) {
    const int r[2] = {p[44] | p[45] << 8, p[54] | p[55] << 8};
    const uint32_t t[2] = {(uint32_t)p[46] | (uint32_t)p[47] << 8 | (uint32_t)p[48] << 16 | (uint32_t)p[49] << 24,
                           (uint32_t)p[50] | (uint32_t)p[51] << 8 | (uint32_t)p[52] << 16 | (uint32_t)p[53] << 24};
    const int un[2] = {h->u0n, (int)h->k - h->u0n};
    h->nst = 0;
    for (int u = 0; u < 2; u++)
        if (r[u] != 0xffff && r[u] >= 1 && r[u] < un[u]) { h->st_j[h->nst] = (u ? h->u0n : 0) + r[u]; h->st_mc[h->nst] = t[u] + h->tw_mc; h->nst++; }
    if (h->level >= 8) {
        // (level 8, image dd7: the dense stamps after the samples: u16 count, then u16 read index in the frame, u32 mcycle;
        // merged with the unit stamps in read order)
        const uint8_t *tb = p + 78 + 2 * (int)h->k;
        const int ns = len >= 78 + 2 * (int)h->k + 2 ? tb[0] | tb[1] << 8 : 0;
        for (int i = 0; i < ns && 78 + 2 * (int)h->k + 2 + 6 * (i + 1) <= len && h->nst < DTL_NST; i++) {
            const uint8_t *e = tb + 2 + 6 * i; const int j = e[0] | e[1] << 8;
            if (j < 1 || j >= (int)h->k) continue;
            int q = h->nst; while (q > 0 && h->st_j[q - 1] > j) { h->st_j[q] = h->st_j[q - 1]; h->st_mc[q] = h->st_mc[q - 1]; q--; }
            if (q > 0 && h->st_j[q - 1] == j) { for (; q < h->nst; q++) { h->st_j[q] = h->st_j[q + 1]; h->st_mc[q] = h->st_mc[q + 1]; } continue; }
            h->st_j[q] = j; h->st_mc[q] = dma_u32(e + 2) + h->tw_mc; h->nst++;
        }
    }
    // (image dd8, byte 25 bit 7: the next frame's unit-0 stamp, 62 u16 r (bit 15: its unit is chain B), 68 u32 mcycle;
    // the change after this frame's last read is guarded before the frame is written. For dtl4's quiet spacings only)
    if (h->chain & 0x80) {
        const int rn = p[62] | p[63] << 8;
        if ((rn & 0x7fff) >= 1 && (rn & 0x7fff) < 2016) { h->nx_ok = 1; h->nx_b = (uint8_t)(rn >> 15); h->nx_j = (int32_t)h->k + (rn & 0x7fff); h->nx_mc = dma_u32(p + 68) + h->tw_mc; }
    }
}

// level 7 (image dd6, sessions/2026-12-04/dualdma NOTES 11): each unit is MA (chain A, byte 62) or MB (B, byte 63)
// segments of [the counter BB+0xe90 as two 16-bit words][NA = 2016 / MA - 2 or NB = 1008 / MB - 2 reads]. The counters
// come out of the samples here, in place: the reads close up, the counters (u32) go after them, and byte 25 bit 6 says
// so (a frame parsed again, or recorded after the parse, is read the same way). k and u0n become read counts; sg the
// segments. The level-5 stamps' r is a read index in the unit's first segment, so it stays right. 0: not a frame.
static int dma_parse_l7(const uint8_t *pc, ardsp_dmahdr_t *h) {
    uint8_t *p = (uint8_t *)(uintptr_t)pc;                             // (the caller's frame buffer: written once)
    const int ma = p[62], mb = p[63];
    if (!(ma == 1 || ma == 2 || ma == 4 || ma == 8) || !(mb == 4 || mb == 6 || mb == 8 || mb == 12)) return 0;
    const int na = 2016 / ma - 2, nb = 1008 / mb - 2, done = (p[25] & 0x40) != 0;
    uint16_t *s = (uint16_t *)(void *)(p + 78); int wi = 0, ri = 0, ns = 0; uint32_t c[DTL_NSG];
    for (int u = 0; u < 2; u++) {
        const int isb = h->ub[u], m = isb ? mb : ma, n = isb ? nb : na;
        if (u) h->u0n = wi;
        for (int q = 0; q < m; q++) {
            if (!done) { c[ns] = (uint32_t)s[ri] | (uint32_t)s[ri + 1] << 16; memmove(s + wi, s + ri + 2, 2 * (size_t)n); }
            h->sg.j[ns] = wi; h->sg.f[ns] = (uint8_t)(isb | (q == 0) << 1); ns++; wi += n; ri += n + 2;
        }
    }
    if (done) memcpy(c, s + wi, 4 * (size_t)ns); else { memcpy(s + wi, c, 4 * (size_t)ns); p[25] |= 0x40; }
    for (int g = 0; g < ns; g++) h->sg.c[g] = c[g];
    h->sg.n = ns; h->k = (uint32_t)wi;
    return 1;
}

int ardsp_dma_l4(ardsp_dmal4_t *st, ardsp_dmahdr_t *h) {
    if (!h->nu) return 1;
    if (h->level >= 5) {
        // (level 5: first is the read count; items / mcycle = the frame's last stamp, as level 3's (mcycle at read
        // items - 1) for the plan's read-time model. Without one: the one before carried on at the reads' mean spacing)
        h->first = h->raw_first;
        if (h->nst && h->mode != 57 && h->mode != 59) {             // (the one-channel grid's stamps, image g9: for its timeline only, dmaw_g4out; the read-time model as without them)
            h->items = h->first + (uint32_t)h->st_j[h->nst - 1] + 1; h->mcycle = h->st_mc[h->nst - 1]; h->stamp = 1;
            st->l5_it = h->items; st->l5_mc = h->mcycle; st->l5_have = 1;
        } else {
            h->items = h->first + h->k; h->stamp = 0;
            h->mcycle = st->l5_have ? st->l5_mc + (uint32_t)lrint(24.45 * (double)(int32_t)(h->items - st->l5_it)) : h->raw_mcycle;
        }
        st->have = 1; st->R_next = h->first + h->k; st->last_raw = h->raw_first;
        return 1;
    }
    const uint32_t n0 = DMA_L4N0, step = h->raw_first - st->last_raw;
    uint32_t R;
    if (st->have && step == n0) R = st->R_next;
    else if (st->have && step % n0 == 0 && step / n0 < 1000000) R = st->R_next + (step / n0 - 1) * n0 + 1;   // (lost slots: about as many reads; a count jump all the same)
    else R = st->have ? st->R_next + 1000000 : 0x40000000u;
    h->stamp = 0;
    const uint32_t mc_raw = h->raw_mcycle, off = h->raw_items - h->raw_first;
    if (st->have && st->pend && step == n0) {
        // (the frame before's stamp, in this slot: its units' reads up to the stamped byte)
        uint32_t o = st->p_off, r = 0;
        for (int u = 0; u < 2; u++) {
            const uint32_t ui = n0 / 2, ur = h->ub[u] ? n0 / 4 : n0 / 2;
            if (o < ui) { r += h->ub[u] ? (o >= 4 ? o / 2 - 1 : 1) : o; break; }   // (B: one read earlier than o / 2, measured on w53r)
            r += ur; o -= ui;
        }
        h->items = R + r; h->mcycle = st->p_mc; h->stamp = 1;
    } else { h->items = R + h->k + (off > n0 ? off - n0 : 0); h->mcycle = mc_raw; }   // (an estimate: chain A after the frame)
    st->pend = off >= n0 && off < 2 * n0; st->p_off = off - n0; st->p_mc = mc_raw;
    st->last_raw = h->raw_first; st->R_next = R + h->k; st->have = 1;
    h->first = R;
    return 1;
}
