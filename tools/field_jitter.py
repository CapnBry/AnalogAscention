#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
# How much the picture jumps up and down: the vertical shift of the OSD's text and of the still scene between
# consecutive pictures, in pixels of a 720-line display.
#
#   field_jitter.py planes DIR          the planes app/tests/fieldout_test writes for a recording (every Field display
#                                       mode as the receiver fills its plane, and the decoder's fields): each plane
#                                       scaled to 720 lines as the display controller does (bilinear), the shift
#                                       measured where the decoder's two fields have OSD text / still edges; also the
#                                       comb where something moves
#   field_jitter.py frames DIR [...]    still frames (PNG / JPG, any size: e.g. an HDMI capture) in name order: the
#                                       picture area found, scaled to 720 lines; each frame's vertical position against
#                                       the median frame (sd, 5..95 % range) and the shift between consecutive frames,
#                                       where there is OSD text / still edges
#   field_jitter.py capture DEV SECONDS OUTDIR [--api msmf|dshow] [--size 1280x720]
#                                       (Windows, OpenCV) frames from a capture device into OUTDIR, then as "frames"
#
# The OSD is found as an AT7456-style OSD looks: near-white pixels with a near-black outline close by above or below
# and left or right. "Still edges": strong vertical gradients away from the OSD. A shift is found by trying sub-pixel
# shifts (both pictures moved by half of it each way, linear interpolation, so both are blurred alike) and taking the
# smallest mean absolute difference over the mask (robust against the link's sparkles), refined by a parabola. The
# camera must look at a still scene.
import os, struct, sys
import numpy as np

H = 720            # display lines

def dilate(m, dy, dx):
    o = np.zeros_like(m)
    for a in range(-dy, dy + 1):
        for b in range(-dx, dx + 1):
            o |= np.roll(np.roll(m, a, 0), b, 1)
    return o

def osd_mask(y, sy=1.0):
    """OSD text: bright pixels with a dark outline within ~2 picture rows (sy display rows per picture row)"""
    y = y.astype(np.int16)
    br, dk = y > 185, y < 70
    core = br & dilate(dk, max(1, int(round(2 * sy))), 0) & dilate(dk, 0, 3)
    return dilate(core, max(1, int(round(2 * sy))), 4)

def grad_mask(y, thr):
    g = np.abs(np.diff(y.astype(np.int16), axis=0))
    return np.vstack([g, np.zeros((1, y.shape[1]), np.int16)]) > thr

def vshift(A, B, m, rng=6.0, step=0.05):
    """B's content lies s rows lower than A's (rows of the images given)"""
    A = A.astype(np.float32); B = B.astype(np.float32)
    ys, xs = np.nonzero(m)
    k = (ys > rng + 2) & (ys < A.shape[0] - rng - 3)
    ys, xs = ys[k], xs[k]
    if len(ys) < 50:
        return float('nan')
    def samp(I, yy):
        y0 = np.floor(yy).astype(int); f = yy - y0
        return (1 - f) * I[y0, xs] + f * I[y0 + 1, xs]
    sh = np.arange(-rng, rng + 1e-9, step)
    c = np.array([np.mean(np.abs(samp(B, ys + s / 2) - samp(A, ys - s / 2))) for s in sh])
    i = int(np.argmin(c))
    if 0 < i < len(c) - 1:
        d = c[i - 1] - 2 * c[i] + c[i + 1]
        return float(sh[i] + (0.5 * (c[i - 1] - c[i + 1]) / d * step if d > 0 else 0))
    return float(sh[i])

def to_lines(y, n=H):
    """rows -> n lines, bilinear with the centres aligned (as a scaler)"""
    r = y.shape[0]
    src = (np.arange(n) + 0.5) * r / n - 0.5
    src = np.clip(src, 0, r - 1)
    y0 = np.floor(src).astype(int); y1 = np.minimum(y0 + 1, r - 1); f = (src - y0)[:, None]
    return (1 - f) * y[y0].astype(np.float32) + f * y[y1].astype(np.float32)

