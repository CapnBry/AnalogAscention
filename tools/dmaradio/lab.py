"""PC: read aalab record files (box/aalab.c). python lab.py FILE [names...] -> per-run summaries.
Records: "ALRC" kind tag status n, n words. kind 1 run: 16 reply words + data; 2 cap; 3 note."""
import struct, sys
import numpy as np

CLK = 400e6


def records(path):
    d = open(path, 'rb').read(); p = 0
    while p + 20 <= len(d):
        mg, kind, tag, st, n = struct.unpack_from('<4sIIiI', d, p); p += 20
        assert mg == b'ALRC', p
        w = np.frombuffer(d, '<u4', n, p).copy(); p += 4 * n
        yield kind, tag, st, w


def runs(path):
    for kind, tag, st, w in records(path):
        if kind == 1:
            yield tag, st, w[:16], w[16:]


def iq(words, chain):
    """tap words -> complex samples (int8 I, Q): chain A low half, chain B high half"""
    h = (words & 0xffff) if chain == 0 else (words >> 16)
    i = (h & 0xff).astype(np.int8).astype(float); q = ((h >> 8) & 0xff).astype(np.int8).astype(float)
    return i + 1j * q


def stamps(words):
    """BB+0xe90 counter words (100 MHz) -> CPU cycles (400 MHz), unwrapped"""
    d = np.diff(words.astype(np.int64)) % (1 << 32)
    return np.concatenate([[0], np.cumsum(d)]) * 4.0


def summary_stamps(words, blk=None):
    t = stamps(words); dt = np.diff(t)
    s = 'n %d  mean %.3f cyc/read  median %.1f  p1 %.1f p99 %.1f max %.1f' % (
        len(words), dt.mean(), np.median(dt), np.percentile(dt, 1), np.percentile(dt, 99), dt.max())
    if blk:
        b = dt[blk - 1::blk]; inb = np.delete(dt, np.arange(blk - 1, len(dt), blk))
        s += '\n   in-block mean %.3f sd %.3f; at block boundaries mean %.1f sd %.1f (n %d) -> extra %.1f cyc' % (
            inb.mean(), inb.std(), b.mean(), b.std(), len(b), b.mean() - inb.mean())
    vals, cnt = np.unique(np.round(dt), return_counts=True)
    top = np.argsort(-cnt)[:8]
    s += '\n   spacing histogram (cycles:count) ' + ' '.join('%g:%d' % (vals[k], cnt[k]) for k in sorted(top))
    return s


if __name__ == '__main__':
    for tag, st, r, data in runs(sys.argv[1]):
        print(tag, st, 'status %d done %d %d t %d mux %08x' % (np.int32(r[0]), r[1], r[2], r[12], r[10]), len(data))
