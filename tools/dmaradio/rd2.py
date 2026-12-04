"""PC: aadmarec / aadmarec2 recordings ("AADR" u32 len, u64 rx_ns, payload) with AAD1 frames of header level 1 (46 bytes)
or level 2 (54 bytes: + u32 stamp item index at 46, u32 BB+0xe90 at 50). load(path) -> frames (dict of arrays), iq."""
import struct
import numpy as np

def load(path, max_frames=None, samples=True):
    b = open(path, 'rb').read(); pos = 0
    cols = {k: [] for k in ('seq', 'k', 'first', 'tpos', 'prod', 'mode', 'chain', 'flags', 'level', 'lost', 'busy', 'r9f8',
                            'maxgap', 'maxfill', 'bad', 'sit', 'e90', 'rx_ns')}
    chunks = []
    while pos + 16 <= len(b):
        mg, ln, rx = struct.unpack_from('<IIQ', b, pos); pos += 16
        f = b[pos:pos + ln]; pos += ln
        if f[:4] != b'AAD1': continue
        seq, k, first, tpos, prod = struct.unpack_from('<5I', f, 4)
        mode, chain, flags, level = f[24], f[25], f[26], f[27]
        lost, busy, r9f8 = struct.unpack_from('<3I', f, 28)
        maxgap, maxfill, bad = struct.unpack_from('<3H', f, 40)
        hl = 54 if level >= 2 else 46
        sit, e90 = struct.unpack_from('<2I', f, 46) if level >= 2 else (0, 0)
        for kk, v in zip(cols, (seq, k, first, tpos, prod, mode, chain, flags, level, lost, busy, r9f8, maxgap, maxfill, bad, sit, e90, rx)):
            cols[kk].append(v)
        if samples: chunks.append(np.frombuffer(f, np.int8, 2 * k, hl))
        if max_frames and len(cols['seq']) >= max_frames: break
    fr = {k: np.array(v) for k, v in cols.items()}
    iq = None
    if samples and chunks:
        a = np.concatenate(chunks).astype(np.float32); iq = a[0::2] + 1j * a[1::2]
    return fr, iq