def comb(y, m):
    """how far rows stick out of both neighbours (mean levels over the mask)"""
    y = y.astype(np.int16)
    a, b, c = y[:-2], y[1:-1], y[2:]
    up = b - np.maximum(a, c); dn = np.minimum(a, c) - b
    v = np.maximum(np.maximum(up, dn), 0)
    mm = m[1:-1]
    return float(v[mm].mean()) if mm.any() else float('nan')

def read_pl(p):
    b = open(p, 'rb').read()
    rows, vis, odd, lines = struct.unpack('<4I', b[:16])
    return np.frombuffer(b, np.uint8, rows * 720, 16).reshape(rows, 720), vis, odd, lines

def summary(name, sh):
    sh = np.array([s for s in sh if s == s])
    if not len(sh):
        return '%s -' % name
    return '%s %.2f px (p90 %.2f)' % (name, np.mean(np.abs(sh)), np.percentile(np.abs(sh), 90))

def planes(d, modes=('osd', 'pic', 'steady', 'weave', 'interp')):
    n = 0
    while os.path.exists(os.path.join(d, 'field_%04d.pl' % n)):
        n += 1
    F = [read_pl(os.path.join(d, 'field_%04d.pl' % i)) for i in range(n)]
    if n < 4:
        print('%s: %d fields' % (d, n)); return {}
    vis = int(np.median([f[1] for f in F]))                       # (the standard most fields have)
    sy = H / vis
    out = {}
    first = 3                                                   # (the decoder's first fields: still finding its levels)
    pairs = [i for i in range(first + 1, n) if F[i][1] == vis and F[i - 1][1] == vis and F[i][2] != F[i - 1][2]]
    # masks from the decoder's fields (each pair: present in both), at display lines (nearest field row)
    idx = np.clip(((np.arange(H) + 0.5) * vis / H).astype(int), 0, vis - 1)
    masks = {}
    for i in pairs:
        A, B = F[i - 1][0][:, 8:712], F[i][0][:, 8:712]
        mo = osd_mask(A) & osd_mask(B)
        ex = dilate(osd_mask(A) | osd_mask(B), 4, 6)
        sc = (~ex) & grad_mask(A, 14) & grad_mask(B, 14)
        mv = np.zeros_like(sc)
        if i >= 2 and F[i - 2][1] == vis:
            mv = dilate(np.abs(F[i][0][:, 8:712].astype(np.int16) - F[i - 2][0][:, 8:712]) > 30, 2, 2) & ~ex
        masks[i] = (dilate(mo[idx], 1, 0), dilate(sc[idx], 1, 0), mv)
    for m in modes:
        P = [read_pl(os.path.join(d, '%s_%04d.pl' % (m, i)))[0][:, 8:712] for i in range(n)] if os.path.exists(os.path.join(d, '%s_0000.pl' % m)) else None
        if P is None:
            continue
        L = [to_lines(p) for p in P]
        so, ss, cb = [], [], []
        for i in pairs:
            mo, sc, mv = masks[i]
            so.append(vshift(L[i - 1], L[i], mo)); ss.append(vshift(L[i - 1], L[i], sc))
            if mv.any():
                r = P[i].shape[0] // vis
                cb.append(comb(P[i], np.repeat(mv, r, 0)))
        cbm = np.nanmean(cb) if cb else float('nan')
        out[m] = (so, ss, cbm)
        print('  %-7s %s   %s   comb where it moves %.1f' % (m, summary('OSD', so), summary('scene', ss), cbm))
    return out

def picture_area(g):
    """the picture's rectangle in a captured frame: rows and columns brighter than the black around it"""
    rows = np.nonzero(g.mean(1) > 12)[0]; cols = np.nonzero(g.mean(0) > 12)[0]
    if len(rows) < 100 or len(cols) < 100:
        return 0, g.shape[0], 0, g.shape[1]
    return rows[0], rows[-1] + 1, cols[0], cols[-1] + 1

