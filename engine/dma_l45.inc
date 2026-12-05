// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// (included by frame_dma.inc) Format levels 4 and 5 of the AAD1 header, STREAM mode 53 (two units a frame, the radio
// picks each unit's chain; sessions/2026-12-04/dualdma NOTES 6 and 9): the unit stamps and the read count.

// level 5 (image dd3): R at 12 is the read index of the frame's first read; r0 (u16 at 44) / t0 (u32 at 46) and r1 (54)
// / t1 (50): unit u's stamped read (index in the unit, 0xffff none) and its mcycle. Called by ardsp_dma_parse once the
// units are known (nu, u0n).
static void dma_parse_l5(const uint8_t *p, ardsp_dmahdr_t *h) {
    const int r[2] = {p[44] | p[45] << 8, p[54] | p[55] << 8};
    const uint32_t t[2] = {(uint32_t)p[46] | (uint32_t)p[47] << 8 | (uint32_t)p[48] << 16 | (uint32_t)p[49] << 24,
                           (uint32_t)p[50] | (uint32_t)p[51] << 8 | (uint32_t)p[52] << 16 | (uint32_t)p[53] << 24};
    const int un[2] = {h->u0n, (int)h->k - h->u0n};
    h->nst = 0;
    for (int u = 0; u < 2; u++)
        if (r[u] != 0xffff && r[u] >= 1 && r[u] < un[u]) { h->st_j[h->nst] = (u ? h->u0n : 0) + r[u]; h->st_mc[h->nst] = t[u]; h->nst++; }
}

int ardsp_dma_l4(ardsp_dmal4_t *st, ardsp_dmahdr_t *h) {
    if (!h->nu) return 1;
    if (h->level >= 5) {
        // (level 5: first is the read count; items / mcycle = the frame's last stamp, as level 3's (mcycle at read
        // items - 1) for the plan's read-time model. Without one: the one before carried on at the reads' mean spacing)
        h->first = h->raw_first;
        if (h->nst) {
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