def frames(paths, vis_guess=240, label=''):
    """Still frames of a still scene: each frame's shift against the median frame (its position: a jumping picture
    shows two clusters) and against the frame before. (A capture at ~28 fps of a 60 Hz output sees fields 2 or 3 apart:
    the frame-to-frame shift misses many jumps, the position does not.)"""
    import cv2
    G = []
    for p in paths:
        im = cv2.imread(p, cv2.IMREAD_GRAYSCALE)
        if im is None:
            continue
        G.append(im)
    if len(G) < 3:
        print('fewer than 3 frames'); return None
    med = np.median(np.stack(G[:min(len(G), 60)]), 0)
    y0, y1, x0, x1 = picture_area(med)
    cut = lambda g: to_lines(g[y0:y1, x0:x1])[:, int((x1 - x0) * 0.01):int((x1 - x0) * 0.99)]
    L = [cut(g) for g in G]
    M = cut(med)
    sy = H / vis_guess
    mo = osd_mask(M, sy)
    ex = dilate(mo, int(4 * sy), 8)
    sc = (~ex) & grad_mask(M, 10)
    po = np.array([vshift(M, a, mo) for a in L]); ps = np.array([vshift(M, a, sc) for a in L])
    so, ss = [], []
    for a, b in zip(L, L[1:]):
        ma, mb = osd_mask(a, sy), osd_mask(b, sy)
        e2 = dilate(ma | mb, int(4 * sy), 8)
        so.append(vshift(a, b, ma & mb)); ss.append(vshift(a, b, (~e2) & grad_mask(a, 10) & grad_mask(b, 10)))
    def spread(x):                                      # (robust: a frame of the menu, a glitch does not count)
        x = x[x == x]
        if not len(x):
            return float('nan'), float('nan')
        x = x[np.abs(x - np.median(x)) < 4]
        return np.std(x), np.percentile(x, 95) - np.percentile(x, 5)
    (sdo, rgo), (sds, rgs) = spread(po), spread(ps)
    print('%s%d frames, picture %dx%d at (%d, %d) scaled to %d lines' % (label, len(G), x1 - x0, y1 - y0, x0, y0, H))
    print('  position against the median frame: OSD sd %.2f px (5..95 %% range %.2f)   scene sd %.2f px (range %.2f)' % (sdo, rgo, sds, rgs))
    print('  between consecutive frames: %s   %s' % (summary('OSD', so), summary('scene', ss)))
    return dict(osd_sd=sdo, osd_range=rgo, scene_sd=sds, scene_range=rgs, osd_step=so, scene_step=ss)

def capture(dev, seconds, outdir, api='msmf', size='1280x720', label=''):
    import cv2, time
    os.makedirs(outdir, exist_ok=True)
    cap = cv2.VideoCapture(int(dev), cv2.CAP_MSMF if api == 'msmf' else cv2.CAP_DSHOW)
    w, h = map(int, size.split('x'))
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, w); cap.set(cv2.CAP_PROP_FRAME_HEIGHT, h)
    for _ in range(10):
        cap.read()                                      # (the first frames of a capture stick: exposure, buffers)
    t0 = time.time(); G = []
    while time.time() - t0 < seconds:                   # (kept in memory, grey, written after: the capture keeps its rate)
        ok, im = cap.read()
        if ok:
            G.append(cv2.cvtColor(im, cv2.COLOR_BGR2GRAY))
    dt = time.time() - t0
    cap.release()
    paths = []
    for k, g in enumerate(G):
        p = os.path.join(outdir, 'f%05d.png' % k); cv2.imwrite(p, g, [cv2.IMWRITE_PNG_COMPRESSION, 1]); paths.append(p)
    print('device %s: %d frames in %.1f s (%.1f fps) -> %s' % (dev, len(G), dt, len(G) / max(1e-6, dt), outdir))
    return frames(paths, label=label)

if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == 'planes':
        for d in a[1:]:
            print(d); planes(d)
    elif len(a) >= 2 and a[0] == 'frames':
        ps = []
        for p in a[1:]:
            ps += sorted(os.path.join(p, f) for f in os.listdir(p) if f.lower().endswith(('.png', '.jpg', '.bmp'))) if os.path.isdir(p) else [p]
        frames(ps)
    elif len(a) >= 4 and a[0] == 'capture':
        opt = dict(zip(a[4::2], a[5::2]))
        capture(a[1], float(a[2]), a[3], opt.get('--api', 'msmf'), opt.get('--size', '1280x720'))
    else:
        print(__doc__ if __doc__ else open(__file__).read().split('import os')[0]); sys.exit(2)
